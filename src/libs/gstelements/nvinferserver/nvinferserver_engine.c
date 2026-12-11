/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinferserver backend: native InferenceProvider MIGraphX (dlopen
 * libmigraphx_c) by default. ORT+MIGraphX is an explicit choice and is
 * itself dlopen-only. Never TensorRT. Never link libmigraphx_c or
 * libonnxruntime. A CPU ORT session is not a backend.
 */
#include "nvinferserver_engine.h"

#include <dlfcn.h>
#include <gst/gst.h>
#include <stdlib.h>
#include <string.h>

#include "gstnvdsinfer.h"
#include "nvinferserver_ort.h"
#include "provider.h"

#ifndef HIP_MEMCPY_DEVICE_TO_HOST
#define HIP_MEMCPY_DEVICE_TO_HOST 2
#endif

static guint64 g_native_attempts;

guint64 nvinferserver_engine_native_attempts(void)
{
    return g_native_attempts;
}

static int want_native_fallback(const NvInferServerCfg *cfg)
{
    const char *env = getenv("MAINSTREAM_INFER_FALLBACK_NATIVE");
    if (cfg && cfg->ort_fallback_native)
        return 1;
    if (env && env[0] && strcmp(env, "0") != 0)
        return 1;
    return 0;
}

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
    gchar **labels;
    guint n_labels;
    gboolean labels_loaded;
};

int nvinferserver_engine_ort_ep_selected(const NvInferServerEngine *e)
{
    return e ? nvinferserver_ort_ep_selected(e->ort) : 0;
}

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
    /* publish_output: data non-NULL and nelem >= 1 (a product of factors >= 1).
     * includes/nvdsmeta.h does not promise a user meta: take it before building
     * the tensor meta so a missing one leaves nothing to undo. */
    um = nvds_acquire_user_meta_from_pool(batch);
    if (!um)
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
    um->user_meta_data = tm;
    um->base_meta.meta_type = (NvDsMetaType)NVDSINFER_TENSOR_OUTPUT_META;
    um->base_meta.release_func = tensor_meta_release;
    um->base_meta.copy_func = tensor_meta_copy;
    nvds_add_user_meta_to_frame(frame, um);
}

static void load_labels(NvInferServerEngine *e)
{
    gchar *text = NULL;
    gsize len = 0;
    gchar **lines;
    if (!e || e->labels_loaded)
        return;
    e->labels_loaded = TRUE; /* the caller checked labelfile_path */
    if (!g_file_get_contents(e->cfg.labelfile_path, &text, &len, NULL) || !text)
        return;
    if (len && text[len - 1] == '\n') {
        text[--len] = 0;
        if (len && text[len - 1] == '\r')
            text[--len] = 0;
    }
    lines = g_strsplit(text, "\n", -1);
    g_free(text);
    e->labels = lines;
    for (guint i = 0; lines[i]; i++) {
        g_strstrip(lines[i]);
        e->n_labels++;
    }
}

static int argmax_f(const float *v, size_t n, float *score)
{
    size_t best = 0;
    float bests; /* the caller checked v and n >= 1 */
    bests = v[0];
    for (size_t i = 1; i < n; i++) {
        if (v[i] > bests) {
            bests = v[i];
            best = i;
        }
    }
    if (score)
        *score = bests;
    return (int)best;
}

/* Return one acquired, still unattached meta to its pool. */
static void give_back(NvDsBatchMeta *batch, gpointer meta, NvDsMetaPool *pool)
{
    g_list_free(nvds_clear_meta_list(batch, g_list_prepend(NULL, meta), pool));
}

/* Full-frame classification: one object plus NvDsClassifierMeta. The label is
 * the labelfile line at the argmax of the first output tensor. */
