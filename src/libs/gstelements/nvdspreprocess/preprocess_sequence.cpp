/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * CustomSequenceTensorPreparation bridge. The unmodified sequence library is
 * dlopen'd. This file includes the NVIDIA custom-lib header through the HIP
 * cuda shim; preprocess_hip.cu does not.
 */
/* GLib and libstdc++ must be parsed before HIP. host_defines.h redefines
 * __noinline__, which breaks glib's __has_attribute, and hip's iosfwd
 * forward-declares std::string before its std::hash specialization. */
#include "preprocess_sequence.h"
#include "preprocess_roi.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "cuda_shim/cuda_stream_abi.h"
#include "nvdspreprocess_interface.h"

#include "nvbufsurface.h"
#include "nvds_roi_meta.h"
#include "preprocess_hip.h"
#include "preprocess_tensor.h"
#include "../mux/mux_surface_meta.h"

GST_DEBUG_CATEGORY_STATIC(nvdspreprocess_sequence_debug);
#define GST_CAT_DEFAULT nvdspreprocess_sequence_debug

typedef CustomCtx *(*SeqInitFn)(CustomInitParams);
typedef void (*SeqDeinitFn)(CustomCtx *);
typedef NvDsPreProcessStatus (*SeqPrepFn)(CustomCtx *, NvDsPreProcessBatch *,
                                          NvDsPreProcessCustomBuf *&, CustomTensorParams &,
                                          NvDsPreProcessAcquirer *);

