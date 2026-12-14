// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Buffer and VideoBuffer (includes/buffer.hpp) over GstBuffer, the
// OpaqueBuffer the header names. The open modules fix the ownership rules:
// lidar_feeder wraps an OpaqueBuffer and then drops its own reference, so
// Buffer(OpaqueBuffer*) takes a reference of its own; ensemble_render takes
// the buffer with give() and releases it itself; sample_video_feeder hands a
// malloc'ed frame to Buffer(size, data) and expects VideoBuffer::write to
// offer one whole frame.
#include <cstdlib>
#include <cstring>
#include <vector>
#include <gst/gst.h>
#include "buffer.hpp"
#include "gstnvdsmeta.h"
#include "runtime_internal.hpp"
#include "tensor.hpp"
#include "nvds_latency_meta.h"
#ifdef SERVICE_MAKER_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

namespace deepstream {
namespace {
// The NvBufSurface a video buffer's memory holds, as DeepStream elements
// exchange video/x-raw(memory:NVMM) frames; nullptr for other buffers.
NvBufSurface *surface_of(GstBuffer *buffer)
{
    GstMapInfo map;
    if (!buffer || !gst_buffer_map(buffer, &map, GST_MAP_READ))
        return nullptr;
    auto *surface =
        map.size == sizeof(NvBufSurface) ? reinterpret_cast<NvBufSurface *>(map.data) : nullptr;
    gst_buffer_unmap(buffer, &map);
    if (surface && (!surface->surfaceList || surface->batchSize == 0 ||
                    surface->numFilled > surface->batchSize))
        surface = nullptr;
    return surface;
}

GstBuffer *wrap_surface(NvBufSurface *surface)
{
    return gst_buffer_new_wrapped_full(
        GstMemoryFlags(0), surface, sizeof(*surface), 0, sizeof(*surface), surface,
        [](gpointer raw) { NvBufSurfaceDestroy(static_cast<NvBufSurface *>(raw)); });
}

// One unpadded frame: sample_video_feeder fills it with exactly
// width * height * bytes-per-pixel bytes (nvbufsurface.h disablePitchPadding).
NvBufSurface *new_frame(size_t width, size_t height, NvBufSurfaceColorFormat format,
                        NvBufSurfaceMemType memtype, int gpu_id)
{
    NvBufSurfaceAllocateParams params{};
    params.params.width = static_cast<uint32_t>(width);
    params.params.height = static_cast<uint32_t>(height);
    params.params.colorFormat = format;
    params.params.layout = NVBUF_LAYOUT_PITCH;
    params.params.memType = memtype;
    params.params.gpuId = static_cast<uint32_t>(gpu_id);
    params.params.isContiguous = true;
    params.displayscanformat = NVBUF_DISPLAYSCANFORMAT_PROGRESSIVE;
    params.disablePitchPadding = true;
    NvBufSurface *surface = nullptr;
    if (NvBufSurfaceAllocate(&surface, 1, &params) != 0)
        return nullptr;
    surface->numFilled = 1;
    return surface;
}

// Copies a packed frame at `frame` into the surface. Host frames are copied
// row by row; device frames go through NvBufSurfaceCopy from a view of the
// caller's memory.
bool fill_frame(NvBufSurface *target, void *frame)
{
    NvBufSurfaceParams view = target->surfaceList[0];
    uint32_t offset = 0;
    for (uint32_t p = 0; p < view.planeParams.num_planes; ++p) {
        view.planeParams.pitch[p] = view.planeParams.width[p] * view.planeParams.bytesPerPix[p];
        view.planeParams.offset[p] = offset;
        view.planeParams.psize[p] = view.planeParams.pitch[p] * view.planeParams.height[p];
        offset += view.planeParams.psize[p];
    }
    if (target->memType == NVBUF_MEM_SYSTEM) {
        const auto &into = target->surfaceList[0].planeParams;
        for (uint32_t p = 0; p < view.planeParams.num_planes; ++p)
            for (uint32_t row = 0; row < view.planeParams.height[p]; ++row)
                std::memcpy(static_cast<uint8_t *>(target->surfaceList[0].dataPtr) +
                                into.offset[p] + static_cast<size_t>(row) * into.pitch[p],
                            static_cast<uint8_t *>(frame) + view.planeParams.offset[p] +
                                static_cast<size_t>(row) * view.planeParams.pitch[p],
                            view.planeParams.pitch[p]);
        return true;
    }
    view.dataPtr = frame;
    view.pitch = view.planeParams.pitch[0];
    view.dataSize = offset;
    NvBufSurface source = *target;
    source.surfaceList = &view;
    source.isImportedBuf = true;
    source._reserved[0] = nullptr;
    source._reserved[1] = nullptr;
    return NvBufSurfaceCopy(&source, target) == 0;
}

// The frame handed to VideoBuffer becomes the buffer's, as Buffer(size, data)
// owns its data: device memory came from cudaMalloc (sample_video_feeder),
// host memory from malloc.
void release_frame(void *frame, NvBufSurfaceMemType memtype)
{
    if (memtype == NVBUF_MEM_SYSTEM) {
        std::free(frame);
        return;
    }
#ifdef SERVICE_MAKER_HAVE_HIP
    (void)hipFree(frame);
#endif
}
}  // namespace

Buffer::Buffer() : buffer_(nullptr)
{
}
Buffer::Buffer(size_t length, void *data, FreeFunction release)
    : buffer_(data ? gst_buffer_new_wrapped_full(GstMemoryFlags(0), data, length, 0, length, data,
                                                 release ? release : std::free)
                   : gst_buffer_new_allocate(nullptr, length, nullptr))
{
}
Buffer::Buffer(const std::vector<uint8_t> bytes)
    : buffer_(gst_buffer_new_memdup(bytes.data(), bytes.size()))
{
}
Buffer::Buffer(OpaqueBuffer *buffer) : buffer_(buffer ? gst_buffer_ref(buffer) : nullptr)
{
}
Buffer::Buffer(const Buffer &other)
    : buffer_(other.buffer_ ? gst_buffer_ref(other.buffer_) : nullptr), chunk_ids_(other.chunk_ids_)
{
}
Buffer::Buffer(Buffer &&other) noexcept
    : buffer_(other.buffer_), chunk_ids_(std::move(other.chunk_ids_))
{
    other.buffer_ = nullptr;
}
Buffer &Buffer::operator=(const Buffer &other)
{
    if (this != &other) {
        if (other.buffer_)
            gst_buffer_ref(other.buffer_);
        if (buffer_)
            gst_buffer_unref(buffer_);
        buffer_ = other.buffer_;
        chunk_ids_ = other.chunk_ids_;
    }
    return *this;
}
Buffer &Buffer::operator=(Buffer &&other) noexcept
{
    if (this != &other) {
        if (buffer_)
            gst_buffer_unref(buffer_);
        buffer_ = other.buffer_;
        other.buffer_ = nullptr;
        chunk_ids_ = std::move(other.chunk_ids_);
    }
    return *this;
}
Buffer::~Buffer()
{
    if (buffer_)
        gst_buffer_unref(buffer_);
}
Buffer::operator bool() const
{
    return buffer_ != nullptr;
}
size_t Buffer::size() const
{
    return buffer_ ? gst_buffer_get_size(buffer_) : 0;
}
uint64_t Buffer::timestamp() const
{
    return buffer_ ? GST_BUFFER_PTS(buffer_) : GST_CLOCK_TIME_NONE;
}
int32_t Buffer::chunkId(unsigned int batchId) const
{
    return batchId < chunk_ids_.size() ? chunk_ids_[batchId] : -1;
}
// nvds_latency_meta.h: nvds_measure_buffer_latency fills one entry per frame
// of the batch that carries latency metadata.
std::vector<Buffer::Latency> Buffer::measureLatency() const
{
    std::vector<Latency> latencies;
    NvDsBatchMeta *batch = buffer_ ? gst_buffer_get_nvds_batch_meta(buffer_) : nullptr;
    if (!batch)
        return latencies;
    std::vector<NvDsFrameLatencyInfo> frames(g_list_length(batch->frame_meta_list));
    const guint count = frames.empty() ? 0 : nvds_measure_buffer_latency(buffer_, frames.data());
    for (guint i = 0; i < count; ++i)
        latencies.push_back({frames[i].source_id, frames[i].frame_num, frames[i].latency});
    return latencies;
}
size_t Buffer::read(std::function<size_t(const void *data, size_t len)> callable)
{
    GstMapInfo map;
    if (!buffer_ || !gst_buffer_map(buffer_, &map, GST_MAP_READ))
        return 0;
    const size_t result = callable(map.data, map.size);
    gst_buffer_unmap(buffer_, &map);
    return result;
}
size_t Buffer::write(std::function<size_t(void *data, size_t len)> callable)
{
    if (!buffer_)
        return 0;
    // A shared buffer is copied first: the write must not change other holders.
    buffer_ = gst_buffer_make_writable(buffer_);
    GstMapInfo map;
    gst_buffer_map(buffer_, &map, GST_MAP_WRITE);
    const size_t result = callable(map.data, map.size);
    gst_buffer_unmap(buffer_, &map);
    return result;
}
OpaqueBuffer *Buffer::give()
{
    OpaqueBuffer *buffer = buffer_;
    buffer_ = nullptr;
    return buffer;
}
size_t Buffer::batchSize()
{
    NvDsBatchMeta *batch = buffer_ ? gst_buffer_get_nvds_batch_meta(buffer_) : nullptr;
    return batch ? batch->num_frames_in_batch : 1;
}
BatchMetadata Buffer::getBatchMetadata()
{
    return BatchMetadata(buffer_ ? gst_buffer_get_nvds_batch_meta(buffer_) : nullptr);
}
// buffer.hpp: extract() creates "a tensor object with the buffer data". A
// packed frame of the batch is an HWC tensor of 8-bit values over the frame's
// memory (rows a pitch apart), which holds a reference to the buffer for as
// long as the tensor lives. Planar frames are not one HWC tensor.
namespace {
class HeldBuffer final : public Tensor::Context {
  public:
    explicit HeldBuffer(GstBuffer *buffer) : buffer_(gst_buffer_ref(buffer))
    {
    }
    ~HeldBuffer() override
    {
        gst_buffer_unref(buffer_);
    }