static void attach_classifier_result(NvInferServerEngine *e, NvDsFrameMeta *frame,
                                     NvDsBatchMeta *batch, const float *data, size_t nelem)
{
    int best;
    float score = 0.f;
    const char *label;
    NvDsObjectMeta *obj;
    NvDsClassifierMeta *cm;
    NvDsLabelInfo *li;
    if (!e || !frame || !batch || !data || nelem == 0)
        return;
    if (e->cfg.network_type != NVINFERSERVER_NET_CLASSIFIER || !e->cfg.labelfile_path[0])
        return;
    load_labels(e);
    best = argmax_f(data, nelem, &score);
    if (best < 0 || !e->labels || (guint)best >= e->n_labels || !e->labels[best])
        return;
    label = e->labels[best];
    /* includes/nvdsmeta.h does not promise the pools always hand out a meta:
     * acquire all three first and give back whatever was acquired. */
    obj = nvds_acquire_obj_meta_from_pool(batch);
    cm = nvds_acquire_classifier_meta_from_pool(batch);
    li = nvds_acquire_label_info_meta_from_pool(batch);
    if (!obj || !cm || !li) {
        if (obj)
            give_back(batch, obj, batch->obj_meta_pool);
        if (cm)
            give_back(batch, cm, batch->classifier_meta_pool);
        if (li)
            give_back(batch, li, batch->label_info_meta_pool);
        return;
    }
    obj->unique_component_id = (gint)e->cfg.unique_id;
    obj->class_id = best;
    obj->confidence = score;
    obj->rect_params.left = 0.f;
    obj->rect_params.top = 0.f;
    obj->rect_params.width = (float)frame->source_frame_width;
    obj->rect_params.height = (float)frame->source_frame_height;
    g_strlcpy(obj->obj_label, label, MAX_LABEL_SIZE);
    obj->text_params.display_text = g_strdup(label);
    obj->text_params.font_params.font_name = (char *)"Serif";
    obj->text_params.font_params.font_size = 11;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    cm->unique_component_id = (gint)e->cfg.unique_id;
    li->num_classes = e->n_labels;
    li->result_class_id = (guint)best;
    li->result_prob = score;
    li->label_id = 0;
    g_strlcpy(li->result_label, label, MAX_LABEL_SIZE);
    nvds_add_label_info_meta_to_classifier(cm, li);
    nvds_add_classifier_meta_to_object(obj, cm);
}

/* mainstream change: a detector's 6 floats are left, top, width,
 * height, score, class from the compiled graph. The 32x32 dummy box is not
 * used once the program ran. Classifiers and other widths are unchanged. */
static void attach_detector_box(NvInferServerEngine *e, NvDsFrameMeta *frame, NvDsBatchMeta *batch,
                                const float *data)
{
    NvDsObjectMeta *obj;
    float left, top, width, height, score;
    if (e->cfg.network_type != NVINFERSERVER_NET_DETECTOR)
        return;
    left = data[0];
    top = data[1];
    width = data[2];
    height = data[3];
    score = data[4];
    if (!(score > 0.f) || !(width > 0.f) || !(height > 0.f))
        return;
    obj = nvds_acquire_obj_meta_from_pool(batch);
    if (!obj)
        return;
    obj->unique_component_id = (gint)e->cfg.unique_id;
    obj->class_id = (gint)data[5];
    obj->confidence = score;
    obj->rect_params.left = left;
    obj->rect_params.top = top;
    obj->rect_params.width = width;
    obj->rect_params.height = height;
    obj->rect_params.border_width = 2;
    g_strlcpy(obj->obj_label, "det", MAX_LABEL_SIZE);
    obj->text_params.display_text = g_strdup("det");
    obj->text_params.font_params.font_name = (char *)"Serif";
    obj->text_params.font_params.font_size = 11;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
}