namespace {

class HipTensorAcquirer : public NvDsPreProcessAcquirer {
public:
    explicit HipTensorAcquirer(uint64_t bytes) : bytes_(bytes) {}
    NvDsPreProcessCustomBuf *acquire() override
    {
        auto *buf = new NvDsPreProcessCustomBuf();
        buf->memory_ptr = nullptr;
        if (nvdspreprocess_hip_alloc(&buf->memory_ptr, bytes_) != 0) {
            delete buf;
            return nullptr;
        }
        return buf;
    }
    gboolean release(NvDsPreProcessCustomBuf *buf) override
    {
        if (!buf)
            return TRUE;
        nvdspreprocess_hip_free(buf->memory_ptr);
        buf->memory_ptr = nullptr;
        delete buf;
        return TRUE;
    }

private:
    uint64_t bytes_;
};

struct HeldRoi {
    int source_id = -1;
    gint frame_num = 0;
    int frame_w = 0;
    int frame_h = 0;
    NvDsPreprocessRoi roi{};
    uint8_t *device_rgb = nullptr;
};

struct SequenceSession {
    void *lib = nullptr;
    SeqInitFn init = nullptr;
    SeqDeinitFn deinit = nullptr;
    SeqPrepFn prepare = nullptr;
    CustomCtx *ctx = nullptr;
    std::optional<HipTensorAcquirer> acquirer;
    gchar *config_path = nullptr;
    /* The tensor params initLib received, handed back with every batch. */
    NvDsPreProcessTensorParams tensor_params;
    int N = 0, C = 0, S = 0, H = 0, W = 0;
    uint64_t bytes = 0;
    /* Explicit multi-source groups. Empty means submit each mux batch as it arrives. */
    std::vector<int> lock_sources;
    std::unordered_map<int, std::vector<HeldRoi>> held;
};

struct SrcPlane {
    const uint8_t *p0 = nullptr;
    const uint8_t *p1 = nullptr;
    int width = 0;
    int height = 0;
    int stride0 = 0;
    int stride1 = 0;
    int nv12 = 0;
    std::vector<uint8_t> own0;
    std::vector<uint8_t> own1;
};

static uint8_t sat8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

static void yuv_to_rgb(int y, int u, int v, uint8_t *r, uint8_t *g, uint8_t *b)
{
    int c = y - 16;
    int d = u - 128;
    int e = v - 128;
    *r = sat8((298 * c + 409 * e + 128) >> 8);
    *g = sat8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = sat8((298 * c + 516 * d + 128) >> 8);
}

static bool copy_device_plane(std::vector<uint8_t> *dst, const void *src, int stride, int height)
{
    if (!dst || !src || stride <= 0 || height <= 0)
        return false;
    const size_t bytes = (size_t)stride * (size_t)height;
    dst->resize(bytes);
    return nvdspreprocess_hip_copy_to_host(dst->data(), src, bytes) == 0;
}

static bool load_device_surface(SrcPlane *out, NvBufSurface *surface, guint index)
{
    if (!surface || surface->memType != NVBUF_MEM_CUDA_DEVICE || !surface->surfaceList ||
        index >= surface->numFilled)
        return false;
    NvBufSurfaceParams *sp = &surface->surfaceList[index];
    if (!sp->dataPtr)
        return false;
    const int nv12 = sp->colorFormat == NVBUF_COLOR_FORMAT_NV12;
    const int rgba = sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA;
    if (!nv12 && !rgba)
        return false;
    out->width = (int)sp->width;
    out->height = (int)sp->height;
    out->nv12 = nv12;
    int stride0 = sp->planeParams.num_planes > 0 ? (int)sp->planeParams.pitch[0] : (int)sp->pitch;
    if (stride0 <= 0)
        stride0 = nv12 ? out->width : out->width * 4;
    int stride1 = sp->planeParams.num_planes > 1 ? (int)sp->planeParams.pitch[1] : stride0;
    out->stride0 = stride0;
    out->stride1 = stride1 > 0 ? stride1 : stride0;
    const uint8_t *p0 = (const uint8_t *)sp->dataPtr +
                        (sp->planeParams.num_planes > 0 ? sp->planeParams.offset[0] : 0);
    if (!copy_device_plane(&out->own0, p0, out->stride0, out->height))
        return false;
    out->p0 = out->own0.data();
    if (nv12) {
        const uint8_t *p1 = sp->planeParams.num_planes > 1
                                ? (const uint8_t *)sp->dataPtr + sp->planeParams.offset[1]
                                : p0 + (size_t)out->stride0 * (size_t)out->height;
        int uv_h = out->height / 2;
        if (uv_h < 1)
            uv_h = 1;
        if (!copy_device_plane(&out->own1, p1, out->stride1, uv_h))
            return false;
        out->p1 = out->own1.data();
    }
    return out->p0 && (!nv12 || out->p1);
}

static bool load_gst_frame(SrcPlane *out, GstVideoFrame *fallback)
{
    if (!fallback)
        return false;
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(fallback);
    out->width = (int)GST_VIDEO_FRAME_WIDTH(fallback);
    out->height = (int)GST_VIDEO_FRAME_HEIGHT(fallback);
    out->stride0 = (int)GST_VIDEO_FRAME_PLANE_STRIDE(fallback, 0);
    out->p0 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(fallback, 0);
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        out->nv12 = 1;
        out->stride1 = (int)GST_VIDEO_FRAME_PLANE_STRIDE(fallback, 1);
        out->p1 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(fallback, 1);
        return out->p0 && out->p1;
    }
    if (fmt == GST_VIDEO_FORMAT_RGBA)
        return out->p0 != nullptr;
    return false;
}

/* Host map path copies before unmap. Device path is handled above. */
static bool load_host_surface(SrcPlane *out, NvBufSurface *surface, guint index)
{
    if (!surface || !surface->surfaceList || index >= surface->numFilled)
        return false;
    NvBufSurfaceParams *sp = &surface->surfaceList[index];
    if (NvBufSurfaceMap(surface, (int)index, -1, NVBUF_MAP_READ) != 0)
        return false;
    const int nv12 = sp->colorFormat == NVBUF_COLOR_FORMAT_NV12;
    const int rgba = sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA;
    bool ok = false;
    if ((nv12 || rgba) && sp->mappedAddr.addr[0]) {
        out->width = (int)sp->width;
        out->height = (int)sp->height;
        out->nv12 = nv12;
        out->stride0 = sp->planeParams.num_planes > 0 ? (int)sp->planeParams.pitch[0] : (int)sp->pitch;
        if (out->stride0 <= 0)
            out->stride0 = nv12 ? out->width : out->width * 4;
        const size_t ybytes = (size_t)out->stride0 * (size_t)out->height;
        out->own0.resize(ybytes);
        memcpy(out->own0.data(), sp->mappedAddr.addr[0], ybytes);
        out->p0 = out->own0.data();
        if (nv12 && sp->planeParams.num_planes > 1 && sp->mappedAddr.addr[1]) {
            out->stride1 = (int)sp->planeParams.pitch[1];
            int uv_h = out->height / 2;
            if (uv_h < 1)
                uv_h = 1;
            if (out->stride1 <= 0)
                out->stride1 = out->stride0;
            out->own1.resize((size_t)out->stride1 * (size_t)uv_h);
            memcpy(out->own1.data(), sp->mappedAddr.addr[1], out->own1.size());
            out->p1 = out->own1.data();
        }
        ok = out->p0 && (!nv12 || out->p1);
    }
    NvBufSurfaceUnMap(surface, (int)index, -1);
    return ok;
}

