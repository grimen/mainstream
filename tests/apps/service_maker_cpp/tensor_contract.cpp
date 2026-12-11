// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for Tensor (includes/tensor.hpp) and Buffer::extract /
// Buffer::wrap (includes/buffer.hpp).
//
//  - tensor.hpp: a Tensor is built "from common tensor configurations" (rank,
//    data type, bits, shape, strides, data, format, device id and type,
//    context) and reports them back; its Context "associates the tensor with
//    what creates it" and is the tensor's to delete. clone() copies the
//    tensor, toGPU() copies it to a device, size() is the "total size of the
//    tensor in bytes", and wrap(format) wraps it "to a buffer".
//  - buffer.hpp: extract(batchId) creates "a tensor object with the buffer
//    data". The appsrc sample (sources/apps/python/pipeline_api/
//    deepstream_appsrc_test_app) takes buffer.extract(0).clone() from an
//    RGBA frame, and feeds as_tensor(t, "HWC").wrap(RGB) back to appsrc: a
//    frame is an HWC tensor of 8-bit unsigned values.
//  - Strides count elements, as DLPack's do (the Python Buffer.extract hands
//    the tensor out through DLPack); no strides means a packed tensor.
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <gst/gst.h>
#include "buffer.hpp"
#include "tensor.hpp"

using namespace deepstream;

namespace {
int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);          \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

struct Released final : Tensor::Context {
    explicit Released(bool &flag) : flag_(flag)
    {
    }
    ~Released() override
    {
        flag_ = true;
    }
    bool &flag_;
};

void tensor_reports_its_configuration()
{
    std::vector<uint8_t> bytes(2 * 3 * 4);
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<uint8_t>(i);
    const int64_t shape[] = {2, 3, 4};
    bool released = false;
    {
        Tensor tensor(3, Tensor::UNSIGNED, 8, shape, nullptr, bytes.data(), "HWC", 0, Tensor::CPU,
                      new Released(released));
        CHECK(tensor.rank() == 3);
        CHECK((tensor.shape() == TensorShape{2, 3, 4}));
        CHECK(tensor.dtype() == Tensor::UNSIGNED && tensor.bits() == 8);
        // Without strides the tensor is packed, last dimension fastest.
        CHECK(tensor.stride(0) == 12 && tensor.stride(1) == 4 && tensor.stride(2) == 1);
        CHECK(tensor.stride(3) == 0);
        CHECK(tensor.data() == bytes.data());
        CHECK(tensor.deviceId() == 0 && tensor.deviceType() == Tensor::CPU);
        CHECK(tensor.size() == 24);
        CHECK(!released);
    }
    // The context goes with the tensor.
    CHECK(released);

    const int64_t floats_shape[] = {5};
    float values[5] = {1, 2, 3, 4, 5};
    Tensor floats(1, Tensor::FLOAT, 32, floats_shape, nullptr, values, "", 1, Tensor::CPU, nullptr);
    CHECK(floats.size() == 20 && floats.deviceId() == 1 && floats.dtype() == Tensor::FLOAT);
}

