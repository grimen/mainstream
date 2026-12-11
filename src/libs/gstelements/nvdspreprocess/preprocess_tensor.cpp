/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "preprocess_tensor.h"

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_roi_gather.h"
#include "nvdspreprocess_meta.h"
#include "custom_preprocess.h"
#include "preprocess_hip.h"
#include "../mux/mux_surface_meta.h"

#include <stdio.h>
#include <string.h>
#include <string>

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>
#include <memory>
#include <unordered_map>
#include <vector>

#ifndef MAINSTREAM_HAVE_HIP
extern "C" {
int nvdspreprocess_hip_available(void)
{
    return 0;
}
int nvdspreprocess_hip_select_device(uint32_t gpu_id)
{
    (void)gpu_id;
    return -1;
}
uint64_t nvdspreprocess_hip_hits(void)
{
    return 0;
}
void nvdspreprocess_hip_reset_hits(void)
{
}
int nvdspreprocess_hip_alloc(void **ptr, uint64_t bytes)
{
    (void)ptr;
    (void)bytes;
    return -1;
}
void nvdspreprocess_hip_free(void *ptr)
{
    (void)ptr;
}
int nvdspreprocess_hip_copy_to_host(void *dst, const void *src, uint64_t bytes)
{
    (void)dst;
    (void)src;
    (void)bytes;
    return -1;
}
int nvdspreprocess_hip_copy_device(void *dst, const void *src, uint64_t bytes)
{
    (void)dst;
    (void)src;
    (void)bytes;
    return -1;
}
int nvdspreprocess_hip_copy_to_device(void *dst, const void *src, uint64_t bytes)
{
    (void)dst;
    (void)src;
    (void)bytes;
    return -1;
}
int nvdspreprocess_hip_roi_to_tensor(const NvDsPreprocessHipJob *job)
{
    (void)job;
    return -1;
}
}
#endif

struct TensorPriv {
    void *ptr = nullptr;
    int on_device = 0;
};

struct CopiedRoiPriv {
    std::vector<std::unique_ptr<NvDsFrameMeta>> frames;
    std::vector<std::unique_ptr<NvDsObjectMeta>> objects;
};

static size_t data_type_size(int dtype)
{
    switch (dtype) {
        case NvDsDataType_UINT8:
        case NvDsDataType_INT8:
            return 1;
        case NvDsDataType_FP16:
            return 2;
        case NvDsDataType_FP32:
        case NvDsDataType_UINT32:
        case NvDsDataType_INT32:
            return 4;
        case NvDsDataType_INT64:
        case NvDsDataType_UINT64:
            return 8;
        default:
            return 0;
    }
}

template <typename T> static T to_integer(float v)
{
    if (!std::isfinite(v))
        return 0;
    long double n = std::trunc((long double)v);
    n = std::max(n, (long double)std::numeric_limits<T>::lowest());
    n = std::min(n, (long double)std::numeric_limits<T>::max());
    return (T)n;
}

template <typename T> static void convert_ints(const float *src, T *dst, size_t count)
{
    for (size_t i = 0; i < count; i++)
        dst[i] = to_integer<T>(src[i]);
}

/* dtype is one of the non-FP32 types data_type_size() accepts. */
static void convert_tensor(const float *src, void *dst, size_t count, int dtype)
{
    switch (dtype) {
        case NvDsDataType_UINT8:
            convert_ints(src, (uint8_t *)dst, count);
            break;
        case NvDsDataType_INT8:
            convert_ints(src, (int8_t *)dst, count);
            break;
        case NvDsDataType_UINT32:
            convert_ints(src, (uint32_t *)dst, count);
            break;
        case NvDsDataType_INT32:
            convert_ints(src, (int32_t *)dst, count);
            break;
        case NvDsDataType_INT64:
            convert_ints(src, (int64_t *)dst, count);
            break;
        case NvDsDataType_UINT64:
            convert_ints(src, (uint64_t *)dst, count);
            break;
        case NvDsDataType_FP16: {
            auto *half = (_Float16 *)dst;
            for (size_t i = 0; i < count; i++)
                half[i] = (_Float16)src[i];
            break;
        }
    }
}

/* The largest float not above v (0 <= v <= INT_MAX). Float holds every
 * integer only up to 2^24; rounding a clamped bound up could move it past
 * the frame edge. */
static float float_at_most(int64_t v)
{
    float f = (float)v;
    if ((int64_t)f > v)
        f = std::nextafter(f, 0.f);
    return f;
}

/* Clamp one axis of a ROI to [0, extent) in double, which holds every float
 * input and every int extent exactly (float arithmetic does not above 2^24).
 * Returns integer pos and len with 0 <= pos, len >= 1 and
 * pos + len <= extent. A NaN pos reads as 0. */
static void clamp_span(double pos, double len, int extent, float *out_pos, float *out_len)
{
    const double e = (double)extent;
    if (!(pos >= 0.0))
        pos = 0.0;
    if (pos >= e)
        pos = e - 1.0;
    if (pos + len > e)
        len = e - pos;
    if (!(len >= 1.0))
        len = 1.0;
    /* Either pos + len <= e (up to a double rounding far below 1, which the
     * integer floor absorbs), or len was set to e - pos, or len was raised
     * to 1 with pos < e: in each case trunc(pos) + trunc(len) <= e. */
    const int64_t ipos = (int64_t)pos;
    const int64_t ilen = (int64_t)len;
    /* Rounding both down keeps the sum <= e; len stays >= 1. */
    *out_pos = float_at_most(ipos);
    *out_len = float_at_most(ilen);
}

/* fw and fh are input frame extents, already checked to be at least 1. On
 * return left, top, width and height are integers with left + width <= fw and
 * top + height <= fh exactly, so the sampler reads only frame pixels. A
 * zero-area (or NaN) box is the whole frame. */