static void sample_rgb(const SrcPlane &src, int x, int y, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    if (x >= src.width)
        x = src.width - 1;
    if (y >= src.height)
        y = src.height - 1;
    if (src.nv12) {
        int Y = src.p0[(size_t)y * (size_t)src.stride0 + (size_t)x];
        int uv_y = y / 2;
        int uv_x = (x & ~1);
        const uint8_t *uv = src.p1 + (size_t)uv_y * (size_t)src.stride1 + (size_t)uv_x;
        yuv_to_rgb(Y, uv[0], uv[1], r, g, b);
        return;
    }
    const uint8_t *p = src.p0 + (size_t)y * (size_t)src.stride0 + (size_t)x * 4u;
    *r = p[0];
    *g = p[1];
    *b = p[2];
}

static bool scale_roi_rgb(const SrcPlane &src, const NvDsPreprocessRoi &roi, int H, int W,
                          std::vector<uint8_t> *packed)
{
    if (!src.p0 || H <= 0 || W <= 0 || roi.width < 1.f || roi.height < 1.f)
        return false;
    packed->assign((size_t)H * (size_t)W * 3u, 0);
    const int rx = (int)roi.left;
    const int ry = (int)roi.top;
    const int rw = (int)roi.width;
    const int rh = (int)roi.height;
    for (int y = 0; y < H; y++) {
        int sy = ry + (int)((int64_t)y * rh / H);
        for (int x = 0; x < W; x++) {
            int sx = rx + (int)((int64_t)x * rw / W);
            uint8_t *dst = packed->data() + ((size_t)y * (size_t)W + (size_t)x) * 3u;
            sample_rgb(src, sx, sy, &dst[0], &dst[1], &dst[2]);
        }
    }
    return true;
}

static bool group_has_src(const NvDsPreprocessGroup &g, int src_id)
{
    if (g.src_ids.empty())
        return true;
    for (int id : g.src_ids) {
        if (id == src_id || id == -1)
            return true;
    }
    return false;
}

struct Picked {
    NvDsPreprocessRoi roi;
    NvDsFrameMeta *frame = nullptr;
    guint batch_id = 0;
};

/* As in the tensor path: a configured ROI is clipped like gstnvdspreprocess.cpp,
 * one that names no pixels fails the buffer (*ok = false), and the sampled
 * rectangle is clamped in double so its published metadata stays in the frame. */
static std::vector<Picked> pick_rois(const NvDsPreprocessCfg *cfg, NvDsFrameMeta *frame, int fw,
                                     int fh, guint batch_id, bool *ok)
{
    std::vector<Picked> out;
    const int src_id = frame ? (int)frame->source_id : 0;
    const auto &groups = cfg->groups;
    if (groups.empty()) {
        NvDsPreprocessRoi full{0.f, 0.f, (float)fw, (float)fh};
        clamp_roi(&full, fw, fh);
        out.push_back({full, frame, batch_id});
        return out;
    }
    for (const auto &g : groups) {
        if (!group_has_src(g, src_id))
            continue;
        if (g.process_on_roi) {
            for (const auto &pair : g.rois) {
                if (pair.first != src_id && pair.first != -1)
                    continue;
                for (const auto &roi : pair.second) {
                    NvDsPreprocessRoi r = clip_config_roi(roi, fw, fh);
                    if (!(r.width > 0.f) || !(r.height > 0.f))
                        *ok = false;
                    clamp_roi(&r, fw, fh);
                    out.push_back({r, frame, batch_id});
                }
            }
        }
        else {
            NvDsPreprocessRoi full{0.f, 0.f, (float)fw, (float)fh};
            clamp_roi(&full, fw, fh);
            out.push_back({full, frame, batch_id});
        }
    }
    return out;
}

