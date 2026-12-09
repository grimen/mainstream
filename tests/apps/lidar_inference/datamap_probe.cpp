// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// Observe the unchanged app's appsrc and nvds3dfilter output pads.
#include <dlfcn.h>
#include <gst/gst.h>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <ds3d/common/common.h>
#include <ds3d/common/hpp/datamap.hpp>
#include <ds3d/common/hpp/frame.hpp>
#include <ds3d/common/lidar_3d_datatype.h>
#include <ds3d/gst/nvds3d_meta.h>

namespace {
using FindMap = ds3d::ErrCode (*)(GstBuffer *, const ds3d::abiRefDataMap *&);
unsigned source_frame;
unsigned filter_frame;

GstPadProbeReturn observe(GstPad *, GstPadProbeInfo *info, gpointer user_data)
{
    auto *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer)
        return GST_PAD_PROBE_OK;
    const char *stage = static_cast<const char *>(user_data);
    unsigned frame_no = std::strcmp(stage, "source") == 0 ? source_frame++ : filter_frame++;
    const auto find_map = reinterpret_cast<FindMap>(dlsym(RTLD_DEFAULT, "NvDs3D_Find1stDataMap"));
    const ds3d::abiRefDataMap *ref = nullptr;
    bool has_map = find_map && ds3d::isGood(find_map(buffer, ref)) && ref;
    unsigned shape_ok = 0;
    unsigned points = 0;
    unsigned boxes = 0;
    unsigned finite = 0;
    if (has_map) {
        ds3d::GuardDataMap map(*ref);
        ds3d::FrameGuard point_frame;
        if (map.hasData(ds3d::kLidarXYZI) &&
            ds3d::isGood(map.getGuardData(ds3d::kLidarXYZI, point_frame)) && point_frame) {
            const auto &shape = point_frame->shape();
            if (shape.numDims == 2 && shape.d[0] > 0 && shape.d[1] == 4) {
                shape_ok = 1;
                points = static_cast<unsigned>(shape.d[0]);
            }
        }
        ds3d::FrameGuard box_frame;
        if (map.hasData(ds3d::kLidar3DBboxRawData) &&
            ds3d::isGood(map.getGuardData(ds3d::kLidar3DBboxRawData, box_frame)) && box_frame) {
            const auto &shape = box_frame->shape();
            if (shape.numDims == 3 && shape.d[0] == 1 && shape.d[1] > 0 &&
                shape.d[2] == static_cast<int>(sizeof(ds3d::Lidar3DBbox)) &&
                ds3d::isCpuMem(box_frame->memType()) &&
                box_frame->bytes() >= static_cast<size_t>(shape.d[1]) * sizeof(ds3d::Lidar3DBbox)) {
                boxes = static_cast<unsigned>(shape.d[1]);
                const auto *data = static_cast<const ds3d::Lidar3DBbox *>(box_frame->base());
                if (data) {
                    for (unsigned i = 0; i < boxes; ++i) {
                        const auto &box = data[i];
                        if (std::isfinite(box.centerX) && std::isfinite(box.centerY) &&
                            std::isfinite(box.centerZ) && std::isfinite(box.dx) &&
                            std::isfinite(box.dy) && std::isfinite(box.dz) &&
                            std::isfinite(box.yaw) && std::isfinite(box.score) && box.dx > 0 &&
                            box.dy > 0 && box.dz > 0 && box.score >= 0 && box.score <= 1)
                            ++finite;
                    }
                }
            }
        }
    }
    std::printf(
        "LIDAR_INFERENCE_DATA stage=%s frame=%u datamap=%u shape=%u points=%u boxes=%u finite=%u\n", stage,
        frame_no, has_map ? 1 : 0, shape_ok, points, boxes, finite);
    std::fflush(stdout);
    return GST_PAD_PROBE_OK;
}
}  // namespace

extern "C" GstElement *gst_element_factory_make(const gchar *factory, const gchar *name)
{
    using Make = GstElement *(*)(const gchar *, const gchar *);
    static const auto real_make =
        reinterpret_cast<Make>(dlsym(RTLD_NEXT, "gst_element_factory_make"));
    if (!real_make)
        return nullptr;
    GstElement *element = real_make(factory, name);
    if (!element)
        return nullptr;
    const char *stage = nullptr;
    if (factory && std::strcmp(factory, "appsrc") == 0)
        stage = "source";
    if (factory && std::strcmp(factory, "nvds3dfilter") == 0)
        stage = "filter";
    if (!stage)
        return element;
    GstPad *pad = gst_element_get_static_pad(element, "src");
    if (pad) {
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe, const_cast<char *>(stage),
                          nullptr);
        gst_object_unref(pad);
    }
    return element;
}