static void clamp_roi(NvDsPreprocessRoi *r, int fw, int fh)
{
    double left = r->left, top = r->top, width = r->width, height = r->height;
    if (!(width > 0.0) || !(height > 0.0)) {
        left = 0.0;
        top = 0.0;
        width = (double)fw;
        height = (double)fh;
    }
    /* The sampler uses integer pixels. Publish that same rectangle so tensor
     * scale/pad metadata describes the pixels actually read. */
    clamp_span(left, width, fw, &r->left, &r->width);
    clamp_span(top, height, fh, &r->top, &r->height);
}

struct SelectedRoi {
    NvDsPreprocessRoi bounds;
    NvDsFrameMeta *frame = nullptr;
    NvDsObjectMeta *object = nullptr;
    guint batch_id = 0;
};

struct FrameViews {
    NvBufSurface *surface = nullptr;
    std::vector<GstVideoFrame> frames;
    std::vector<bool> on_device;
    std::vector<int> mapped;

    ~FrameViews()
    {
        for (int i : mapped)
            (void)NvBufSurfaceUnMap(surface, i, -1);
    }

    bool init(GstBuffer *buf, GstVideoFrame *fallback)
    {
        surface = (NvBufSurface *)gst_mini_object_get_qdata(
            GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"));
        if (!surface)
            surface = gst_nv_mux_surface_meta_peek(buf);
        if (!surface || !surface->surfaceList || surface->numFilled == 0) {
            surface = nullptr;
            if (!fallback)
                return false;
            frames.push_back(*fallback);
            on_device.push_back(false);
            return true;
        }
        for (guint i = 0; i < surface->numFilled; i++) {
            NvBufSurfaceParams *sp = &surface->surfaceList[i];
            GstVideoFormat fmt;
            if (sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA)
                fmt = GST_VIDEO_FORMAT_RGBA;
            else if (sp->colorFormat == NVBUF_COLOR_FORMAT_NV12)
                fmt = GST_VIDEO_FORMAT_NV12;
            else
                return false;
            GstVideoFrame view = {};
            gst_video_info_set_format(&view.info, fmt, sp->width, sp->height);
            bool device = NvBufSurfaceMap(surface, (int)i, -1, NVBUF_MAP_READ) != 0;
            if (device && (surface->memType != NVBUF_MEM_CUDA_DEVICE || !sp->dataPtr))
                return false;
            if (!device)
                mapped.push_back((int)i);
            for (guint p = 0; p < sp->planeParams.num_planes; p++) {
                if (sp->planeParams.pitch[p] > INT_MAX)
                    return false;
                view.data[p] = device ? (guint8 *)sp->dataPtr + sp->planeParams.offset[p]
                                      : sp->mappedAddr.addr[p];
                view.info.stride[p] = (gint)sp->planeParams.pitch[p];
            }
            frames.push_back(view);
            on_device.push_back(device);
        }
        return true;
    }
};

static bool group_matches(const NvDsPreprocessGroup &g, int src_id)
{
    if (g.src_ids.empty())
        return true;
    for (int id : g.src_ids) {
        if (id == src_id || id == -1)
            return true;
    }
    return false;
}

static void group_rois(const NvDsPreprocessGroup &g, int src_id, int fw, int fh, bool roi_mode,
                       std::vector<NvDsPreprocessRoi> &rois)
{
    if (roi_mode) {
        bool exact = false;
        for (const auto &pair : g.rois) {
            if (pair.first == src_id || pair.first == -1) {
                exact = true;
                for (auto r : pair.second) {
                    clamp_roi(&r, fw, fh);
                    rois.push_back(r);
                }
            }
        }
        if (!exact) {
            bool wildcard = false;
            for (int id : g.src_ids)
                wildcard |= id == -1;
            if (wildcard) {
                for (const auto &pair : g.rois) {
                    if (pair.first == 0) {
                        for (auto r : pair.second) {
                            clamp_roi(&r, fw, fh);
                            rois.push_back(r);
                        }
                    }
                }
            }
        }
    }
    else {
        NvDsPreprocessRoi full;
        full.left = 0.f;
        full.top = 0.f;
        full.width = (float)fw;
        full.height = (float)fh;
        clamp_roi(&full, fw, fh);
        rois.push_back(full);
    }
}

static std::vector<SelectedRoi> collect_rois(const NvDsPreprocessCfg *cfg, NvDsFrameMeta *frame,
                                             int fw, int fh, guint batch_id)
{
    std::vector<SelectedRoi> out;
    const int src_id = frame ? (int)frame->source_id : 0;
    std::vector<NvDsPreprocessGroup> defaults;
    if (cfg->groups.empty())
        defaults.emplace_back();
    const auto &groups = cfg->groups.empty() ? defaults : cfg->groups;
    for (const auto &g : groups) {
        if (!group_matches(g, src_id))
            continue;
        std::vector<NvDsPreprocessRoi> rois;
        group_rois(g, src_id, fw, fh,
                   cfg->process_on_frame ? g.process_on_roi : !g.process_on_all_objects, rois);
        if (cfg->process_on_frame) {
            for (const auto &r : rois)
                out.push_back({r, frame, nullptr, batch_id});
            continue;
        }
        if (!frame)
            continue;
        for (GList *l = frame->obj_meta_list; l; l = l->next) {
            auto *obj = (NvDsObjectMeta *)l->data;
            if (!obj ||
                (cfg->operate_on_gie_id >= 0 && obj->unique_component_id != cfg->operate_on_gie_id))
                continue;
            if (!g.operate_on_class_ids.empty()) {
                bool class_match = false;
                for (int id : g.operate_on_class_ids)
                    class_match |= id == obj->class_id;
                if (!class_match)
                    continue;
            }
            const auto &rect = obj->rect_params;
            if (rect.width <= 0 || rect.height <= 0 || rect.width < g.input_object_min_width ||
                rect.height < g.input_object_min_height ||
                (g.input_object_max_width > 0 && rect.width > g.input_object_max_width) ||
                (g.input_object_max_height > 0 && rect.height > g.input_object_max_height))
                continue;
            if (!g.process_on_all_objects) {
                bool within = false;
                for (const auto &r : rois)
                    within |= std::max(rect.left, r.left) <
                                  std::min(rect.left + rect.width, r.left + r.width) &&
                              std::max(rect.top, r.top) <
                                  std::min(rect.top + rect.height, r.top + r.height);
                if (!within)
                    continue;
            }
            NvDsPreprocessRoi r = {rect.left, rect.top, rect.width, rect.height};
            clamp_roi(&r, fw, fh);
            out.push_back({r, frame, obj, batch_id});
        }
    }
    return out;
}

/* n_units is at least 1 and every configured dimension is positive
 * (nvdspreprocess_attach_tensor checks both), so each result is positive. */
static void shape_from_cfg(const NvDsPreprocessCfg *cfg, int n_units, int *N, int *C, int *H,
                           int *W)
{
    int nchw = cfg->network_input_order != 1;
    *C = cfg->network_color_format == 2 ? 1 : 3;
    *H = cfg->processing_height > 0 ? cfg->processing_height : 640;
    *W = cfg->processing_width > 0 ? cfg->processing_width : 640;
    *N = n_units > 0 ? n_units : 1;
    if (cfg->network_input_shape.size() >= 4) {
        if (nchw) {
            *N = cfg->network_input_shape[0];
            *C = cfg->network_input_shape[1];
            *H = cfg->network_input_shape[2];
            *W = cfg->network_input_shape[3];
        }
        else {
            *N = cfg->network_input_shape[0];
            *H = cfg->network_input_shape[1];
            *W = cfg->network_input_shape[2];
            *C = cfg->network_input_shape[3];
        }
    }
    else if (cfg->network_input_shape.size() == 3) {
        if (nchw) {
            *C = cfg->network_input_shape[0];
            *H = cfg->network_input_shape[1];
            *W = cfg->network_input_shape[2];
        }
        else {
            *H = cfg->network_input_shape[0];
            *W = cfg->network_input_shape[1];
            *C = cfg->network_input_shape[2];
        }
    }
    if (n_units > 0 && n_units < *N)
        *N = n_units;
}

static uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

static void host_sample_nv12(const uint8_t *ypl, const uint8_t *uvpl, int ypitch, int uvpitch,
                             int sx, int sy, uint8_t *r, uint8_t *g, uint8_t *b)
{
    int Y = ypl[(size_t)sy * (size_t)ypitch + (size_t)sx];
    int uvx = sx & ~1;
    int U = uvpl[(size_t)(sy / 2) * (size_t)uvpitch + (size_t)uvx];
    int V = uvpl[(size_t)(sy / 2) * (size_t)uvpitch + (size_t)uvx + 1];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

/* roi is clamp_roi()'d to vf: integer bounds with roi_x + roi_w <= width and
 * roi_y + roi_h <= height, each exact as a float. Every sample lies inside
 * roi, so no per-pixel clamp is needed:
 * - stretch: sx = roi_x + x * roi_w / W with 0 <= x < W, integer division,
 *   so sx <= roi_x + roi_w - 1.
 * - letterbox: a sample is taken only for 0 <= fx < (float)roi_w, and
 *   (float)roi_w == roi_w, so (int)fx <= roi_w - 1. Same for y. */
static void host_fill_roi(const GstVideoFrame *vf, const NvDsPreprocessRoi *roi, float *dst, int C,
                          int H, int W, int nchw, int bgr, int gray, int maintain, int symmetric,
                          float scale, const float *off)
{
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(vf);
    const uint8_t *p0 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(vf, 0);
    int pitch0 = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 0);
    const uint8_t *p1 = NULL;
    int pitch1 = 0;
    int is_nv12 = fmt == GST_VIDEO_FORMAT_NV12;
    if (is_nv12) {
        p1 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(vf, 1);
        pitch1 = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 1);
    }
    int roi_x = (int)roi->left, roi_y = (int)roi->top;
    int roi_w = (int)roi->width, roi_h = (int)roi->height;
    float letter = 0.f, pad_x = 0.f, pad_y = 0.f;
    if (maintain && roi_w > 0 && roi_h > 0) {
        float sx = (float)W / (float)roi_w;
        float sy = (float)H / (float)roi_h;
        letter = sx < sy ? sx : sy;
        float used_w = letter * (float)roi_w;
        float used_h = letter * (float)roi_h;
        pad_x = (float)W - used_w;
        pad_y = (float)H - used_h;
        if (symmetric) {
            pad_x *= 0.5f;
            pad_y *= 0.5f;
        }
        else {
            pad_x = 0.f;
            pad_y = 0.f;
        }
    }
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int sx, sy;
            int pad = 0;
            if (maintain && letter > 0.f) {
                float fx = ((float)x - pad_x) / letter;
                float fy = ((float)y - pad_y) / letter;
                if (fx < 0.f || fy < 0.f || fx >= (float)roi_w || fy >= (float)roi_h)
                    pad = 1;
                sx = roi_x + (int)fx;
                sy = roi_y + (int)fy;
            }
            else {
                sx = roi_x + (W > 0 ? (int)((int64_t)x * roi_w / W) : 0);
                sy = roi_y + (H > 0 ? (int)((int64_t)y * roi_h / H) : 0);
            }
            uint8_t r = 0, g = 0, b = 0;
            if (!pad) {
                if (is_nv12 && p0 && p1)
                    host_sample_nv12(p0, p1, pitch0, pitch1, sx, sy, &r, &g, &b);
                else if (p0) {
                    const uint8_t *px = p0 + (size_t)sy * pitch0 + (size_t)sx * 4;
                    r = px[0];
                    g = px[1];
                    b = px[2];
                }
            }
            float v0 = 0, v1 = 0, v2 = 0;
            if (!pad) {
                if (gray)
                    v0 = (0.299f * r + 0.587f * g + 0.114f * b - off[0]) * scale;
                else if (bgr) {
                    v0 = ((float)b - off[0]) * scale;
                    v1 = ((float)g - off[1]) * scale;
                    v2 = ((float)r - off[2]) * scale;
                }
                else {
                    v0 = ((float)r - off[0]) * scale;
                    v1 = ((float)g - off[1]) * scale;
                    v2 = ((float)b - off[2]) * scale;
                }
            }
            if (gray) {
                dst[y * W + x] = v0;
            }
            else if (!nchw) {
                int base = (y * W + x) * C;
                if (C > 0)
                    dst[base + 0] = v0;
                if (C > 1)
                    dst[base + 1] = v1;
                if (C > 2)
                    dst[base + 2] = v2;
            }
            else {
                if (C > 0)
                    dst[(0 * H + y) * W + x] = v0;
                if (C > 1)
                    dst[(1 * H + y) * W + x] = v1;
                if (C > 2)
                    dst[(2 * H + y) * W + x] = v2;
            }
        }
    }
}