/* Two or more explicit src-ids share one sequence index. A wildcard or a
 * single source keeps the per-batch submit path. */
static std::vector<int> lockstep_sources(const NvDsPreprocessCfg *cfg)
{
    std::vector<int> ids;
    if (!cfg)
        return ids;
    for (const auto &g : cfg->groups) {
        if (g.src_ids.empty())
            return {};
        for (int id : g.src_ids) {
            if (id < 0)
                return {};
            if (std::find(ids.begin(), ids.end(), id) == ids.end())
                ids.push_back(id);
        }
    }
    if (ids.size() < 2)
        return {};
    std::sort(ids.begin(), ids.end());
    return ids;
}

static void held_release(HeldRoi *held)
{
    if (!held || !held->device_rgb)
        return;
    nvdspreprocess_hip_free(held->device_rgb);
    held->device_rgb = nullptr;
}

static void held_clear(SequenceSession *session)
{
    if (!session)
        return;
    for (auto &kv : session->held) {
        for (auto &held : kv.second)
            held_release(&held);
    }
    session->held.clear();
}

/* FP32 bytes of shape, 0 when it is empty, has a dimension <= 0 or overflows. */
static uint64_t tensor_bytes(const std::vector<int> &shape)
{
    if (shape.empty())
        return 0;
    uint64_t n = 1;
    for (int d : shape) {
        if (d <= 0 || n > UINT64_MAX / (uint64_t)d)
            return 0;
        n *= (uint64_t)d;
    }
    if (n > UINT64_MAX / sizeof(float))
        return 0;
    return n * sizeof(float);
}

/* Runs the library on one batch and publishes what it returns. As in the DS
 * output loop (src/gst-plugins/gst-nvdspreprocess/gstnvdspreprocess.cpp),
 * the library is handed the configured tensor params, with buffer_size
 * scaled to the unit count, and the units' ROI metas; a batch whose
 * sequence is not ready still carries its ROI metas without a tensor
 * (attach_user_meta_at_batch_level), and so does a batch the library failed
 * on: DS attaches the ROI metas without a tensor and goes on. FALSE only
 * when the metadata cannot be attached. */
static gboolean prepare_and_publish(SequenceSession *session, NvDsPreProcessBatch *custom,
                                    NvDsBatchMeta *batch, const NvDsPreprocessCfg *cfg,
                                    guint gpu_id, guint *meta_id)
{
    NvDsPreProcessCustomBuf *prepared = nullptr;
    CustomTensorParams tensor{};
    tensor.params = session->tensor_params;
    tensor.params.buffer_size = session->bytes * custom->units.size() / (uint64_t)session->N;
    for (const auto &unit : custom->units)
        tensor.seq_params.roi_vector.push_back(unit.roi_meta);
    NvDsPreProcessStatus status =
        session->prepare(session->ctx, custom, prepared, tensor, &*session->acquirer);
    const auto &shape = tensor.params.network_input_shape;
    uint64_t bytes = 0;
    const char *why = nullptr;
    if (status == NVDSPREPROCESS_TENSOR_NOT_READY)
        why = "";
    else if (status != NVDSPREPROCESS_SUCCESS)
        why = "failed";
    else if (!prepared || !prepared->memory_ptr)
        why = "returned no tensor buffer";
    /* A guard DS lacks: DS publishes the returned shape as is, and a shape
     * larger than the buffer the library acquired sends every reader past
     * the allocation. */
    else if (!(bytes = tensor_bytes(shape)) || bytes > session->bytes)
        why = "returned a tensor shape larger than its buffer";
    if (why) {
        if (why[0])
            GST_WARNING("CustomSequenceTensorPreparation %s (status %d); the batch carries its "
                        "ROIs without a tensor",
                        why, (int)status);
        if (prepared)
            session->acquirer->release(prepared);
        std::vector<NvDsRoiMeta> rois;
        for (const auto &unit : custom->units)
            rois.push_back(unit.roi_meta);
        return nvdspreprocess_publish_rois(batch, cfg, rois.data(), (int)rois.size());
    }
    void *stolen = prepared->memory_ptr;
    prepared->memory_ptr = nullptr;
    delete prepared;
    std::vector<int> dims(shape.begin(), shape.end());
    return nvdspreprocess_publish_device_tensor(
        batch, stolen, bytes, dims.data(), (int)dims.size(), cfg,
        tensor.params.tensor_name.empty() ? nullptr : tensor.params.tensor_name.c_str(), gpu_id,
        tensor.seq_params.roi_vector.data(), (int)tensor.seq_params.roi_vector.size(), meta_id);
}

