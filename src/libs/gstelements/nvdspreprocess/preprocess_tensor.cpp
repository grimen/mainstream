/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "preprocess_tensor.h"

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_roi_gather.h"
#include "nvdspreprocess_meta.h"
#include "preprocess_hip.h"

#include <string.h>

#include <vector>

#ifndef MAINSTREAM_HAVE_HIP
extern "C" {
int nvdspreprocess_hip_available(void)
{
    return 0;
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

static void clamp_roi(NvDsPreprocessRoi *r, int fw, int fh)
{
    if (fw < 1)
        fw = 1;
    if (fh < 1)
        fh = 1;
    if (r->width <= 0.f || r->height <= 0.f) {
        r->left = 0;
        r->top = 0;
        r->width = (float)fw;
        r->height = (float)fh;
    }
    if (r->left < 0)
        r->left = 0;
    if (r->top < 0)
        r->top = 0;
    if (r->left >= (float)fw)
        r->left = (float)(fw - 1);
    if (r->top >= (float)fh)
        r->top = (float)(fh - 1);
    if (r->left + r->width > (float)fw)
        r->width = (float)fw - r->left;
    if (r->top + r->height > (float)fh)
        r->height = (float)fh - r->top;
    if (r->width < 1.f)
        r->width = 1.f;
    if (r->height < 1.f)
        r->height = 1.f;
}

static std::vector<NvDsPreprocessRoi> collect_rois(const NvDsPreprocessCfg *cfg, int src_id, int fw,
                                                   int fh)
{
    std::vector<NvDsPreprocessRoi> out;
    for (const auto &g : cfg->groups) {
        bool match = g.src_ids.empty();
        for (int id : g.src_ids) {
            if (id == src_id || id == -1)
                match = true;
        }
        if (!match)
            continue;
        if (g.process_on_roi) {
            for (const auto &pair : g.rois) {
                if (pair.first == src_id || pair.first == -1 || g.src_ids.size() == 1) {
                    for (auto r : pair.second) {
                        clamp_roi(&r, fw, fh);
                        out.push_back(r);
                    }
                }
            }
        }
        if (out.empty()) {
            NvDsPreprocessRoi r;
            clamp_roi(&r, fw, fh);
            out.push_back(r);
        }
        return out;
    }
    NvDsPreprocessRoi r;
    clamp_roi(&r, fw, fh);
    out.push_back(r);
    return out;
}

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
        *C = cfg->network_input_shape[0];
        *H = cfg->network_input_shape[1];
        *W = cfg->network_input_shape[2];
    }
    if (*N < 1)
        *N = 1;
    if (*C < 1)
        *C = 3;
    if (*H < 1)
        *H = 1;
    if (*W < 1)
        *W = 1;
    if (n_units > 0 && n_units < *N)
        *N = n_units;
}