static bool aligned_rgba_extent_fits(guint width, guint height)
{
    if (!width || !height)
        return false;
    uint64_t row = (uint64_t)width * 4;
    if (row > UINT32_MAX - 63)
        return false;
    uint64_t pitch = (row + 63) & ~UINT64_C(63);
    return pitch <= INT_MAX && pitch * height <= INT_MAX;
}

extern "C" gboolean nvdspreprocess_roi_gather_safe_extents(guint src_w, guint src_h, guint dst_w,
                                                           guint dst_h)
{
    return aligned_rgba_extent_fits(src_w, src_h) && aligned_rgba_extent_fits(dst_w, dst_h);
}

static int try_roi_gather_rgba(const GstVideoFrame *vf, const std::vector<NvDsPreprocessRoi> &rois,
                               int H, int W, float *host, int C, int nchw, int bgr, int gray,
                               float scale, const float *off)
{
    if (GST_VIDEO_FRAME_FORMAT(vf) != GST_VIDEO_FORMAT_RGBA)
        return -1;
    if (!nvdspreprocess_roi_gather_safe_extents((guint)GST_VIDEO_FRAME_WIDTH(vf),
                                                (guint)GST_VIDEO_FRAME_HEIGHT(vf), (guint)W,
                                                (guint)H))
        return -1;
    /* roi_gather uses signed-int products for its grid and pitch indices.
     * Keep that optional fast path within its indexing range. The destination
     * extent check above already bounds W * H * 4. */
    for (const auto &roi : rois) {
        if ((uint64_t)W * (uint64_t)roi.width > INT_MAX ||
            (uint64_t)H * (uint64_t)roi.height > INT_MAX)
            return -1;
    }
    NvBufSurfaceCreateParams sp;
    memset(&sp, 0, sizeof sp);
    sp.width = (uint32_t)GST_VIDEO_FRAME_WIDTH(vf);
    sp.height = (uint32_t)GST_VIDEO_FRAME_HEIGHT(vf);
    sp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    sp.layout = NVBUF_LAYOUT_PITCH;
    sp.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *src = NULL, *dst = NULL;
    if (NvBufSurfaceCreate(&src, 1, &sp) != 0)
        return -1;
    NvBufSurfaceCreateParams dp;
    memset(&dp, 0, sizeof dp);
    dp.width = (uint32_t)W;
    dp.height = (uint32_t)H;
    dp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    dp.layout = NVBUF_LAYOUT_PITCH;
    dp.memType = NVBUF_MEM_SYSTEM;
    uint32_t n = (uint32_t)rois.size();
    if (NvBufSurfaceCreate(&dst, n, &dp) != 0) {
        NvBufSurfaceDestroy(src);
        return -1;
    }
    src->numFilled = 1;
    dst->numFilled = n;
    if (NvBufSurfaceMap(src, 0, 0, NVBUF_MAP_WRITE) != 0) {
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
        return -1;
    }
    uint8_t *d0 = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
    size_t dpitch = src->surfaceList[0].planeParams.pitch[0];
    const uint8_t *s0 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(vf, 0);
    size_t spitch = (size_t)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 0);
    int fh = (int)GST_VIDEO_FRAME_HEIGHT(vf);
    int fw = (int)GST_VIDEO_FRAME_WIDTH(vf);
    for (int y = 0; y < fh; y++)
        memcpy(d0 + (size_t)y * dpitch, s0 + (size_t)y * spitch, (size_t)fw * 4);
    NvBufSurfaceUnMap(src, 0, 0);
    std::vector<NvDsRoiBox> boxes(n);
    for (uint32_t i = 0; i < n; i++) {
        boxes[i].left = (uint32_t)rois[i].left;
        boxes[i].top = (uint32_t)rois[i].top;
        boxes[i].width = (uint32_t)rois[i].width;
        boxes[i].height = (uint32_t)rois[i].height;
    }
    int rc = nvds_roi_gather(src, 0, boxes.data(), n, dst, 1);
    if (rc != 0) {
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
        return -1;
    }
    if (NvBufSurfaceMap(dst, -1, 0, NVBUF_MAP_READ) != 0) {
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
        return -1;
    }
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, W, H);
    for (uint32_t i = 0; i < n; i++) {
        GstVideoFrame slice;
        memset(&slice, 0, sizeof slice);
        slice.info = info;
        slice.data[0] = dst->surfaceList[i].mappedAddr.addr[0];
        slice.info.stride[0] = (gint)dst->surfaceList[i].planeParams.pitch[0];
        NvDsPreprocessRoi full;
        full.left = 0;
        full.top = 0;
        full.width = (float)W;
        full.height = (float)H;
        host_fill_roi(&slice, &full, host + (size_t)i * (size_t)C * (size_t)H * (size_t)W, C, H, W,
                      nchw, bgr, gray, 0, 0, scale, off);
    }
    NvBufSurfaceUnMap(dst, -1, 0);
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
    return 0;
}