/* One frame from every configured source, at the same mux frame_num.
 * Frame metas are acquired into this buffer's batch so the ROI pointers stay
 * live for nvinfer and the metadata probe. Returns FALSE only when the custom
 * library or the publish path failed. TENSOR_NOT_READY is success. */
static gboolean submit_held(SequenceSession *session, GstBuffer *buf, NvDsBatchMeta *batch,
                            const NvDsPreprocessCfg *cfg, guint gpu_id, guint *meta_id,
                            const std::vector<HeldRoi> &step)
{
    if (step.empty())
        return TRUE;
    std::vector<NvBufSurfaceParams> converted(step.size());
    NvDsPreProcessBatch custom{};
    custom.inbuf = buf;
    custom.batch_meta = batch;
    custom.scaling_pool_format = NvDsPreProcessFormat_RGB;
    custom.pitch = (uint32_t)session->W * 3u;
    for (size_t i = 0; i < step.size(); i++) {
        const HeldRoi &held = step[i];
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        if (!frame)
            return FALSE;
        frame->pad_index = (guint)held.source_id;
        frame->source_id = (guint)held.source_id;
        frame->batch_id = (guint)held.source_id;
        frame->frame_num = held.frame_num;
        frame->source_frame_width = (guint)(held.frame_w > 0 ? held.frame_w : 1);
        frame->source_frame_height = (guint)(held.frame_h > 0 ? held.frame_h : 1);
        frame->pipeline_width = frame->source_frame_width;
        frame->pipeline_height = frame->source_frame_height;
        nvds_add_frame_meta_to_batch(batch, frame);

        memset(&converted[i], 0, sizeof converted[i]);
        converted[i].width = (uint32_t)session->W;
        converted[i].height = (uint32_t)session->H;
        converted[i].pitch = (uint32_t)session->W * 3u;
        converted[i].dataPtr = held.device_rgb;
        NvDsPreProcessUnit unit{};
        unit.frame_meta = frame;
        unit.frame_num = (gulong)held.frame_num;
        unit.batch_index = frame->batch_id;
        unit.converted_frame_ptr = held.device_rgb;
        unit.roi_meta.roi.left = held.roi.left;
        unit.roi_meta.roi.top = held.roi.top;
        unit.roi_meta.roi.width = held.roi.width;
        unit.roi_meta.roi.height = held.roi.height;
        unit.roi_meta.converted_buffer = &converted[i];
        unit.roi_meta.frame_meta = frame;
        unit.roi_meta.scale_ratio_x =
            held.roi.width > 0.f ? (gdouble)session->W / (gdouble)held.roi.width : 1.0;
        unit.roi_meta.scale_ratio_y =
            held.roi.height > 0.f ? (gdouble)session->H / (gdouble)held.roi.height : 1.0;
        unit.roi_meta.offset_left = 0;
        unit.roi_meta.offset_top = 0;
        custom.units.push_back(unit);
    }
    return prepare_and_publish(session, &custom, batch, cfg, gpu_id, meta_id);
}

