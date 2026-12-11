// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Tensor (includes/tensor.hpp). A tensor describes memory it does not own:
// what owns it is the Context, which the tensor deletes with itself. Strides
// count elements, as DLPack's do (the Python Buffer.extract hands tensors
// out through DLPack), and a tensor built without strides is packed. The
// appsrc sample (sources/apps/python/pipeline_api/deepstream_appsrc_test_app)
// takes buffer.extract(0).clone() and wraps HWC frames back into buffers, so
// clone() makes a packed copy that owns its memory and wrap() copies a
// packed 8-bit HWC frame of the format's channel count.
#include <cstring>
#include <functional>
#include <vector>
#include "tensor.hpp"
#include "runtime_internal.hpp"
#ifdef SERVICE_MAKER_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

namespace deepstream {
class TensorImplementation {
  public:
    unsigned int rank;
    Tensor::DataType dtype;
    unsigned int bits;
    std::vector<uint64_t> shape;
    std::vector<uint64_t> strides;
    void *data;
    unsigned int device_id;
    Tensor::DeviceType device;
};

namespace {
std::vector<uint64_t> packed_strides(const std::vector<uint64_t> &shape)
{
    std::vector<uint64_t> strides(shape.size(), 1);
    for (size_t d = shape.size(); d-- > 1;)
        strides[d - 1] = strides[d] * shape[d];
    return strides;
}

// Calls fn(source byte offset, bytes) for each run of contiguous elements, in
// packed order: whole rows when the last dimension is contiguous, single
// elements otherwise.
void for_each_run(const TensorImplementation &t, const std::function<void(uint64_t, uint64_t)> &fn)
{
    const uint64_t element = t.bits / 8;
    const bool rows = t.rank > 0 && t.strides[t.rank - 1] == 1;
    const uint64_t run = rows ? t.shape[t.rank - 1] : 1;
    const size_t dims = rows ? t.rank - 1 : t.rank;
    uint64_t runs = 1;
    for (size_t d = 0; d < dims; ++d)
        runs *= t.shape[d];
    std::vector<uint64_t> index(dims, 0);
    for (uint64_t r = 0; r < runs; ++r) {
        uint64_t offset = 0;
        for (size_t d = 0; d < dims; ++d)
            offset += index[d] * t.strides[d];
        fn(offset * element, run * element);
        for (size_t d = dims; d-- > 0;) {
            if (++index[d] < t.shape[d])
                break;
            index[d] = 0;
        }
    }
}

// Memory a copy allocated, released with the copy.
class HostMemory final : public Tensor::Context {
  public:
    explicit HostMemory(uint64_t bytes) : data_(new uint8_t[bytes ? bytes : 1])
    {
    }
    ~HostMemory() override
    {
        delete[] data_;
    }
    uint8_t *data_;
};

std::vector<int64_t> signed_dims(const std::vector<uint64_t> &dims)
{
    return std::vector<int64_t>(dims.begin(), dims.end());
}

#ifdef SERVICE_MAKER_HAVE_HIP
class DeviceMemory final : public Tensor::Context {
  public:
    explicit DeviceMemory(void *data) : data_(data)
    {
    }
    ~DeviceMemory() override
    {
        (void)hipFree(data_);
    }
    void *data_;
};
#endif

// A packed copy of `t` in memory of device `device_id`; nullptr without a
// device to copy to.
Tensor *device_copy(const TensorImplementation &t, uint64_t bytes, unsigned int device_id,
                    const std::string &format)
{
#ifdef SERVICE_MAKER_HAVE_HIP
    void *to = nullptr;
    if (hipSetDevice(static_cast<int>(device_id)) != hipSuccess ||
        hipMalloc(&to, bytes ? bytes : 1) != hipSuccess)
        return nullptr;
    auto *out = static_cast<uint8_t *>(to);
    for_each_run(t, [&](uint64_t from, uint64_t len) {
        (void)hipMemcpy(out, static_cast<const uint8_t *>(t.data) + from, len, hipMemcpyDefault);
        out += len;
    });
    const auto shape = signed_dims(t.shape);
    return new Tensor(t.rank, t.dtype, t.bits, shape.data(), nullptr, to, format, device_id,
                      Tensor::GPU, new DeviceMemory(to));
#else
    (void)t;
    (void)bytes;
    (void)device_id;
    (void)format;
    return nullptr;
#endif
}
// A device video frame holding a copy of the HWC tensor `t`; empty without
// a device.
Buffer device_frame(const TensorImplementation &t, NvBufSurfaceColorFormat format)
{
    VideoBuffer frame(t.shape[1], t.shape[0], format, NVBUF_MEM_CUDA_DEVICE, nullptr,
                      static_cast<int>(t.device_id));
    frame.write([&](void *data, size_t len) {
        auto *out = static_cast<uint8_t *>(data);
        for_each_run(t, [&](uint64_t from, uint64_t run) {
#ifdef SERVICE_MAKER_HAVE_HIP
            (void)hipMemcpy(out, static_cast<const uint8_t *>(t.data) + from, run,
                            hipMemcpyDefault);
#else
            (void)from;
#endif
            out += run;
        });
        return len;
    });
    return frame;
}
}  // namespace

unsigned int packed_channels(NvBufSurfaceColorFormat format)
{
    static const std::pair<NvBufSurfaceColorFormat, unsigned int> kPacked[] = {
        {NVBUF_COLOR_FORMAT_GRAY8, 1}, {NVBUF_COLOR_FORMAT_RGB, 3},  {NVBUF_COLOR_FORMAT_BGR, 3},
        {NVBUF_COLOR_FORMAT_RGBA, 4},  {NVBUF_COLOR_FORMAT_BGRA, 4}, {NVBUF_COLOR_FORMAT_ARGB, 4},
        {NVBUF_COLOR_FORMAT_ABGR, 4},  {NVBUF_COLOR_FORMAT_RGBx, 4}, {NVBUF_COLOR_FORMAT_BGRx, 4},
        {NVBUF_COLOR_FORMAT_xRGB, 4},  {NVBUF_COLOR_FORMAT_xBGR, 4}};
    for (const auto &entry : kPacked)
        if (entry.first == format)
            return entry.second;
    return 0;
}

Tensor::Tensor(unsigned int rank, DataType dtype, unsigned int bits, const int64_t shape[],
               const int64_t strides[], void *data, std::string format, unsigned int device_id,
               DeviceType device, Context *context)
    : impl_(nullptr), format_(std::move(format)), context_(context)
{
    impl_ = new TensorImplementation();
    impl_->rank = rank;
    impl_->dtype = dtype;
    impl_->bits = bits;
    impl_->shape.assign(shape, shape + rank);
    impl_->strides =
        strides ? std::vector<uint64_t>(strides, strides + rank) : packed_strides(impl_->shape);
    impl_->data = data;
    impl_->device_id = device_id;
    impl_->device = device;
}
Tensor::~Tensor()
{
    delete impl_;
}
unsigned int Tensor::rank() const
{
    return impl_->rank;
}
TensorShape Tensor::shape() const
{
    return impl_->shape;
}
Tensor::DataType Tensor::dtype() const
{
    return impl_->dtype;
}
unsigned int Tensor::bits() const
{
    return impl_->bits;
}
uint64_t Tensor::stride(unsigned int d) const
{
    return d < impl_->rank ? impl_->strides[d] : 0;
}
void *Tensor::data() const
{
    return impl_->data;
}
unsigned int Tensor::deviceId() const
{
    return impl_->device_id;
}
Tensor::DeviceType Tensor::deviceType() const
{
    return impl_->device;
}
uint64_t Tensor::size() const
{
    uint64_t elements = 1;
    for (const auto dim : impl_->shape)
        elements *= dim;
    return elements * impl_->bits / 8;
}
Tensor *Tensor::clone() const
{
    if (!impl_->data)
        return nullptr;
    if (impl_->device == GPU)
        return device_copy(*impl_, size(), impl_->device_id, format_);
    auto *memory = new HostMemory(size());
    uint8_t *out = memory->data_;
    for_each_run(*impl_, [&](uint64_t from, uint64_t len) {
        std::memcpy(out, static_cast<const uint8_t *>(impl_->data) + from, len);
        out += len;
    });
    const auto shape = signed_dims(impl_->shape);
    return new Tensor(impl_->rank, impl_->dtype, impl_->bits, shape.data(), nullptr, memory->data_,
                      format_, impl_->device_id, CPU, memory);
}
Tensor *Tensor::toGPU(unsigned int device_id) const
{
    return impl_->data ? device_copy(*impl_, size(), device_id, format_) : nullptr;
}
// An HWC frame of the format: 8-bit unsigned values, as many channels as the
// format has. Host tensors become packed bytes, as the Python as_tensor(t,
// "HWC").wrap() gives appsrc; device tensors become a device video frame.
Buffer Tensor::wrap(NvBufSurfaceColorFormat format)
{
    const unsigned int channels = packed_channels(format);
    if (!impl_->data || channels == 0 || impl_->rank != 3 || impl_->shape[2] != channels ||
        impl_->dtype != UNSIGNED || impl_->bits != 8)
        return Buffer();
    if (impl_->device == GPU)
        return device_frame(*impl_, format);
    Buffer buffer(size());
    buffer.write([&](void *data, size_t len) {
        auto *out = static_cast<uint8_t *>(data);
        for_each_run(*impl_, [&](uint64_t from, uint64_t run) {
            std::memcpy(out, static_cast<const uint8_t *>(impl_->data) + from, run);
            out += run;
        });
        return len;
    });
    return buffer;
}
}  // namespace deepstream