static gpointer copy_preprocess_um(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *src = (NvDsUserMeta *)data;
    auto *in = (GstNvDsPreProcessBatchMeta *)src->user_meta_data;
    if (!in)
        return NULL;
    auto *out = new GstNvDsPreProcessBatchMeta(*in);
    out->private_data = NULL;
    if (in->tensor_meta) {
        out->tensor_meta = new NvDsPreProcessTensorMeta(*in->tensor_meta);
        out->tensor_meta->private_data = NULL;
        auto *priv = (TensorPriv *)in->tensor_meta->private_data;
        if (priv && priv->ptr && in->tensor_meta->buffer_size) {
            auto *np = new TensorPriv();
            np->on_device = priv->on_device;
            const uint64_t bytes = in->tensor_meta->buffer_size;
            if (priv->on_device) {
                if (nvdspreprocess_hip_select_device(in->tensor_meta->gpu_id) != 0 ||
                    nvdspreprocess_hip_alloc(&np->ptr, bytes) != 0 ||
                    nvdspreprocess_hip_copy_device(np->ptr, priv->ptr, bytes) != 0) {
                    nvdspreprocess_hip_free(np->ptr);
                    delete np;
                    delete out->tensor_meta;
                    delete out;
                    return NULL;
                }
            }
            else {
                np->ptr = malloc((size_t)bytes);
                if (!np->ptr) {
                    delete np;
                    delete out->tensor_meta;
                    delete out;
                    return NULL;
                }
                memcpy(np->ptr, priv->ptr, (size_t)bytes);
            }
            out->tensor_meta->private_data = np;
            out->tensor_meta->raw_tensor_buffer = np->ptr;
        }
    }
    auto *snapshots = new CopiedRoiPriv();
    std::unordered_map<NvDsFrameMeta *, NvDsFrameMeta *> frames;
    std::unordered_map<NvDsObjectMeta *, NvDsObjectMeta *> objects;
    for (auto &roi : out->roi_vector) {
        if (roi.frame_meta) {
            NvDsFrameMeta *source = roi.frame_meta;
            auto found = frames.find(source);
            if (found == frames.end()) {
                auto clone = std::make_unique<NvDsFrameMeta>();
                clone->source_id = source->source_id;
                clone->batch_id = source->batch_id;
                clone->pad_index = source->pad_index;
                clone->frame_num = source->frame_num;
                clone->buf_pts = source->buf_pts;
                clone->ntp_timestamp = source->ntp_timestamp;
                clone->source_frame_width = source->source_frame_width;
                clone->source_frame_height = source->source_frame_height;
                clone->pipeline_width = source->pipeline_width;
                clone->pipeline_height = source->pipeline_height;
                roi.frame_meta = clone.get();
                frames.emplace(source, clone.get());
                snapshots->frames.push_back(std::move(clone));
            }
            else {
                roi.frame_meta = found->second;
            }
        }
        if (roi.object_meta) {
            NvDsObjectMeta *source = roi.object_meta;
            auto found = objects.find(source);
            if (found == objects.end()) {
                auto clone = std::make_unique<NvDsObjectMeta>();
                clone->unique_component_id = source->unique_component_id;
                clone->class_id = source->class_id;
                clone->object_id = source->object_id;
                clone->detector_bbox_info = source->detector_bbox_info;
                clone->tracker_bbox_info = source->tracker_bbox_info;
                clone->rect_params = source->rect_params;
                clone->confidence = source->confidence;
                clone->tracker_confidence = source->tracker_confidence;
                roi.object_meta = clone.get();
                objects.emplace(source, clone.get());
                snapshots->objects.push_back(std::move(clone));
            }
            else {
                roi.object_meta = found->second;
            }
        }
        roi.converted_buffer = NULL;
        roi.classifier_meta_list = NULL;
        roi.roi_user_meta_list = NULL;
    }
    out->private_data = snapshots;
    return out;
}