void clone_copies_into_memory_of_its_own()
{
    // A 3x2x4 view into rows of 12 bytes (a padded pitch).
    std::vector<uint8_t> pitched(3 * 12, 0xEE);
    for (int h = 0; h < 3; ++h)
        for (int i = 0; i < 8; ++i)
            pitched[h * 12 + i] = static_cast<uint8_t>(h * 8 + i);
    const int64_t shape[] = {3, 2, 4};
    const int64_t strides[] = {12, 4, 1};
    auto *view = new Tensor(3, Tensor::UNSIGNED, 8, shape, strides, pitched.data(), "HWC", 0,
                            Tensor::CPU, nullptr);
    CHECK(view->stride(0) == 12);
    CHECK(view->size() == 24);
    Tensor *copy = view->clone();
    CHECK(copy != nullptr);
    delete view;
    std::fill(pitched.begin(), pitched.end(), 0);
    CHECK(copy->data() != pitched.data());
    CHECK((copy->shape() == TensorShape{3, 2, 4}));
    CHECK(copy->stride(0) == 8 && copy->stride(1) == 4 && copy->stride(2) == 1);
    CHECK(copy->deviceType() == Tensor::CPU);
    bool same = true;
    for (int i = 0; i < 24; ++i)
        same &= static_cast<uint8_t *>(copy->data())[i] == i;
    CHECK(same);
    // A clone of a clone is another copy.
    Tensor *again = copy->clone();
    CHECK(again && again->data() != copy->data() &&
          std::memcmp(again->data(), copy->data(), 24) == 0);
    delete again;
    delete copy;

    // Wider elements keep their bytes.
    uint16_t words[2][3] = {{1, 2, 3}, {4, 5, 6}};
    const int64_t word_shape[] = {2, 2};
    const int64_t word_strides[] = {3, 1};
    Tensor columns(2, Tensor::UNSIGNED, 16, word_shape, word_strides, words, "", 0, Tensor::CPU,
                   nullptr);
    std::unique_ptr<Tensor> packed(columns.clone());
    const auto *got = static_cast<const uint16_t *>(packed->data());
    CHECK(got[0] == 1 && got[1] == 2 && got[2] == 4 && got[3] == 5);
    // A transposed view (last dimension not contiguous) copies element by element.
    uint8_t square[2][2] = {{1, 2}, {3, 4}};
    const int64_t square_shape[] = {2, 2};
    const int64_t transposed[] = {1, 2};
    Tensor turned(2, Tensor::UNSIGNED, 8, square_shape, transposed, square, "", 0, Tensor::CPU,
                  nullptr);
    std::unique_ptr<Tensor> upright(turned.clone());
    const auto *cells = static_cast<const uint8_t *>(upright->data());
    CHECK(cells[0] == 1 && cells[1] == 3 && cells[2] == 2 && cells[3] == 4);
    // A rank-0 tensor is one element.
    double scalar = 2.5;
    Tensor single(0, Tensor::FLOAT, 64, nullptr, nullptr, &scalar, "", 0, Tensor::CPU, nullptr);
    CHECK(single.size() == 8 && single.shape().empty() && single.stride(0) == 0);
    std::unique_ptr<Tensor> single_copy(single.clone());
    CHECK(single_copy && *static_cast<const double *>(single_copy->data()) == 2.5);
    // A tensor without data has nothing to copy.
    Tensor empty(1, Tensor::UNSIGNED, 8, word_shape, nullptr, nullptr, "", 0, Tensor::CPU, nullptr);
    CHECK(empty.clone() == nullptr);
    CHECK(empty.toGPU(0) == nullptr);
}

void to_gpu_copies_to_a_device()
{
    uint8_t bytes[4] = {1, 2, 3, 4};
    const int64_t shape[] = {4};
    Tensor tensor(1, Tensor::UNSIGNED, 8, shape, nullptr, bytes, "", 0, Tensor::CPU, nullptr);
    std::unique_ptr<Tensor> device(tensor.toGPU(0));
    // Without a device there is nothing to copy to.
    if (device) {
        CHECK(device->deviceType() == Tensor::GPU && device->deviceId() == 0);
        CHECK(device->size() == 4 && device->data() != bytes);
        std::unique_ptr<Tensor> twin(device->clone());
        CHECK(twin && twin->deviceType() == Tensor::GPU);
        Buffer wrapped = device->wrap(NVBUF_COLOR_FORMAT_GRAY8);
        CHECK(!wrapped);  // rank 1 is not a frame
    }
    std::printf("toGPU: %s\n", device ? "device copy" : "no device");
}

