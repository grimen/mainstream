/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinferserver backend: ONNX Runtime (optional pkg-config) or A4
 * InferenceProvider MIGraphX (dlopen libmigraphx_c). Never TensorRT, never
 * link libmigraphx_c.
 */
#include "nvinferserver_engine.h"

#include <dlfcn.h>
#include <gst/gst.h>
#include <string.h>

#include "gstnvdsinfer.h"
#include "nvinferserver_ort.h"
#include "provider.h"

#ifndef HIP_MEMCPY_DEVICE_TO_HOST
#define HIP_MEMCPY_DEVICE_TO_HOST 2
#endif

static void *dup_bytes(const void *p, size_t n)
{
    void *d;
    if (!p || n == 0)
        return NULL;
    d = g_malloc(n);
    memcpy(d, p, n);
    return d;
}

struct NvInferServerEngine {
    NvInferServerCfg cfg;
    ProviderCtx *ctx;
    ProviderProgram *prog;
    NvInferServerOrt *ort;
    int64_t shape[4];
    int32_t shape_len;
    int n_in;
    gchar in_name[64];
    gchar backend[32];
};

static void tensor_meta_release(gpointer data, gpointer user)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsInferTensorMeta *tm;
    (void)user;
    if (!um)
        return;
    tm = (NvDsInferTensorMeta *)um->user_meta_data;
    if (!tm) {
        um->user_meta_data = NULL;
        return;
    }
    if (tm->output_layers_info) {
        guint i;
        for (i = 0; i < tm->num_output_layers; i++)
            g_free((gpointer)tm->output_layers_info[i].layerName);
        g_free(tm->output_layers_info);
    }
    if (tm->out_buf_ptrs_host) {
        guint i;
        for (i = 0; i < tm->num_output_layers; i++)
            g_free(tm->out_buf_ptrs_host[i]);
        g_free(tm->out_buf_ptrs_host);
    }
    g_free(tm->out_buf_ptrs_dev);
    g_free(tm);
    um->user_meta_data = NULL;
}

static gpointer tensor_meta_copy(gpointer data, gpointer user)
{
    NvDsUserMeta *src = (NvDsUserMeta *)data;
    NvDsInferTensorMeta *tm, *d;
    (void)user;
    if (!src || !src->user_meta_data)
        return NULL;
    tm = (NvDsInferTensorMeta *)src->user_meta_data;
    d = dup_bytes(tm, sizeof *tm);
    d->output_layers_info = g_new0(NvDsInferLayerInfo, tm->num_output_layers);
    d->out_buf_ptrs_host = g_new0(void *, tm->num_output_layers);
    d->out_buf_ptrs_dev = NULL;
    for (guint i = 0; i < tm->num_output_layers; i++) {
        size_t bytes;
        d->output_layers_info[i] = tm->output_layers_info[i];
        d->output_layers_info[i].layerName = g_strdup(tm->output_layers_info[i].layerName);
        bytes = (size_t)tm->output_layers_info[i].inferDims.numElements * sizeof(float);
        d->out_buf_ptrs_host[i] = dup_bytes(tm->out_buf_ptrs_host[i], bytes);
        d->output_layers_info[i].buffer = d->out_buf_ptrs_host[i];
    }
    return d;
}