static void release_preprocess_payload(GstNvDsPreProcessBatchMeta *bm)
{
    if (!bm)
        return;
    if (bm->tensor_meta) {
        auto *priv = (TensorPriv *)bm->tensor_meta->private_data;
        if (priv) {
            if (priv->ptr) {
                if (priv->on_device) {
                    (void)nvdspreprocess_hip_select_device(bm->tensor_meta->gpu_id);
                    nvdspreprocess_hip_free(priv->ptr);
                }
                else
                    free(priv->ptr);
            }
            delete priv;
        }
        delete bm->tensor_meta;
    }
    delete (CopiedRoiPriv *)bm->private_data;
    delete bm;
}

static void release_preprocess_um(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    release_preprocess_payload((GstNvDsPreProcessBatchMeta *)um->user_meta_data);
    um->user_meta_data = NULL;
}

struct PendingBatchMeta {
    std::vector<GstNvDsPreProcessBatchMeta *> payloads;
    ~PendingBatchMeta()
    {
        for (auto *payload : payloads)
            release_preprocess_payload(payload);
    }
};

gboolean nvdspreprocess_attach_tensor(GstBuffer *buf, NvDsBatchMeta *batch, GstVideoFrame *vf,
                                      const NvDsPreprocessCfg *cfg, guint gpu_id, guint *meta_id)
{
    if (!buf || !batch || !cfg)
        return FALSE;
    if (cfg->unsupported_custom_callback || cfg->network_input_order < 0 ||
        cfg->network_input_order > 1 || cfg->network_color_format < 0 ||
        cfg->network_color_format > 2 ||
        !(cfg->network_input_shape.empty() || cfg->network_input_shape.size() == 3 ||
          cfg->network_input_shape.size() == 4) ||
        std::any_of(cfg->network_input_shape.begin(), cfg->network_input_shape.end(),
                    [](int d) { return d <= 0; }))
        return FALSE;
    if (nvdspreprocess_hip_available() && nvdspreprocess_hip_select_device(gpu_id) != 0)
        return FALSE;
    FrameViews views;
    if (!views.init(buf, vf))
        return FALSE;
    for (const auto &view : views.frames) {
        if (GST_VIDEO_FRAME_WIDTH(&view) < 1 || GST_VIDEO_FRAME_HEIGHT(&view) < 1 ||
            GST_VIDEO_FRAME_PLANE_STRIDE(&view, 0) <= 0 ||
            (GST_VIDEO_FRAME_FORMAT(&view) == GST_VIDEO_FORMAT_NV12 &&
             GST_VIDEO_FRAME_PLANE_STRIDE(&view, 1) <= 0))
            return FALSE;
        if ((size_t)GST_VIDEO_FRAME_PLANE_STRIDE(&view, 0) * (size_t)GST_VIDEO_FRAME_HEIGHT(&view) >
            (size_t)INT_MAX)
            return FALSE;
    }
    std::vector<SelectedRoi> all_rois;
    if (!batch->frame_meta_list) {
        all_rois = collect_rois(cfg, nullptr, GST_VIDEO_FRAME_WIDTH(&views.frames[0]),
                                GST_VIDEO_FRAME_HEIGHT(&views.frames[0]), 0);
    }
    else {
        for (GList *l = batch->frame_meta_list; l; l = l->next) {
            auto *frame = (NvDsFrameMeta *)l->data;
            if (!frame || frame->batch_id >= views.frames.size())
                return FALSE;
            GstVideoFrame *input = &views.frames[frame->batch_id];
            auto selected = collect_rois(cfg, frame, GST_VIDEO_FRAME_WIDTH(input),
                                         GST_VIDEO_FRAME_HEIGHT(input), frame->batch_id);
            all_rois.insert(all_rois.end(), selected.begin(), selected.end());
        }
    }
    if (all_rois.empty())
        return TRUE;
    size_t capacity = all_rois.size();
    if (cfg->network_input_shape.size() >= 4 && cfg->network_input_shape[0] > 0)
        capacity = (size_t)cfg->network_input_shape[0];
    PendingBatchMeta pending;
    guint next_meta_id = meta_id ? *meta_id : 0;
    for (size_t start = 0; start < all_rois.size(); start += capacity) {
        if (cfg->test_fail_after_chunks >= 0 &&
            pending.payloads.size() == (size_t)cfg->test_fail_after_chunks)
            return FALSE;
        const size_t count = std::min(capacity, all_rois.size() - start);
        std::vector<SelectedRoi> rois(all_rois.begin() + start, all_rois.begin() + start + count);
        int N = 0, C = 0, H = 0, W = 0;
        const int live = (int)rois.size();
        shape_from_cfg(cfg, live, &N, &C, &H, &W);
        /* network-input-shape's batch is the tensor the sample config names.
         * A short mux batch clamps N to the ROIs in hand (the unit-test
         * contract). The open custom-lib path still publishes that configured
         * batch: unused slots repeat the first real ROI so N stays equal to
         * the ROI meta count the infer bridge requires, and a repeated crop
         * stays inside that ROI. */
        if (!cfg->custom_lib_path.empty() && cfg->network_input_shape.size() >= 4 &&
            cfg->network_input_shape[0] > N)
            N = cfg->network_input_shape[0];
        int nchw = cfg->network_input_order != 1;
        int bgr = cfg->network_color_format == 1;
        int gray = cfg->network_color_format == 2;
        float scale = cfg->custom_lib_path.empty() ? cfg->pixel_norm : 1.f;
        size_t element_size = data_type_size(cfg->tensor_data_type);
        if (N <= 0 || C <= 0 || H <= 0 || W <= 0 || !element_size || C != (gray ? 1 : 3))
            return FALSE;
        size_t elements = (size_t)N;
        for (int dim : {C, H, W}) {
            if (elements > SIZE_MAX / (size_t)dim)
                return FALSE;
            elements *= (size_t)dim;
        }
        if (elements > SIZE_MAX / sizeof(float) || elements > SIZE_MAX / element_size ||
            elements / (size_t)N > (size_t)INT_MAX - 32)
            return FALSE;
        size_t float_bytes = elements * sizeof(float);
        size_t bytes = elements * element_size;
        auto *priv = new TensorPriv();
        int hip_ok = 0;
        if (nvdspreprocess_hip_available()) {
            if (nvdspreprocess_hip_alloc(&priv->ptr, float_bytes) == 0) {
                priv->on_device = 1;
                hip_ok = 1;
                for (int i = 0; i < live; i++) {
                    GstVideoFrame *input = &views.frames[rois[i].batch_id];
                    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(input);
                    int hip_fmt = fmt == GST_VIDEO_FORMAT_RGBA ? NVDSPREPROCESS_FMT_RGBA
                                                               : NVDSPREPROCESS_FMT_NV12;
                    NvDsPreprocessHipJob job;
                    memset(&job, 0, sizeof job);
                    job.src0 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(input, 0);
                    job.pitch0 = (int)GST_VIDEO_FRAME_PLANE_STRIDE(input, 0);
                    if (hip_fmt == NVDSPREPROCESS_FMT_NV12) {
                        job.src1 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(input, 1);
                        job.pitch1 = (int)GST_VIDEO_FRAME_PLANE_STRIDE(input, 1);
                    }
                    job.src_w = GST_VIDEO_FRAME_WIDTH(input);
                    job.src_h = GST_VIDEO_FRAME_HEIGHT(input);
                    job.roi_x = (int)rois[i].bounds.left;
                    job.roi_y = (int)rois[i].bounds.top;
                    job.roi_w = (int)rois[i].bounds.width;
                    job.roi_h = (int)rois[i].bounds.height;
                    job.dst = (float *)priv->ptr + (size_t)i * (size_t)C * (size_t)H * (size_t)W;
                    job.C = C;
                    job.H = H;
                    job.W = W;
                    job.nchw = nchw;
                    job.bgr = bgr;
                    job.gray = gray;
                    job.maintain_aspect = cfg->maintain_aspect_ratio ? 1 : 0;
                    job.symmetric_padding = cfg->symmetric_padding ? 1 : 0;
                    job.scale = scale;
                    job.off[0] = cfg->offsets[0];
                    job.off[1] = cfg->offsets[1];
                    job.off[2] = cfg->offsets[2];
                    job.src_device = views.on_device[rois[i].batch_id] ? 1 : 0;
                    job.dst_device = 1;
                    job.fmt = hip_fmt;
                    if (nvdspreprocess_hip_roi_to_tensor(&job) != 0) {
                        hip_ok = 0;
                        break;
                    }
                }
                if (!hip_ok) {
                    nvdspreprocess_hip_free(priv->ptr);
                    priv->ptr = NULL;
                    priv->on_device = 0;
                }
            }
        }
        if (!hip_ok) {
            for (const auto &r : rois) {
                if (views.on_device[r.batch_id]) {
                    delete priv;
                    return FALSE;
                }
            }
            priv->ptr = malloc((size_t)float_bytes);
            if (!priv->ptr) {
                delete priv;
                return FALSE;
            }
            memset(priv->ptr, 0, (size_t)float_bytes);
            std::vector<NvDsPreprocessRoi> boxes;
            for (const auto &r : rois)
                boxes.push_back(r.bounds);
            bool same_frame = true;
            for (const auto &r : rois)
                same_frame &= r.batch_id == rois[0].batch_id;
            if (cfg->maintain_aspect_ratio || !same_frame ||
                try_roi_gather_rgba(&views.frames[rois[0].batch_id], boxes, H, W,
                                    (float *)priv->ptr, C, nchw, bgr, gray, scale,
                                    cfg->offsets) != 0) {
                for (int i = 0; i < live; i++) {
                    host_fill_roi(&views.frames[rois[i].batch_id], &rois[i].bounds,
                                  (float *)priv->ptr +
                                      (size_t)i * (size_t)C * (size_t)H * (size_t)W,
                                  C, H, W, nchw, bgr, gray, cfg->maintain_aspect_ratio ? 1 : 0,
                                  cfg->symmetric_padding ? 1 : 0, scale, cfg->offsets);
                }
            }
        }

        if (!cfg->custom_lib_path.empty()) {
            size_t nfloat = (size_t)N * (size_t)C * (size_t)H * (size_t)W;
            std::vector<float> host_tensor(nfloat);
            std::vector<CustomPrepRoi> croi(rois.size());
            if (priv->on_device) {
                if (nvdspreprocess_hip_copy_to_host(host_tensor.data(), priv->ptr,
                                                    nfloat * sizeof(float)) != 0) {
                    if (priv->on_device)
                        nvdspreprocess_hip_free(priv->ptr);
                    else
                        free(priv->ptr);
                    delete priv;
                    return FALSE;
                }
            }
            else
                memcpy(host_tensor.data(), priv->ptr, nfloat * sizeof(float));
            if (N > live) {
                const size_t stride = (size_t)C * (size_t)H * (size_t)W;
                for (int i = live; i < N; i++)
                    memcpy(host_tensor.data() + (size_t)i * stride, host_tensor.data(),
                           stride * sizeof(float));
            }
            for (size_t i = 0; i < rois.size(); i++) {
                croi[i].source_id = rois[i].frame ? (int)rois[i].frame->source_id : 0;
                croi[i].frame_num = rois[i].frame ? (int)rois[i].frame->frame_num : 0;
                croi[i].pts = rois[i].frame ? rois[i].frame->buf_pts : 0;
                croi[i].left = rois[i].bounds.left;
                croi[i].top = rois[i].bounds.top;
                croi[i].width = rois[i].bounds.width;
                croi[i].height = rois[i].bounds.height;
            }
            if (nvdspreprocess_custom_prepare(cfg->custom_lib_path.c_str(), cfg->config_path.c_str(),
                                              host_tensor.data(), N, C, H, W, croi.data(),
                                              (int)croi.size()) != 0) {
                if (priv->on_device)
                    nvdspreprocess_hip_free(priv->ptr);
                else
                    free(priv->ptr);
                delete priv;
                return FALSE;
            }
            if (priv->on_device) {
                if (nvdspreprocess_hip_copy_to_device(priv->ptr, host_tensor.data(),
                                                      nfloat * sizeof(float)) != 0) {
                    nvdspreprocess_hip_free(priv->ptr);
                    delete priv;
                    return FALSE;
                }
            }
            else
                memcpy(priv->ptr, host_tensor.data(), nfloat * sizeof(float));
            uint64_t batch_hash = nvdspreprocess_fnv64(host_tensor.data(), nfloat * sizeof(float));
            const size_t stride = (size_t)C * (size_t)H * (size_t)W;
            char shape[64];
            std::string targets;
            for (guint64 id : cfg->target_unique_ids) {
                if (!targets.empty())
                    targets += ";";
                targets += std::to_string(id);
            }
            snprintf(shape, sizeof shape, "%d;%d;%d;%d", N, C, H, W);
            for (size_t i = 0; i < rois.size() && i < croi.size(); i++) {
                uint64_t slice_hash = nvdspreprocess_fnv64(host_tensor.data() + i * stride,
                                                           stride * sizeof(float));
                nvdspreprocess_evidence_prepared((int)cfg->unique_id, targets.c_str(),
                                                 cfg->tensor_name.c_str(), shape, &croi[i],
                                                 slice_hash, batch_hash);
            }
        }

        if (cfg->tensor_data_type != NvDsDataType_FP32) {
            std::vector<float> staging((size_t)elements);
            if (priv->on_device) {
                if (nvdspreprocess_hip_copy_to_host(staging.data(), priv->ptr, float_bytes) != 0) {
                    nvdspreprocess_hip_free(priv->ptr);
                    delete priv;
                    return FALSE;
                }
            }
            else {
                memcpy(staging.data(), priv->ptr, (size_t)float_bytes);
            }
            std::vector<uint8_t> converted((size_t)bytes);
            convert_tensor(staging.data(), converted.data(), (size_t)elements,
                           cfg->tensor_data_type);
            if (priv->on_device) {
                void *typed = NULL;
                if (nvdspreprocess_hip_alloc(&typed, bytes) != 0 ||
                    nvdspreprocess_hip_copy_to_device(typed, converted.data(), bytes) != 0) {
                    nvdspreprocess_hip_free(typed);
                    nvdspreprocess_hip_free(priv->ptr);
                    delete priv;
                    return FALSE;
                }
                nvdspreprocess_hip_free(priv->ptr);
                priv->ptr = typed;
            }
            else {
                void *typed = malloc((size_t)bytes);
                if (!typed) {
                    free(priv->ptr);
                    delete priv;
                    return FALSE;
                }
                memcpy(typed, converted.data(), (size_t)bytes);
                free(priv->ptr);
                priv->ptr = typed;
            }
        }

        auto *tmeta = new NvDsPreProcessTensorMeta();
        tmeta->raw_tensor_buffer = priv->ptr;
        tmeta->buffer_size = bytes;
        tmeta->tensor_shape = {N, C, H, W};
        if (!nchw)
            tmeta->tensor_shape = {N, H, W, C};
        tmeta->data_type = (NvDsDataType)cfg->tensor_data_type;
        tmeta->tensor_name = cfg->tensor_name.empty() ? std::string("input") : cfg->tensor_name;
        tmeta->gpu_id = gpu_id;
        tmeta->private_data = priv;
        tmeta->meta_id = next_meta_id++;
        tmeta->maintain_aspect_ratio = cfg->maintain_aspect_ratio;

        auto *bmeta = new GstNvDsPreProcessBatchMeta();
        bmeta->target_unique_ids = cfg->target_unique_ids;
        bmeta->tensor_meta = tmeta;
        bmeta->private_data = NULL;
        for (const auto &r : rois) {
            NvDsRoiMeta rm;
            memset(&rm, 0, sizeof rm);
            rm.roi.left = r.bounds.left;
            rm.roi.top = r.bounds.top;
            rm.roi.width = r.bounds.width;
            rm.roi.height = r.bounds.height;
            rm.frame_meta = r.frame;
            rm.object_meta = r.object;
            if (cfg->maintain_aspect_ratio) {
                const double sx = (double)W / (double)r.bounds.width;
                const double sy = (double)H / (double)r.bounds.height;
                const double uniform = std::min(sx, sy);
                rm.scale_ratio_x = uniform;
                rm.scale_ratio_y = uniform;
                if (cfg->symmetric_padding) {
                    rm.offset_left = ((double)W - uniform * r.bounds.width) * 0.5;
                    rm.offset_top = ((double)H - uniform * r.bounds.height) * 0.5;
                }
            }
            else {
                rm.scale_ratio_x = (double)W / (double)r.bounds.width;
                rm.scale_ratio_y = (double)H / (double)r.bounds.height;
            }
            bmeta->roi_vector.push_back(rm);
        }
        while ((int)bmeta->roi_vector.size() < N && !bmeta->roi_vector.empty())
            bmeta->roi_vector.push_back(bmeta->roi_vector[0]);

        pending.payloads.push_back(bmeta);
    }
    for (auto *bmeta : pending.payloads) {
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
        um->user_meta_data = bmeta;
        um->base_meta.meta_type = (NvDsMetaType)NVDS_PREPROCESS_BATCH_META;
        um->base_meta.copy_func = copy_preprocess_um;
        um->base_meta.release_func = release_preprocess_um;
        um->base_meta.batch_meta = batch;
        nvds_add_user_meta_to_batch(batch, um);
    }
    pending.payloads.clear();
    if (meta_id)
        *meta_id = next_meta_id;
    return TRUE;
}