static int clampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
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
                             int src_w, int src_h, int sx, int sy, uint8_t *r, uint8_t *g,
                             uint8_t *b)
{
    sx = clampi(sx, 0, src_w > 0 ? src_w - 1 : 0);
    sy = clampi(sy, 0, src_h > 0 ? src_h - 1 : 0);
    int Y = ypl[sy * ypitch + sx];
    int uvx = sx & ~1;
    int U = uvpl[(sy / 2) * uvpitch + uvx];
    int V = uvpl[(sy / 2) * uvpitch + uvx + 1];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

static void host_fill_roi(const GstVideoFrame *vf, const NvDsPreprocessRoi *roi, float *dst, int C,
                          int H, int W, int nchw, int bgr, int gray, int maintain, int symmetric,
                          float scale, const float *off)
{
    int src_w = (int)GST_VIDEO_FRAME_WIDTH(vf);
    int src_h = (int)GST_VIDEO_FRAME_HEIGHT(vf);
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
                sx = roi_x + (W > 0 ? x * roi_w / W : 0);
                sy = roi_y + (H > 0 ? y * roi_h / H : 0);
            }
            uint8_t r = 0, g = 0, b = 0;
            if (!pad) {
                if (is_nv12 && p0 && p1)
                    host_sample_nv12(p0, p1, pitch0, pitch1, src_w, src_h, sx, sy, &r, &g, &b);
                else if (p0) {
                    sx = clampi(sx, 0, src_w > 0 ? src_w - 1 : 0);
                    sy = clampi(sy, 0, src_h > 0 ? src_h - 1 : 0);
                    const uint8_t *px = p0 + sy * pitch0 + sx * 4;
                    r = px[0];
                    g = px[1];
                    b = px[2];
                }
            }
            float v0 = 0, v1 = 0, v2 = 0;
            if (!pad) {
                if (gray)
                    v0 = (0.299f * r + 0.587f * g + 0.114f * b) * scale - off[0];
                else if (bgr) {
                    v0 = (float)b * scale - off[0];
                    v1 = (float)g * scale - off[1];
                    v2 = (float)r * scale - off[2];
                }
                else {
                    v0 = (float)r * scale - off[0];
                    v1 = (float)g * scale - off[1];
                    v2 = (float)b * scale - off[2];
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

static int try_roi_gather_rgba(const GstVideoFrame *vf, const std::vector<NvDsPreprocessRoi> &rois,
                               int H, int W, float *host, int C, int nchw, int bgr, int gray,
                               float scale, const float *off)
{
    if (GST_VIDEO_FRAME_FORMAT(vf) != GST_VIDEO_FORMAT_RGBA)
        return -1;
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
    int dpitch = (int)src->surfaceList[0].planeParams.pitch[0];
    const uint8_t *s0 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(vf, 0);
    int spitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 0);
    int fh = (int)GST_VIDEO_FRAME_HEIGHT(vf);
    int fw = (int)GST_VIDEO_FRAME_WIDTH(vf);
    for (int y = 0; y < fh; y++)
        memcpy(d0 + y * dpitch, s0 + y * spitch, (size_t)fw * 4);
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
            np->on_device = 0;
            np->ptr = malloc((size_t)in->tensor_meta->buffer_size);
            if (np->ptr) {
                if (priv->on_device)
                    memset(np->ptr, 0, (size_t)in->tensor_meta->buffer_size);
                else
                    memcpy(np->ptr, priv->ptr, (size_t)in->tensor_meta->buffer_size);
            }
            out->tensor_meta->private_data = np;
            out->tensor_meta->raw_tensor_buffer = np->ptr;
        }
    }
    return out;
}

static void release_preprocess_um(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    auto *bm = (GstNvDsPreProcessBatchMeta *)um->user_meta_data;
    if (!bm) {
        um->user_meta_data = NULL;
        return;
    }
    if (bm->tensor_meta) {
        auto *priv = (TensorPriv *)bm->tensor_meta->private_data;
        if (priv) {
            if (priv->ptr) {
                if (priv->on_device)
                    nvdspreprocess_hip_free(priv->ptr);
                else
                    free(priv->ptr);
            }
            delete priv;
        }
        delete bm->tensor_meta;
    }
    delete bm;
    um->user_meta_data = NULL;
}

