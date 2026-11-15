// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors

#include <gst/gst.h>
#include <nvbufsurface.h>

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <stdexcept>
#include <vector>

#include "b_rbbox_meta.h"
#include "deepstream/dsrbbox_meta.h"

namespace py = pybind11;

namespace {

class PyDSCudaMemory {
  public:
    PyDSCudaMemory(uint64_t buffer, unsigned batch_id) : batch_id_(batch_id)
    {
        surface_ = static_cast<NvBufSurface *>(gst_mini_object_get_qdata(
            GST_MINI_OBJECT_CAST(buffer), g_quark_from_static_string("nvbufsurface")));
        if (!surface_) {
            GstMapInfo map;
            if (gst_buffer_map(reinterpret_cast<GstBuffer *>(buffer), &map, GST_MAP_READ)) {
                if (map.size == sizeof(NvBufSurface))
                    surface_ = reinterpret_cast<NvBufSurface *>(map.data);
                gst_buffer_unmap(reinterpret_cast<GstBuffer *>(buffer), &map);
            }
        }
        if (!surface_)
            throw std::runtime_error("GstBuffer does not carry an NvBufSurface");
        if (batch_id_ >= std::max(1u, surface_->batchSize))
            throw std::invalid_argument("invalid NvBufSurface batch index");
    }

    uint64_t GetMapCudaPtr()
    {
        if (device_ptr_)
            return reinterpret_cast<uint64_t>(device_ptr_);
        auto &params = surface_->surfaceList[batch_id_];
        void *candidate = params.dataPtr;
        if (!candidate && params.cudaBuffer)
            candidate = params.cudaBuffer->dataPtr;
        if (!candidate)
            candidate = params.mappedAddr.cudaPtr;
        if (!candidate)
            candidate = params.mappedAddr.addr[0];
        if (!candidate)
            throw std::runtime_error("NvBufSurface has no accessible data pointer");
        auto runtime = py::module_::import("cupy.cuda.runtime");
        auto address = reinterpret_cast<std::uintptr_t>(candidate);
        auto attributes = runtime.attr("pointerGetAttributes")(address);
        if (attributes.attr("type").cast<int>() ==
            runtime.attr("memoryTypeDevice").cast<int>()) {
            device_ptr_ = candidate;
        }
        else {
            host_ptr_ = candidate;
            owned_ = py::module_::import("cupy").attr("cuda").attr("alloc")(size());
            device_ptr_ = reinterpret_cast<void *>(owned_.attr("ptr").cast<std::uintptr_t>());
            runtime.attr("memcpy")(reinterpret_cast<std::uintptr_t>(device_ptr_), address, size(),
                                   runtime.attr("memcpyHostToDevice"));
        }
        return reinterpret_cast<uint64_t>(device_ptr_);
    }

    void UnMapCudaPtr()
    {
        if (!owned_.is_none()) {
            auto runtime = py::module_::import("cupy.cuda.runtime");
            runtime.attr("memcpy")(reinterpret_cast<std::uintptr_t>(host_ptr_),
                                   owned_.attr("ptr"), size(), runtime.attr("memcpyDeviceToHost"));
            owned_ = py::none();
            host_ptr_ = nullptr;
        }
        device_ptr_ = nullptr;
    }

    unsigned width() const
    {
        return surface_->surfaceList[batch_id_].width;
    }
    unsigned height() const
    {
        return surface_->surfaceList[batch_id_].height;
    }
    unsigned size() const
    {
        return surface_->surfaceList[batch_id_].dataSize;
    }
    unsigned pitch() const
    {
        return surface_->surfaceList[batch_id_].pitch;
    }