static void attach_tensor_meta(NvInferServerEngine *e, NvDsFrameMeta *frame, NvDsBatchMeta *batch,
                               const float *data, size_t nelem, const int64_t *shape, int32_t nd,
                               const char *name)
{
    NvDsInferTensorMeta *tm;
    NvDsUserMeta *um;
    guint i;
    if (!e || !frame || !batch || !data || nelem == 0)
        return;
    tm = g_new0(NvDsInferTensorMeta, 1);
    tm->unique_id = e->cfg.unique_id;
    tm->gpu_id = (gint)e->cfg.gpu_id;
    tm->num_output_layers = 1;
    tm->network_info.channels = e->cfg.infer_c > 0 ? (unsigned)e->cfg.infer_c : 3;
    tm->network_info.height = e->cfg.infer_h > 0 ? (unsigned)e->cfg.infer_h : 0;
    tm->network_info.width = e->cfg.infer_w > 0 ? (unsigned)e->cfg.infer_w : 0;
    tm->output_layers_info = g_new0(NvDsInferLayerInfo, 1);
    tm->output_layers_info[0].dataType = FLOAT;
    tm->output_layers_info[0].inferDims.numDims = nd > 0 ? (unsigned)nd : 1;
    tm->output_layers_info[0].inferDims.numElements = (unsigned)nelem;
    for (i = 0; i < tm->output_layers_info[0].inferDims.numDims && i < NVDSINFER_MAX_DIMS; i++)
        tm->output_layers_info[0].inferDims.d[i] =
            (unsigned)(shape && i < (guint)nd ? shape[i] : 1);
    tm->output_layers_info[0].layerName = g_strdup(name ? name : "output");
    tm->out_buf_ptrs_host = g_new0(void *, 1);
    tm->out_buf_ptrs_host[0] = dup_bytes(data, nelem * sizeof(float));
    tm->output_layers_info[0].buffer = tm->out_buf_ptrs_host[0];
    um = nvds_acquire_user_meta_from_pool(batch);
    um->user_meta_data = tm;
    um->base_meta.meta_type = (NvDsMetaType)NVDSINFER_TENSOR_OUTPUT_META;
    um->base_meta.release_func = tensor_meta_release;
    um->base_meta.copy_func = tensor_meta_copy;
    nvds_add_user_meta_to_frame(frame, um);
}

static int clampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static void yuv_to_rgb(int y, int u, int v, guint8 *r, guint8 *g, guint8 *b)
{
    int c = y - 16;
    int d = u - 128;
    int e = v - 128;
    int R = (298 * c + 409 * e + 128) >> 8;
    int G = (298 * c - 100 * d - 208 * e + 128) >> 8;
    int B = (298 * c + 516 * d + 128) >> 8;
    *r = (guint8)clampi(R, 0, 255);
    *g = (guint8)clampi(G, 0, 255);
    *b = (guint8)clampi(B, 0, 255);
}

static void sample_rgb(const GstVideoFrame *f, int x, int y, guint8 *r, guint8 *g, guint8 *b)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    GstVideoFormat fmt;
    x = clampi(x, 0, w - 1);
    y = clampi(y, 0, h - 1);
    fmt = GST_VIDEO_FRAME_FORMAT(f);
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        int ypitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        int uvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
        int Y = yp[y * ypitch + x];
        int uvx = x & ~1;
        int U = uv[(y / 2) * uvpitch + uvx];
        int V = uv[(y / 2) * uvpitch + uvx + 1];
        yuv_to_rgb(Y, U, V, r, g, b);
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_RGBA || fmt == GST_VIDEO_FORMAT_RGBx) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        int pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        guint8 *px = p + y * pitch + x * 4;
        *r = px[0];
        *g = px[1];
        *b = px[2];
        return;
    }
    *r = *g = *b = 0;
}

static float *preproc(NvInferServerEngine *e, const GstVideoFrame *f, int *out_c, int *out_h,
                      int *out_w)
{
    int C = e->cfg.infer_c > 0 ? e->cfg.infer_c : 3;
    int H = e->cfg.infer_h > 0 ? e->cfg.infer_h : 8;
    int W = e->cfg.infer_w > 0 ? e->cfg.infer_w : 8;
    int src_w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int src_h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    float scale = e->cfg.net_scale != 0.f ? e->cfg.net_scale : 1.f;
    float *dst = g_malloc(sizeof(float) * (size_t)C * (size_t)H * (size_t)W);
    if (!dst)
        return NULL;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            guint8 r, g, b;
            int sx = src_w > 0 ? x * src_w / W : 0;
            int sy = src_h > 0 ? y * src_h / H : 0;
            sample_rgb(f, sx, sy, &r, &g, &b);
            float ch[3] = {(float)r * scale, (float)g * scale, (float)b * scale};
            if (C == 1)
                dst[y * W + x] = (ch[0] + ch[1] + ch[2]) / 3.f;
            else {
                for (int c = 0; c < C && c < 3; c++)
                    dst[(c * H + y) * W + x] = ch[c];
            }
        }
    }
    *out_c = C;
    *out_h = H;
    *out_w = W;
    return dst;
}