gboolean nvdspreprocess_attach_tensor(GstBuffer *buf, NvDsBatchMeta *batch, GstVideoFrame *vf,
                                      const NvDsPreprocessCfg *cfg, guint gpu_id, guint *meta_id)
{
    (void)buf;
    if (!batch || !vf || !cfg)
        return FALSE;
    int fw = (int)GST_VIDEO_FRAME_WIDTH(vf);
    int fh = (int)GST_VIDEO_FRAME_HEIGHT(vf);
    int src_id = 0;
    if (batch->frame_meta_list) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)batch->frame_meta_list->data;
        if (fm)
            src_id = (int)fm->source_id;
    }
    auto rois = collect_rois(cfg, src_id, fw, fh);
    int N = 0, C = 0, H = 0, W = 0;
    shape_from_cfg(cfg, (int)rois.size(), &N, &C, &H, &W);
    if ((int)rois.size() > N)
        rois.resize((size_t)N);
    while ((int)rois.size() < N) {
        NvDsPreprocessRoi r;
        clamp_roi(&r, fw, fh);
        rois.push_back(r);
    }
    int nchw = cfg->network_input_order != 1;
    int bgr = cfg->network_color_format == 1;
    int gray = cfg->network_color_format == 2;
    float scale = cfg->pixel_norm;
    guint64 bytes = (guint64)N * (guint64)C * (guint64)H * (guint64)W * sizeof(float);
    if (bytes == 0)
        return FALSE;
    auto *priv = new TensorPriv();
    int hip_ok = 0;
    if (nvdspreprocess_hip_available()) {
        if (nvdspreprocess_hip_alloc(&priv->ptr, bytes) == 0) {
            priv->on_device = 1;
            hip_ok = 1;
            GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(vf);
            int hip_fmt =
                fmt == GST_VIDEO_FORMAT_RGBA ? NVDSPREPROCESS_FMT_RGBA : NVDSPREPROCESS_FMT_NV12;
            for (int i = 0; i < N; i++) {
                NvDsPreprocessHipJob job;
                memset(&job, 0, sizeof job);
                job.src0 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(vf, 0);
                job.pitch0 = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 0);
                if (hip_fmt == NVDSPREPROCESS_FMT_NV12) {
                    job.src1 = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(vf, 1);
                    job.pitch1 = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 1);
                }
                job.src_w = fw;
                job.src_h = fh;
                job.roi_x = (int)rois[i].left;
                job.roi_y = (int)rois[i].top;
                job.roi_w = (int)rois[i].width;
                job.roi_h = (int)rois[i].height;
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
                job.src_device = 0;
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
        priv->ptr = malloc((size_t)bytes);
        if (!priv->ptr) {
            delete priv;
            return FALSE;
        }
        memset(priv->ptr, 0, (size_t)bytes);
        if (try_roi_gather_rgba(vf, rois, H, W, (float *)priv->ptr, C, nchw, bgr, gray, scale,
                                cfg->offsets) != 0) {
            for (int i = 0; i < N; i++) {
                host_fill_roi(vf, &rois[i],
                              (float *)priv->ptr + (size_t)i * (size_t)C * (size_t)H * (size_t)W, C,
                              H, W, nchw, bgr, gray, cfg->maintain_aspect_ratio ? 1 : 0,
                              cfg->symmetric_padding ? 1 : 0, scale, cfg->offsets);
            }
        }
    }

    auto *tmeta = new NvDsPreProcessTensorMeta();
    tmeta->raw_tensor_buffer = priv->ptr;
    tmeta->buffer_size = bytes;
    tmeta->tensor_shape = {N, C, H, W};
    if (!nchw)
        tmeta->tensor_shape = {N, H, W, C};
    tmeta->data_type = NvDsDataType_FP32;
    tmeta->tensor_name = cfg->tensor_name.empty() ? std::string("input") : cfg->tensor_name;
    tmeta->gpu_id = gpu_id;
    tmeta->private_data = priv;
    tmeta->meta_id = meta_id ? (*meta_id)++ : 0;
    tmeta->maintain_aspect_ratio = cfg->maintain_aspect_ratio;

    auto *bmeta = new GstNvDsPreProcessBatchMeta();
    bmeta->target_unique_ids = cfg->target_unique_ids;
    bmeta->tensor_meta = tmeta;
    bmeta->private_data = NULL;
    for (const auto &r : rois) {
        NvDsRoiMeta rm;
        memset(&rm, 0, sizeof rm);
        rm.roi.left = r.left;
        rm.roi.top = r.top;
        rm.roi.width = r.width;
        rm.roi.height = r.height;
        if (fw > 0)
            rm.scale_ratio_x = (gdouble)W / (gdouble)r.width;
        if (fh > 0)
            rm.scale_ratio_y = (gdouble)H / (gdouble)r.height;
        bmeta->roi_vector.push_back(rm);
    }

    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
    um->user_meta_data = bmeta;
    um->base_meta.meta_type = (NvDsMetaType)NVDS_PREPROCESS_BATCH_META;
    um->base_meta.copy_func = copy_preprocess_um;
    um->base_meta.release_func = release_preprocess_um;
    um->base_meta.batch_meta = batch;
    nvds_add_user_meta_to_batch(batch, um);
    return TRUE;
}