  private:
    NvBufSurface *surface_ = nullptr;
    unsigned batch_id_;
    void *device_ptr_ = nullptr;
    py::object owned_ = py::none();
    void *host_ptr_ = nullptr;
};

using Point = std::array<float, 2>;
using Polygon = std::vector<Point>;

float cross(Point a, Point b, Point c)
{
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

float area(const Polygon &polygon)
{
    float result = 0;
    for (size_t i = 0; i < polygon.size(); ++i) {
        const auto &a = polygon[i];
        const auto &b = polygon[(i + 1) % polygon.size()];
        result += a[0] * b[1] - a[1] * b[0];
    }
    return std::abs(result) / 2;
}

Polygon rectangle(const float *box)
{
    const float angle = box[4] * static_cast<float>(M_PI) / 180;
    const float sine = std::sin(angle);
    const float cosine = std::cos(angle);
    const float half_width = box[2] / 2;
    const float half_height = box[3] / 2;
    Polygon corners;
    for (const auto &[x, y] : {std::array<float, 2>{-half_width, -half_height},
                               std::array<float, 2>{half_width, -half_height},
                               std::array<float, 2>{half_width, half_height},
                               std::array<float, 2>{-half_width, half_height}}) {
        corners.push_back({box[0] + x * cosine - y * sine, box[1] + x * sine + y * cosine});
    }
    return corners;
}

Point line_intersection(Point start, Point end, Point clip_start, Point clip_end)
{
    const float dx1 = end[0] - start[0];
    const float dy1 = end[1] - start[1];
    const float dx2 = clip_end[0] - clip_start[0];
    const float dy2 = clip_end[1] - clip_start[1];
    const float denominator = dx1 * dy2 - dy1 * dx2;
    if (std::abs(denominator) < 1e-8)
        return end;
    const float t =
        ((clip_start[0] - start[0]) * dy2 - (clip_start[1] - start[1]) * dx2) / denominator;
    return {start[0] + t * dx1, start[1] + t * dy1};
}

Polygon intersection(Polygon subject, const Polygon &clip)
{
    const float orientation = cross(clip[0], clip[1], clip[2]) >= 0 ? 1 : -1;
    for (size_t edge = 0; edge < clip.size() && !subject.empty(); ++edge) {
        const auto a = clip[edge];
        const auto b = clip[(edge + 1) % clip.size()];
        Polygon output;
        auto previous = subject.back();
        float previous_side = cross(a, b, previous) * orientation;
        for (const auto current : subject) {
            const float current_side = cross(a, b, current) * orientation;
            if ((current_side >= 0) != (previous_side >= 0))
                output.push_back(line_intersection(previous, current, a, b));
            if (current_side >= 0)
                output.push_back(current);
            previous = current;
            previous_side = current_side;
        }
        subject = std::move(output);
    }
    return subject;
}

float rotated_iou(const float *first, const float *second)
{
    const auto a = rectangle(first);
    const auto b = rectangle(second);
    const float intersection_area = area(intersection(a, b));
    const float union_area = area(a) + area(b) - intersection_area;
    return union_area > 0 ? intersection_area / union_area : 0;
}

py::array nms(py::array_t<float, py::array::c_style> input, float nms_threshold,
              float confidence_threshold, int top_k)
{
    if (input.ndim() != 2 || input.shape(1) != 6)
        throw std::invalid_argument("input must have shape [N, 6]");
    std::vector<int> indices(input.shape(0));
    std::iota(indices.begin(), indices.end(), 0);
    const float *values = input.data();
    indices.erase(
        std::remove_if(indices.begin(), indices.end(),
                       [&](int index) { return values[index * 6 + 5] <= confidence_threshold; }),
        indices.end());
    std::stable_sort(indices.begin(), indices.end(), [&](int first, int second) {
        return values[first * 6 + 5] > values[second * 6 + 5];
    });
    if (top_k >= 0 && indices.size() > static_cast<size_t>(top_k))
        indices.resize(top_k);

    std::vector<int> kept;
    for (int candidate : indices) {
        const bool suppressed = std::any_of(kept.begin(), kept.end(), [&](int other) {
            return rotated_iou(values + candidate * 6, values + other * 6) > nms_threshold;
        });
        if (!suppressed)
            kept.push_back(candidate);
    }
    py::array_t<float> result({static_cast<py::ssize_t>(kept.size()), py::ssize_t{6}});
    float *output = result.mutable_data();
    for (size_t row = 0; row < kept.size(); ++row)
        std::copy_n(values + kept[row] * 6, 6, output + row * 6);
    return result;
}

template <typename Meta> Meta *pyds_meta(const py::object &value)
{
    const auto pointer = py::module_::import("pyds").attr("get_ptr")(value).cast<std::uintptr_t>();
    if (!pointer)
        throw std::invalid_argument("pyds metadata has a null pointer");
    return reinterpret_cast<Meta *>(pointer);
}

}  // namespace

PYBIND11_MODULE(_pysavantboost, module)
{
    pysavantboost::bindrbboxsmeta(module);
    module.def("add_rbbox_to_object_meta",
               [](const py::object &batch, const py::object &obj, NvRBboxCoords *coords) {
                   add_rbbox_to_object_meta(pyds_meta<NvDsBatchMeta>(batch),
                                            pyds_meta<NvDsObjectMeta>(obj), coords);
               });
    module.def(
        "get_rbbox",
        [](const py::object &obj) {
            const auto *coords = get_rbbox(pyds_meta<NvDsObjectMeta>(obj));
            if (!coords)
                throw std::runtime_error("object metadata has no rotated bounding box");
            return new NvRBboxCoords(*coords);
        },
        py::return_value_policy::take_ownership);
    module.def("nms", &nms, py::arg("raw_input_bboxes"), py::arg("nms_thresh"),
               py::arg("conf_thresh"), py::arg("topk"));
    py::class_<PyDSCudaMemory>(module, "PyDSCudaMemory")
        .def(py::init<uint64_t, unsigned>())
        .def("GetMapCudaPtr", &PyDSCudaMemory::GetMapCudaPtr)
        .def("UnMapCudaPtr", &PyDSCudaMemory::UnMapCudaPtr)
        .def_property_readonly("width", &PyDSCudaMemory::width)
        .def_property_readonly("height", &PyDSCudaMemory::height)
        .def_property_readonly("size", &PyDSCudaMemory::size)
        .def_property_readonly("pitch", &PyDSCudaMemory::pitch);
}