NvInferServerEngine *nvinferserver_engine_open(const NvInferServerCfg *cfg)
{
    NvInferServerEngine *e;
    const char *model;
    int C, H, W, B;
    if (!cfg)
        return NULL;
    e = g_new0(NvInferServerEngine, 1);
    e->cfg = *cfg;
    model = cfg->onnx_file[0] ? cfg->onnx_file : NULL;
    C = e->cfg.infer_c > 0 ? e->cfg.infer_c : 3;
    H = e->cfg.infer_h > 0 ? e->cfg.infer_h : 8;
    W = e->cfg.infer_w > 0 ? e->cfg.infer_w : 8;
    B = e->cfg.batch_size > 0 ? (int)e->cfg.batch_size : 1;
    e->shape[0] = B;
    e->shape[1] = C;
    e->shape[2] = H;
    e->shape[3] = W;
    e->shape_len = 4;
    e->cfg.infer_c = C;
    e->cfg.infer_h = H;
    e->cfg.infer_w = W;
    if (cfg->in_name[0])
        g_strlcpy(e->in_name, cfg->in_name, sizeof e->in_name);

    if (model && nvinferserver_ort_available()) {
        e->ort = nvinferserver_ort_open(model);
        if (e->ort) {
            g_strlcpy(e->backend, "ort", sizeof e->backend);
            return e;
        }
    }
    if (model) {
        ProviderConfig pc;
        memset(&pc, 0, sizeof pc);
        pc.model_path = model;
        pc.precision = NV_PROV_FP32;
        pc.batch_mode = 0;
        pc.gpu_id = (int)e->cfg.gpu_id;
        pc.cache_dir = getenv("MAINSTREAM_MXR_CACHE");
        if (provider_create(&pc, NV_PROV_MIGRAPHX, &e->ctx) == NV_PROV_OK && e->ctx) {
            if (provider_program_get(e->ctx, e->shape, e->shape_len, B, &e->prog) == NV_PROV_OK) {
                g_strlcpy(e->backend, "migraphx", sizeof e->backend);
                return e;
            }
            GST_WARNING("nvinferserver: MIGraphX compile failed (%s)",
                        provider_error_string(e->ctx));
            provider_destroy(e->ctx);
            e->ctx = NULL;
            e->prog = NULL;
        }
    }
    nvinferserver_engine_close(e);
    return NULL;
}

void nvinferserver_engine_close(NvInferServerEngine *e)
{
    if (!e)
        return;
    if (e->ctx)
        provider_destroy(e->ctx);
    nvinferserver_ort_close(e->ort);
    g_free(e);
}

gboolean nvinferserver_engine_ready(const NvInferServerEngine *e)
{
    if (!e)
        return FALSE;
    if (e->ort)
        return TRUE;
    return e->ctx && e->prog;
}

const char *nvinferserver_engine_backend(const NvInferServerEngine *e)
{
    return e && e->backend[0] ? e->backend : "dummy";
}

static int d2h(void *host, const void *dev, size_t n)
{
    static int once;
    static int (*hipMemcpy)(void *, const void *, size_t, int);
    if (!once) {
        static const char *cands[] = {"libamdhip64.so", "/opt/rocm/lib/libamdhip64.so", NULL};
        void *h = NULL;
        const char *env = getenv("HIP_LIB");
        if (env && env[0])
            h = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
        for (int i = 0; !h && cands[i]; i++)
            h = dlopen(cands[i], RTLD_LAZY | RTLD_LOCAL);
        if (h)
            hipMemcpy = (int (*)(void *, const void *, size_t, int))dlsym(h, "hipMemcpy");
        once = 1;
    }
    if (!hipMemcpy)
        return -1;
    return hipMemcpy(host, dev, n, HIP_MEMCPY_DEVICE_TO_HOST);
}

static gboolean run_ok(ProviderStatus st, int32_t n_out)
{
    return st == NV_PROV_OK && n_out > 0;
}