void wrap_makes_a_frame_buffer()
{
    // 2x3 RGBA, HWC.
    std::vector<uint8_t> pixels(2 * 3 * 4);
    for (size_t i = 0; i < pixels.size(); ++i)
        pixels[i] = static_cast<uint8_t>(i);
    const int64_t shape[] = {2, 3, 4};
    Tensor rgba(3, Tensor::UNSIGNED, 8, shape, nullptr, pixels.data(), "HWC", 0, Tensor::CPU,
                nullptr);
    Buffer buffer = rgba.wrap(NVBUF_COLOR_FORMAT_RGBA);
    CHECK(buffer && buffer.size() == 24);
    std::vector<uint8_t> back;
    buffer.read([&](const void *data, size_t len) {
        back.assign(static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + len);
        return len;
    });
    CHECK(back == pixels);
    // The buffer has its own copy.
    pixels[0] = 99;
    buffer.read([&](const void *data, size_t) {
        CHECK(static_cast<const uint8_t *>(data)[0] == 0);
        return size_t(0);
    });
    // A pitched view wraps as packed rows.
    std::vector<uint8_t> pitched(2 * 16, 0xEE);
    for (int h = 0; h < 2; ++h)
        for (int i = 0; i < 12; ++i)
            pitched[h * 16 + i] = static_cast<uint8_t>(h * 12 + i);
    const int64_t rgb_shape[] = {2, 4, 3};
    const int64_t rgb_strides[] = {16, 3, 1};
    Tensor rgb(3, Tensor::UNSIGNED, 8, rgb_shape, rgb_strides, pitched.data(), "HWC", 0,
               Tensor::CPU, nullptr);
    Buffer rows = rgb.wrap(NVBUF_COLOR_FORMAT_RGB);
    CHECK(rows.size() == 24);
    bool packed = true;
    rows.read([&](const void *data, size_t len) {
        for (size_t i = 0; i < len; ++i)
            packed &= static_cast<const uint8_t *>(data)[i] == i;
        return len;
    });
    CHECK(packed);
    // The channel count must be the format's, the data 8-bit, the layout HWC.
    CHECK(!rgba.wrap(NVBUF_COLOR_FORMAT_RGB));
    CHECK(rgb.wrap(NVBUF_COLOR_FORMAT_BGR).size() == 24);
    CHECK(!rgb.wrap(NVBUF_COLOR_FORMAT_NV12));
    float floats[2 * 3 * 4] = {};
    Tensor wide(3, Tensor::FLOAT, 32, shape, nullptr, floats, "HWC", 0, Tensor::CPU, nullptr);
    CHECK(!wide.wrap(NVBUF_COLOR_FORMAT_RGBA));
    const int64_t flat_shape[] = {24};
    Tensor flat(1, Tensor::UNSIGNED, 8, flat_shape, nullptr, pixels.data(), "", 0, Tensor::CPU,
                nullptr);
    CHECK(!flat.wrap(NVBUF_COLOR_FORMAT_GRAY8));
    const int64_t gray_shape[] = {2, 12, 1};
    Tensor gray(3, Tensor::UNSIGNED, 8, gray_shape, nullptr, pixels.data(), "HWC", 0, Tensor::CPU,
                nullptr);
    CHECK(gray.wrap(NVBUF_COLOR_FORMAT_GRAY8).size() == 24);
    Tensor nothing(3, Tensor::UNSIGNED, 8, shape, nullptr, nullptr, "HWC", 0, Tensor::CPU, nullptr);
    CHECK(!nothing.wrap(NVBUF_COLOR_FORMAT_RGBA));
}