gboolean nvdspreprocess_publish_device_tensor(NvDsBatchMeta *batch, void *device_ptr,
                                              uint64_t bytes, const int *shape, int rank,
                                              const NvDsPreprocessCfg *cfg, guint gpu_id,
                                              const NvDsRoiMeta *rois, int n_rois, guint *meta_id)
{
    if (!batch || !device_ptr || !shape || !cfg || rank <= 0 || bytes == 0 || n_rois <= 0)
        return FALSE;
    auto *priv = new TensorPriv();
    priv->ptr = device_ptr;
    priv->on_device = 1;
    auto *tmeta = new NvDsPreProcessTensorMeta();
    tmeta->raw_tensor_buffer = device_ptr;
    tmeta->buffer_size = bytes;
    tmeta->tensor_shape.assign(shape, shape + rank);
    tmeta->data_type = NvDsDataType_FP32;
    tmeta->tensor_name = cfg->tensor_name.empty() ? std::string("input_rgb") : cfg->tensor_name;
    tmeta->gpu_id = gpu_id;
    tmeta->private_data = priv;
    tmeta->meta_id = meta_id ? *meta_id : 0;
    if (meta_id)
        *meta_id = tmeta->meta_id + 1;
    auto *bmeta = new GstNvDsPreProcessBatchMeta();
    bmeta->target_unique_ids = cfg->target_unique_ids;
    bmeta->tensor_meta = tmeta;
    bmeta->private_data = NULL;
    for (int i = 0; i < n_rois; i++) {
        NvDsRoiMeta rm = rois[i];
        rm.converted_buffer = NULL;
        rm.roi_user_meta_list = NULL;
        bmeta->roi_vector.push_back(rm);
    }
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
    if (!um) {
        release_preprocess_payload(bmeta);
        return FALSE;
    }
    um->user_meta_data = bmeta;
    um->base_meta.meta_type = (NvDsMetaType)NVDS_PREPROCESS_BATCH_META;
    um->base_meta.copy_func = copy_preprocess_um;
    um->base_meta.release_func = release_preprocess_um;
    um->base_meta.batch_meta = batch;
    nvds_add_user_meta_to_batch(batch, um);
    return TRUE;
}