/* Submit the longest prefix where every configured source has the same frame_num. */
static gboolean drain_lockstep(SequenceSession *session, GstBuffer *buf, NvDsBatchMeta *batch,
                               const NvDsPreprocessCfg *cfg, guint gpu_id, guint *meta_id)
{
    while (true) {
        gint frame = 0;
        bool have = false;
        bool ready = true;
        for (int src : session->lock_sources) {
            auto it = session->held.find(src);
            if (it == session->held.end() || it->second.empty()) {
                ready = false;
                break;
            }
            gint front = it->second.front().frame_num;
            if (!have) {
                frame = front;
                have = true;
            }
            else if (front != frame) {
                ready = false;
                break;
            }
        }
        if (!ready)
            return TRUE;
        std::vector<HeldRoi> step;
        for (int src : session->lock_sources) {
            auto &queued = session->held[src];
            while (!queued.empty() && queued.front().frame_num == frame) {
                step.push_back(std::move(queued.front()));
                queued.erase(queued.begin());
            }
        }
        gboolean ok = submit_held(session, buf, batch, cfg, gpu_id, meta_id, step);
        for (auto &held : step)
            held_release(&held);
        if (!ok)
            return FALSE;
    }
}

} /* namespace */

void *nvdspreprocess_sequence_open(NvDsPreprocessCfg *cfg, const char *config_path, guint gpu_id)
{
    GST_DEBUG_CATEGORY_INIT(nvdspreprocess_sequence_debug, "nvdspreprocess", 0,
                            "nvdspreprocess sequence path");
    if (!cfg || !cfg->sequence_custom || cfg->custom_lib_path.empty())
        return nullptr;
    if (cfg->network_input_shape.size() != 5) {
        cfg->error_reason = "sequence tensor shape must have five dimensions";
        return nullptr;
    }
    if (!nvdspreprocess_hip_available() || nvdspreprocess_hip_select_device(gpu_id) != 0) {
        cfg->error_reason = "sequence preprocess requires a HIP device";
        g_warning("nvdspreprocess: %s", cfg->error_reason.c_str());
        return nullptr;
    }
    const uint64_t bytes = tensor_bytes(cfg->network_input_shape);
    if (!bytes) {
        cfg->error_reason = "sequence tensor shape is not allocatable";
        return nullptr;
    }
    void *lib = dlopen(cfg->custom_lib_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        /* dlerror() clears the error it returns: read it once. */
        const char *why = dlerror();
        cfg->error_reason = std::string("sequence custom library failed to load: ") +
                            (why ? why : cfg->custom_lib_path);
        g_warning("nvdspreprocess: %s", cfg->error_reason.c_str());
        return nullptr;
    }
    auto *session = new SequenceSession();
    session->lib = lib;
    session->init = (SeqInitFn)dlsym(lib, "initLib");
    session->deinit = (SeqDeinitFn)dlsym(lib, "deInitLib");
    session->prepare = (SeqPrepFn)dlsym(lib, "CustomSequenceTensorPreparation");
    session->bytes = bytes;
    session->lock_sources = lockstep_sources(cfg);
    session->N = cfg->network_input_shape[0];
    session->C = cfg->network_input_shape[1];
    session->S = cfg->network_input_shape[2];
    session->H = cfg->network_input_shape[3];
    session->W = cfg->network_input_shape[4];
    session->config_path = g_strdup(config_path ? config_path : "");
    if (!session->init || !session->deinit || !session->prepare) {
        cfg->error_reason = "sequence custom library is missing initLib, deInitLib, or "
                            "CustomSequenceTensorPreparation";
        g_warning("nvdspreprocess: %s", cfg->error_reason.c_str());
        nvdspreprocess_sequence_close(session);
        return nullptr;
    }
    CustomInitParams init{};
    init.unique_id = cfg->unique_id;
    init.tensor_params.network_input_order =
        (NvDsPreProcessNetworkInputOrder)cfg->network_input_order;
    init.tensor_params.network_input_shape = cfg->network_input_shape;
    init.tensor_params.network_color_format = (NvDsPreProcessFormat)cfg->network_color_format;
    init.tensor_params.data_type = (NvDsDataType)cfg->tensor_data_type;
    init.tensor_params.memory_type = NVBUF_MEM_CUDA_DEVICE;
    init.tensor_params.tensor_name =
        cfg->tensor_name.empty() ? std::string("input_rgb") : cfg->tensor_name;
    init.tensor_params.buffer_size = bytes;
    init.config_file_path = session->config_path;
    session->tensor_params = init.tensor_params;
    for (const auto &kv : cfg->user_configs)
        init.user_configs.emplace(kv.first, kv.second);
    session->acquirer.emplace(bytes);
    session->ctx = session->init(init);
    if (!session->ctx) {
        cfg->error_reason = "CustomSequenceTensorPreparation initLib failed";
        g_warning("nvdspreprocess: %s", cfg->error_reason.c_str());
        nvdspreprocess_sequence_close(session);
        return nullptr;
    }
    return session;
}