void extract_views_a_frame_of_the_batch()
{
    // An RGBA frame: extract(0) is an HWC view of its pixels.
    std::unique_ptr<Tensor> tensor;
    {
        VideoBuffer frame(8, 4, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_SYSTEM);
        frame.write([](void *data, size_t len) {
            for (size_t i = 0; i < len; ++i)
                static_cast<uint8_t *>(data)[i] = static_cast<uint8_t>(i);
            return len;
        });
        tensor.reset(frame.extract(0));
        CHECK(tensor != nullptr);
        CHECK(frame.extract(1) == nullptr);  // one frame in the batch
    }
    // The view keeps the frame alive after the buffer is gone.
    CHECK(tensor->rank() == 3 && (tensor->shape() == TensorShape{4, 8, 4}));
    CHECK(tensor->dtype() == Tensor::UNSIGNED && tensor->bits() == 8);
    CHECK(tensor->stride(0) == 32 && tensor->stride(1) == 4 && tensor->stride(2) == 1);
    CHECK(tensor->deviceType() == Tensor::CPU && tensor->size() == 128);
    CHECK(static_cast<uint8_t *>(tensor->data())[33] == 33);

    // The appsrc sample's round trip: extract(0).clone(), then wrap.
    std::unique_ptr<Tensor> copy(tensor->clone());
    Buffer again = copy->wrap(NVBUF_COLOR_FORMAT_RGBA);
    bool same = again.size() == 128;
    again.read([&](const void *data, size_t len) {
        for (size_t i = 0; i < len; ++i)
            same &= static_cast<const uint8_t *>(data)[i] == static_cast<uint8_t>(i);
        return len;
    });
    CHECK(same);

    // Three-channel and single-channel frames.
    VideoBuffer rgb(4, 2, NVBUF_COLOR_FORMAT_RGB, NVBUF_MEM_SYSTEM);
    std::unique_ptr<Tensor> rgb_view(rgb.extract(0));
    CHECK(rgb_view && (rgb_view->shape() == TensorShape{2, 4, 3}));
    VideoBuffer gray(4, 2, NVBUF_COLOR_FORMAT_GRAY8, NVBUF_MEM_SYSTEM);
    std::unique_ptr<Tensor> gray_view(gray.extract(0));
    CHECK(gray_view && (gray_view->shape() == TensorShape{2, 4, 1}));
    // Planar frames are not one HWC tensor.
    VideoBuffer nv12(4, 2, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
    CHECK(nv12.extract(0) == nullptr);
    // Bytes that are no frame give no tensor.
    Buffer bytes(std::vector<uint8_t>{1, 2, 3});
    CHECK(bytes.extract(0) == nullptr);
    CHECK(Buffer().extract(0) == nullptr);

    // A device frame is a GPU tensor of that device.
    NvBufSurfaceParams params{};
    params.width = 2;
    params.height = 2;
    params.pitch = 8;
    params.colorFormat = NVBUF_COLOR_FORMAT_BGRx;
    params.dataPtr = reinterpret_cast<void *>(0x1000);
    NvBufSurface described{};
    described.batchSize = 1;
    described.numFilled = 1;
    described.gpuId = 1;
    described.memType = NVBUF_MEM_CUDA_DEVICE;
    described.surfaceList = &params;
    GstBuffer *descriptor = gst_buffer_new_memdup(&described, sizeof described);
    Buffer device(descriptor);
    gst_buffer_unref(descriptor);
    std::unique_ptr<Tensor> device_view(device.extract(0));
    CHECK(device_view && device_view->deviceType() == Tensor::GPU && device_view->deviceId() == 1 &&
          device_view->data() == params.dataPtr);
    VideoBuffer real_device(4, 2, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    if (real_device) {
        // A device frame copies on its device and wraps back into a device frame.
        std::unique_ptr<Tensor> view(real_device.extract(0));
        std::unique_ptr<Tensor> twin(view ? view->clone() : nullptr);
        CHECK(twin && twin->deviceType() == Tensor::GPU && twin->size() == 32);
        CHECK(twin && twin->wrap(NVBUF_COLOR_FORMAT_RGBA));
    }
    else {
        // Without a device a device tensor cannot be copied or wrapped.
        CHECK(device_view->clone() == nullptr);
        CHECK(device_view->toGPU(0) == nullptr);
        CHECK(!device_view->wrap(NVBUF_COLOR_FORMAT_BGRx));
    }
    // A frame without memory gives no tensor.
    params.dataPtr = nullptr;
    GstBuffer *empty = gst_buffer_new_memdup(&described, sizeof described);
    Buffer no_memory(empty);
    gst_buffer_unref(empty);
    CHECK(no_memory.extract(0) == nullptr);

    // buffer.hpp's static wrap(Tensor*) returns nothing to wrap into: it
    // leaves the tensor as it is.
    Buffer::wrap(copy.get());
    CHECK(copy->size() == 128);
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    tensor_reports_its_configuration();
    clone_copies_into_memory_of_its_own();
    to_gpu_copies_to_a_device();
    wrap_makes_a_frame_buffer();
    extract_views_a_frame_of_the_batch();
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