static gboolean run_migraphx(NvInferServerEngine *e, float *inbuf, int C, int H, int W,
                             ProviderTensor **outs, int32_t *n_out)
{
    ProviderTensor ins[2];
    int64_t sh[4] = {1, C, H, W};
    static const char *names[] = {"images", "data", "input", "input.1", "A", NULL};
    memset(ins, 0, sizeof ins);
    ins[0].ptr = inbuf;
    ins[0].shape = sh;
    ins[0].shape_len = 4;
    ins[0].device = 0;
    ins[1] = ins[0];
    *outs = NULL;
    *n_out = 0;
    /* tiny_add.onnx is Add(A,B). Try two-input first so a 1-input "A" bind
     * cannot succeed with an empty extra parameter. */
    if (e->n_in != 1) {
        ins[0].name = e->in_name[0] ? e->in_name : "A";
        ins[1].name = "B";
        if (run_ok(provider_run(e->ctx, e->prog, ins, 2, outs, n_out), *n_out)) {
            e->n_in = 2;
            g_strlcpy(e->in_name, ins[0].name, sizeof e->in_name);
            return TRUE;
        }
    }
    if (e->n_in == 1 && e->in_name[0]) {
        ins[0].name = e->in_name;
        return run_ok(provider_run(e->ctx, e->prog, ins, 1, outs, n_out), *n_out);
    }
    for (int i = 0; names[i]; i++) {
        ins[0].name = names[i];
        if (run_ok(provider_run(e->ctx, e->prog, ins, 1, outs, n_out), *n_out)) {
            g_strlcpy(e->in_name, names[i], sizeof e->in_name);
            e->n_in = 1;
            return TRUE;
        }
    }
    return FALSE;
}

gboolean nvinferserver_engine_infer_frame(NvInferServerEngine *e, GstVideoFrame *vf,
                                          NvDsFrameMeta *frame, NvDsBatchMeta *batch)
{
    int C = 0, H = 0, W = 0;
    float *inbuf;
    if (!e || !vf || !frame || !batch)
        return FALSE;
    if (!nvinferserver_engine_ready(e))
        return FALSE;
    inbuf = preproc(e, vf, &C, &H, &W);
    if (!inbuf)
        return FALSE;
    if (e->ort) {
        float *out = NULL;
        int64_t osh[8];
        int32_t ond = 0;
        size_t nelem = 0;
        int64_t sh[4] = {1, C, H, W};
        if (nvinferserver_ort_run(e->ort, inbuf, sh, 4, e->in_name, &out, osh, &ond, &nelem) &&
            out) {
            attach_tensor_meta(e, frame, batch, out, nelem, osh, ond, "output");
            g_free(out);
        }
        g_free(inbuf);
        return TRUE;
    }
    {
        ProviderTensor *outs = NULL;
        int32_t n_out = 0;
        if (run_migraphx(e, inbuf, C, H, W, &outs, &n_out) && outs && n_out > 0 && outs[0].ptr) {
            size_t n = 1;
            const float *hp = (const float *)outs[0].ptr;
            void *hold = NULL;
            for (int i = 0; i < outs[0].shape_len; i++)
                n *= outs[0].shape[i] > 0 ? (size_t)outs[0].shape[i] : 1;
            if (outs[0].device) {
                hold = g_malloc(n * sizeof(float));
                if (!hold || d2h(hold, outs[0].ptr, n * sizeof(float)) != 0) {
                    g_free(hold);
                    hold = NULL;
                    hp = NULL;
                }
                else
                    hp = hold;
            }
            if (hp)
                attach_tensor_meta(e, frame, batch, hp, n, outs[0].shape, outs[0].shape_len,
                                   outs[0].name);
            g_free(hold);
        }
        else {
            GST_WARNING("nvinferserver: provider_run failed: %s",
                        e->ctx ? provider_error_string(e->ctx) : "?");
        }
        if (outs && e->ctx)
            provider_outputs_release(e->ctx, outs);
    }
    g_free(inbuf);
    return TRUE;
}