static void publish_output(NvInferServerEngine *e, NvDsFrameMeta *frame, NvDsBatchMeta *batch,
                           const float *data, size_t nelem, const int64_t *shape, int32_t nd,
                           const char *name)
{
    /* Both callers pass a non-NULL buffer of nelem >= 1 floats. */
    if (e->cfg.output_tensor_meta)
        attach_tensor_meta(e, frame, batch, data, nelem, shape, nd, name);
    attach_classifier_result(e, frame, batch, data, nelem);
    if (nelem == 6)
        attach_detector_box(e, frame, batch, data);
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
    /* mainstream change: infer_frame binds one frame. max_batch_size
     * from the pbtxt would compile a different batch and provider_run rejects it. */
    B = 1;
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

    if (model &&
        nvinferserver_provider_resolve(e->cfg.infer_provider) == NVINFERSERVER_PROV_ORT_MIGRAPHX) {
        NvInferServerOrtEpOpts o;
        NvInferServerOrtEpResult res;
        memset(&o, 0, sizeof o);
        o.onnx_path = model;
        o.device_id = (int)e->cfg.gpu_id;
        o.fallback_native = want_native_fallback(&e->cfg);
        o.disable_cpu_fallback = 1;
        res = nvinferserver_ort_open_ep(&o, &e->ort);
        if (res == NVINFERSERVER_ORT_EP_OK && e->ort) {
            g_strlcpy(e->backend, "ort-migraphx", sizeof e->backend);
            return e;
        }
        if (res != NVINFERSERVER_ORT_EP_FALLBACK_NATIVE) {
            GST_ERROR("nvinferserver: ORT MIGraphX EP unavailable (%s)",
                      nvinferserver_ort_last_error());
            nvinferserver_engine_close(e);
            return NULL;
        }
        GST_WARNING("nvinferserver: ORT MIGraphX EP failed (%s); explicit native fallback",
                    nvinferserver_ort_last_error());
    }
    if (model) {
        ProviderConfig pc;
        g_native_attempts++;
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
    g_strfreev(e->labels);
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

/* Sequence the run before reading *n_out. Passing *n_out as a sibling
 * argument of provider_run is unspecified and can observe the old count. */
static gboolean run_provider(NvInferServerEngine *e, ProviderTensor *ins, int32_t n_in,
                             ProviderTensor **outs, int32_t *n_out)
{
    ProviderStatus st = provider_run(e->ctx, e->prog, ins, n_in, outs, n_out);
    return run_ok(st, n_out ? *n_out : 0);
}

static gboolean run_migraphx(NvInferServerEngine *e, float *inbuf, int C, int H, int W,
                             ProviderTensor **outs, int32_t *n_out)
{
    ProviderTensor ins[2];
    int64_t sh[4] = {1, C, H, W};
    static const char *names[] = {"images",    "data",        "input", "input.1", "input_1",
                                  "input_1:0", "image_input", "A",     NULL};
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
        if (run_provider(e, ins, 2, outs, n_out)) {
            e->n_in = 2;
            g_strlcpy(e->in_name, ins[0].name, sizeof e->in_name);
            return TRUE;
        }
    }
    /* A named single input (input_1:0, image_input) is not the two-input Add. */
    if (e->in_name[0]) {
        ins[0].name = e->in_name;
        if (run_provider(e, ins, 1, outs, n_out)) {
            e->n_in = 1;
            return TRUE;
        }
    }
    if (e->n_in == 1 && e->in_name[0]) {
        ins[0].name = e->in_name;
        return run_provider(e, ins, 1, outs, n_out);
    }
    for (int i = 0; names[i]; i++) {
        ins[0].name = names[i];
        if (run_provider(e, ins, 1, outs, n_out)) {
            g_strlcpy(e->in_name, names[i], sizeof e->in_name);
            e->n_in = 1;
            return TRUE;
        }
    }
    return FALSE;
}

const char *nvinferserver_engine_error(const NvInferServerEngine *e)
{
    const char *msg = NULL;
    if (e && e->ort)
        msg = nvinferserver_ort_last_error();
    else if (e && e->ctx)
        msg = provider_error_string(e->ctx);
    return msg && msg[0] ? msg : "inference run failed";
}

gboolean nvinferserver_engine_infer_frame(NvInferServerEngine *e, GstVideoFrame *vf,
                                          NvDsFrameMeta *frame, NvDsBatchMeta *batch)
{
    int C = 0, H = 0, W = 0;
    float *inbuf;
    if (!e || !vf || !frame || !batch)
        return FALSE;
    /* nvinferserver_engine_open only returns ready engines; preproc uses g_malloc. */
    inbuf = preproc(e, vf, &C, &H, &W);
    if (e->ort) {
        float *out = NULL;
        int64_t osh[8];
        int32_t ond = 0;
        size_t nelem = 0;
        int64_t sh[4] = {1, C, H, W};
        gboolean ok =
            nvinferserver_ort_run(e->ort, inbuf, sh, 4, e->in_name, &out, osh, &ond, &nelem) && out;
        if (ok)
            publish_output(e, frame, batch, out, nelem, osh, ond, "output");
        g_free(out);
        g_free(inbuf);
        return ok;
    }
    /* A run that fails returns FALSE: the element reports it as DeepStream's
     * "inference failed" instead of passing the frame on without metadata. */
    gboolean ok = FALSE;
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
            if (hp) {
                publish_output(e, frame, batch, hp, n, outs[0].shape, outs[0].shape_len,
                               outs[0].name);
                ok = TRUE;
            }
            else {
                GST_WARNING("nvinferserver: device output copy failed");
            }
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
    return ok;
}