  private:
    GstBuffer *buffer_;
};
}  // namespace
Tensor *Buffer::extract(unsigned int batchId)
{
    NvBufSurface *surface = surface_of(buffer_);
    if (!surface || batchId >= surface->numFilled)
        return nullptr;
    const NvBufSurfaceParams &frame = surface->surfaceList[batchId];
    const unsigned int channels = packed_channels(frame.colorFormat);
    if (!channels || !frame.dataPtr)
        return nullptr;
    const int64_t shape[] = {frame.height, frame.width, channels};
    const int64_t strides[] = {frame.pitch, channels, 1};
    const bool host =
        surface->memType == NVBUF_MEM_SYSTEM || surface->memType == NVBUF_MEM_CUDA_PINNED;
    return new Tensor(3, Tensor::UNSIGNED, 8, shape, strides, frame.dataPtr, "HWC", surface->gpuId,
                      host ? Tensor::CPU : Tensor::GPU, new HeldBuffer(buffer_));
}
// buffer.hpp declares the static wrap(Tensor*) "wrap the tensor to a new
// buffer" without a way to hand the buffer back; Tensor::wrap(format) is the
// call that returns one. This one leaves the tensor as it is.
void Buffer::wrap(Tensor *)
{
}

VideoBuffer::VideoBuffer(size_t width, size_t height, NvBufSurfaceColorFormat video_format,
                         NvBufSurfaceMemType memtype, void *mem, int gpu_id)
    : Buffer(), width_(width), height_(height), format_(video_format)
{
    NvBufSurface *surface = new_frame(width, height, video_format, memtype, gpu_id);
    if (surface && mem && !fill_frame(surface, mem)) {
        NvBufSurfaceDestroy(surface);
        surface = nullptr;
    }
    if (mem)
        release_frame(mem, surface ? surface->memType : memtype);
    if (surface)
        buffer_ = wrap_surface(surface);
}
VideoBuffer::VideoBuffer(const Buffer &buffer) : Buffer(buffer), format_(NVBUF_COLOR_FORMAT_INVALID)
{
    if (const NvBufSurface *surface = surface_of(buffer_)) {
        width_ = surface->surfaceList[0].width;
        height_ = surface->surfaceList[0].height;
        format_ = surface->surfaceList[0].colorFormat;
    }
}
// The frame's memory as one block: the host or device address of the first
// frame in the batch and its size.
size_t VideoBuffer::read(std::function<size_t(const void *data, size_t len)> callable)
{
    NvBufSurface *surface = surface_of(buffer_);
    if (!surface)
        return Buffer::read(callable);
    const NvBufSurfaceParams &frame = surface->surfaceList[0];
    return frame.dataPtr ? callable(frame.dataPtr, frame.dataSize) : 0;
}
size_t VideoBuffer::write(std::function<size_t(void *data, size_t len)> callable)
{
    NvBufSurface *surface = surface_of(buffer_);
    if (!surface)
        return Buffer::write(callable);
    const NvBufSurfaceParams &frame = surface->surfaceList[0];
    return frame.dataPtr ? callable(frame.dataPtr, frame.dataSize) : 0;
}
BatchMetadata VideoBuffer::getBatchMetadata()
{
    return Buffer::getBatchMetadata();
}
VideoBuffer VideoBuffer::clone() const
{
    NvBufSurface *surface = surface_of(buffer_);
    if (!surface) {
        GstBuffer *bytes = buffer_ ? gst_buffer_copy_deep(buffer_) : nullptr;
        Buffer wrapped(bytes);
        if (bytes)
            gst_buffer_unref(bytes);
        return VideoBuffer(wrapped);
    }
    VideoBuffer copy(width_, height_, format_, surface->memType, nullptr,
                     static_cast<int>(surface->gpuId));
    NvBufSurface *target = surface_of(copy.buffer_);
    if (!target || NvBufSurfaceCopy(surface, target) != 0)
        return VideoBuffer{Buffer()};
    return copy;
}
}  // namespace deepstream