void nvdspreprocess_sequence_close(void *handle)
{
    auto *session = (SequenceSession *)handle;
    if (!session)
        return;
    held_clear(session);
    if (session->ctx && session->deinit)
        session->deinit(session->ctx);
    session->ctx = nullptr;
    session->acquirer.reset();
    if (session->lib)
        dlclose(session->lib);
    g_free(session->config_path);
    delete session;
}

gboolean nvdspreprocess_sequence_push(void *handle, GstBuffer *buf, NvDsBatchMeta *batch,
                                      GstVideoFrame *vf, const NvDsPreprocessCfg *cfg, guint gpu_id,
                                      guint *meta_id)
{
    auto *session = (SequenceSession *)handle;
    if (!session || !session->ctx || !session->prepare || !session->acquirer || !buf || !batch ||
        !cfg)
        return FALSE;
    if (nvdspreprocess_hip_select_device(gpu_id) != 0)
        return FALSE;
    NvBufSurface *surface = (NvBufSurface *)gst_mini_object_get_qdata(
        GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"));
    if (!surface)
        surface = gst_nv_mux_surface_meta_peek(buf);

    std::vector<Picked> picked;
    bool rois_ok = true;
    if (batch->frame_meta_list) {
        for (GList *l = batch->frame_meta_list; l; l = l->next) {
            auto *frame = (NvDsFrameMeta *)l->data;
            if (!frame)
                continue;
            int fw = frame->pipeline_width ? (int)frame->pipeline_width
                                           : (int)frame->source_frame_width;
            int fh = frame->pipeline_height ? (int)frame->pipeline_height
                                            : (int)frame->source_frame_height;
            if (fw <= 0 && vf)
                fw = (int)GST_VIDEO_FRAME_WIDTH(vf);
            if (fh <= 0 && vf)
                fh = (int)GST_VIDEO_FRAME_HEIGHT(vf);
            auto part =
                pick_rois(cfg, frame, fw > 0 ? fw : 1, fh > 0 ? fh : 1, frame->batch_id, &rois_ok);
            picked.insert(picked.end(), part.begin(), part.end());
        }
    }
    else if (vf) {
        auto part = pick_rois(cfg, nullptr, (int)GST_VIDEO_FRAME_WIDTH(vf),
                              (int)GST_VIDEO_FRAME_HEIGHT(vf), 0, &rois_ok);
        picked.insert(picked.end(), part.begin(), part.end());
    }
    if (!rois_ok)
        return FALSE;
    if (picked.empty())
        return TRUE;

    const bool lockstep = session->lock_sources.size() >= 2;
    std::vector<SrcPlane> planes(picked.size());
    std::vector<uint8_t *> device_rgb(picked.size(), nullptr);
    std::vector<NvBufSurfaceParams> converted(picked.size());
    NvDsPreProcessBatch custom{};
    custom.inbuf = buf;
    custom.batch_meta = batch;
    custom.scaling_pool_format = NvDsPreProcessFormat_RGB;
    custom.pitch = (uint32_t)session->W * 3u;
    bool ok = true;
    for (size_t i = 0; i < picked.size(); i++) {
        bool loaded = false;
        if (surface && surface->memType == NVBUF_MEM_CUDA_DEVICE)
            loaded = load_device_surface(&planes[i], surface, picked[i].batch_id);
        else if (surface)
            loaded = load_host_surface(&planes[i], surface, picked[i].batch_id);
        if (!loaded)
            loaded = load_gst_frame(&planes[i], vf);
        std::vector<uint8_t> packed;
        if (!loaded || !scale_roi_rgb(planes[i], picked[i].roi, session->H, session->W, &packed)) {
            ok = false;
            break;
        }
        void *dev = nullptr;
        if (nvdspreprocess_hip_alloc(&dev, packed.size()) != 0 ||
            nvdspreprocess_hip_copy_to_device(dev, packed.data(), packed.size()) != 0) {
            nvdspreprocess_hip_free(dev);
            ok = false;
            break;
        }
        device_rgb[i] = (uint8_t *)dev;
        if (lockstep) {
            int source = picked[i].frame ? (int)picked[i].frame->source_id : -1;
            if (std::find(session->lock_sources.begin(), session->lock_sources.end(), source) ==
                session->lock_sources.end()) {
                nvdspreprocess_hip_free(dev);
                device_rgb[i] = nullptr;
                continue;
            }
            HeldRoi held;
            held.source_id = source;
            held.frame_num = picked[i].frame ? picked[i].frame->frame_num : 0;
            held.frame_w = picked[i].frame && picked[i].frame->pipeline_width
                               ? (int)picked[i].frame->pipeline_width
                               : planes[i].width;
            held.frame_h = picked[i].frame && picked[i].frame->pipeline_height
                               ? (int)picked[i].frame->pipeline_height
                               : planes[i].height;
            if (held.frame_w <= 0)
                held.frame_w = planes[i].width > 0 ? planes[i].width : 1;
            if (held.frame_h <= 0)
                held.frame_h = planes[i].height > 0 ? planes[i].height : 1;
            held.roi = picked[i].roi;
            held.device_rgb = (uint8_t *)dev;
            device_rgb[i] = nullptr;
            session->held[source].push_back(std::move(held));
            continue;
        }
        memset(&converted[i], 0, sizeof converted[i]);
        converted[i].width = (uint32_t)session->W;
        converted[i].height = (uint32_t)session->H;
        converted[i].pitch = (uint32_t)session->W * 3u;
        converted[i].dataPtr = dev;
        NvDsPreProcessUnit unit{};
        unit.frame_meta = picked[i].frame;
        unit.frame_num = picked[i].frame ? picked[i].frame->frame_num : 0;
        unit.batch_index = picked[i].batch_id;
        unit.converted_frame_ptr = dev;
        unit.roi_meta.roi.left = picked[i].roi.left;
        unit.roi_meta.roi.top = picked[i].roi.top;
        unit.roi_meta.roi.width = picked[i].roi.width;
        unit.roi_meta.roi.height = picked[i].roi.height;
        unit.roi_meta.converted_buffer = &converted[i];
        unit.roi_meta.frame_meta = picked[i].frame;
        unit.roi_meta.scale_ratio_x = (gdouble)session->W / (gdouble)picked[i].roi.width;
        unit.roi_meta.scale_ratio_y = (gdouble)session->H / (gdouble)picked[i].roi.height;
        unit.roi_meta.offset_left = 0;
        unit.roi_meta.offset_top = 0;
        custom.units.push_back(unit);
    }
    if (!ok) {
        for (uint8_t *p : device_rgb)
            nvdspreprocess_hip_free(p);
        return FALSE;
    }
    if (lockstep) {
        for (uint8_t *p : device_rgb)
            nvdspreprocess_hip_free(p);
        return drain_lockstep(session, buf, batch, cfg, gpu_id, meta_id);
    }

    gboolean done = prepare_and_publish(session, &custom, batch, cfg, gpu_id, meta_id);
    for (uint8_t *p : device_rgb)
        nvdspreprocess_hip_free(p);
    return done;
}
