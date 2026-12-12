/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract: after HIP NV12 preprocess, provider_run must see a HIP
 * device pointer (ProviderTensor.device==1) and the input CxHxW float tensor
 * must not be downloaded (0 D2H of that tensor). Dummy engine is not this
 * path. CPU/host fallback remains when HIP is absent.
 *
 * SKIP without HIP / libmigraphx_c / tiny_add.onnx. Do not parse logs.
 */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsmeta.h"
#include "gstnvinfer.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_preproc_hip.h"
#include "nvdsmeta.h"
#include "provider.h"
#include "mgx_api.h"
#include "nvinfer_test_parse_expect.h"

#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
#endif

uint64_t nvinfer_engine_provider_call_count(void);
int nvinfer_engine_last_provider_batch(void);

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_atomic_int_inc(&g_fail);                                                             \
        }                                                                                          \
    } while (0)

static gint capture_calls, replay_calls, scope_opens, scope_closes, scope_depth;
static gboolean reject_startup_runs;
static ProviderCtx *last_scope_context;
static int (*real_capture_begin)(void *, int);
static int (*real_graph_launch)(void *, void *);

void *__real_dlsym(void *handle, const char *name);
ProviderStatus __real_mgx_graph_capture_scope(ProviderCtx *ctx, int enabled);
ProviderStatus __real_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                   const ProviderTensor *in, int32_t n_in, ProviderTensor **out,
                                   int32_t *n_out);

static int observe_capture(void *stream, int mode)
{
    CHECK(g_atomic_int_get(&scope_depth) > 0, "HIP capture occurs only during startup admission");
    g_atomic_int_inc(&capture_calls);
    return real_capture_begin(stream, mode);
}

static int observe_replay(void *exec, void *stream)
{
    g_atomic_int_inc(&replay_calls);
    return real_graph_launch(exec, stream);
}

void *__wrap_dlsym(void *handle, const char *name)
{
    void *symbol = __real_dlsym(handle, name);
    if (symbol && !strcmp(name, "hipStreamBeginCapture")) {
        real_capture_begin = (int (*)(void *, int))symbol;
        return (void *)observe_capture;
    }
    if (symbol && !strcmp(name, "hipGraphLaunch")) {
        real_graph_launch = (int (*)(void *, void *))symbol;
        return (void *)observe_replay;
    }
    return symbol;
}

ProviderStatus __wrap_mgx_graph_capture_scope(ProviderCtx *ctx, int enabled)
{
    ProviderStatus status = __real_mgx_graph_capture_scope(ctx, enabled);
    if (status == NV_PROV_OK) {
        last_scope_context = ctx;
        if (enabled) {
            g_atomic_int_inc(&scope_opens);
            g_atomic_int_inc(&scope_depth);
        }
        else {
            g_atomic_int_inc(&scope_closes);
            if (g_atomic_int_get(&scope_depth) > 0)
                g_atomic_int_add(&scope_depth, -1);
        }
    }
    return status;
}

#ifdef MAINSTREAM_TEST_WRAP_HIP
static void parser_note_provider_outputs(const ProviderTensor *outputs, int32_t count);
#endif

ProviderStatus __wrap_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                   const ProviderTensor *in, int32_t n_in, ProviderTensor **out,
                                   int32_t *n_out)
{
    if (reject_startup_runs && g_atomic_int_get(&scope_depth)) {
        *out = NULL;
        *n_out = 0;
        return NV_PROV_ERR_RUN;
    }
    ProviderStatus status = __real_provider_run(ctx, prog, in, n_in, out, n_out);
#ifdef MAINSTREAM_TEST_WRAP_HIP
    if (status == NV_PROV_OK)
        parser_note_provider_outputs(*out, *n_out);
#endif
    return status;
}

static gboolean graph_requested(void)
{
    return g_strcmp0(g_getenv("MAINSTREAM_MIGRAPHX_GRAPH"), "1") == 0;
}

#ifdef MAINSTREAM_TEST_WRAP_HIP
#define PARSER_GATE_OUTPUTS 8

typedef struct {
    GMutex lock;
    GCond cond;
    gboolean first_entered, second_staged, release_first;
    guint entries, active, peak;
    /* Device outputs of the second context's inference that still await readback. */
    const void *second_outputs[PARSER_GATE_OUTPUTS];
    guint second_pending;
    gboolean second_inferred;
    /* Second-context readbacks queued on a stream that has not synchronized. */
    const void *second_queued[PARSER_GATE_OUTPUTS];
    guint second_queued_n;
} ParserGate;

static ParserGate *parser_gate;
static GPrivate parser_worker = G_PRIVATE_INIT(NULL);
static GPrivate parser_copy_stream = G_PRIVATE_INIT(NULL);
int __real_hipMemcpy(void *dst, const void *src, size_t bytes, int kind);
int __real_hipMemcpyAsync(void *dst, const void *src, size_t bytes, int kind, void *stream);
int __real_hipStreamSynchronize(void *stream);

/* Remember which device tensors the second context's inference produced, so
 * that only their readback counts as output staging. Device-to-host copies made
 * before inference returns (host preprocessing, diagnostics) never qualify. */
static void parser_note_provider_outputs(const ProviderTensor *outputs, int32_t count)
{
    ParserGate *gate = parser_gate;
    if (!gate || GPOINTER_TO_INT(g_private_get(&parser_worker)) != 2)
        return;
    g_mutex_lock(&gate->lock);
    gate->second_inferred = TRUE;
    gate->second_pending = 0;
    for (int32_t i = 0; outputs && i < count; i++) {
        if (!outputs[i].device || !outputs[i].ptr)
            continue;
        if (gate->second_pending < PARSER_GATE_OUTPUTS)
            gate->second_outputs[gate->second_pending] = outputs[i].ptr;
        gate->second_pending++;
    }
    g_mutex_unlock(&gate->lock);
}

/* One device output of the second context's inference is now on the host. The
 * gate counts as staged once every output of that inference has been read back
 * and the copy has completed. */
static void parser_output_copied(const void *src)
{
    ParserGate *gate = parser_gate;
    if (!gate || GPOINTER_TO_INT(g_private_get(&parser_worker)) != 2)
        return;
    g_mutex_lock(&gate->lock);
    guint tracked = MIN(gate->second_pending, (guint)PARSER_GATE_OUTPUTS);
    for (guint i = 0; i < tracked; i++) {
        if (gate->second_outputs[i] != src)
            continue;
        gate->second_outputs[i] = gate->second_outputs[tracked - 1];
        gate->second_pending--;
        if (!gate->second_pending) {
            gate->second_staged = TRUE;
            g_cond_broadcast(&gate->cond);
        }
        break;
    }
    g_mutex_unlock(&gate->lock);
}
int __wrap_hipMemcpy(void *dst, const void *src, size_t bytes, int kind)
{
    int status = __real_hipMemcpy(dst, src, bytes, kind);
    if (!status && kind == 2 && bytes)
        parser_output_copied(src);
    return status;
}
/* An asynchronous readback is complete only after its stream synchronizes, so
 * remember the queued sources per thread and count them at that point. */
int __wrap_hipMemcpyAsync(void *dst, const void *src, size_t bytes, int kind, void *stream)
{
    int status = __real_hipMemcpyAsync(dst, src, bytes, kind, stream);
    ParserGate *gate = parser_gate;
    if (!status && kind == 2 && bytes && gate &&
        GPOINTER_TO_INT(g_private_get(&parser_worker)) == 2) {
        g_private_set(&parser_copy_stream, stream);
        g_mutex_lock(&gate->lock);
        if (gate->second_queued_n < PARSER_GATE_OUTPUTS)
            gate->second_queued[gate->second_queued_n++] = src;
        g_mutex_unlock(&gate->lock);
    }
    return status;
}
int __wrap_hipStreamSynchronize(void *stream)
{
    int status = __real_hipStreamSynchronize(stream);
    ParserGate *gate = parser_gate;
    if (!status && gate && stream && stream == g_private_get(&parser_copy_stream)) {
        const void *queued[PARSER_GATE_OUTPUTS];
        g_private_set(&parser_copy_stream, NULL);
        g_mutex_lock(&gate->lock);
        guint n = gate->second_queued_n;
        memcpy(queued, gate->second_queued, n * sizeof queued[0]);
        gate->second_queued_n = 0;
        g_mutex_unlock(&gate->lock);
        for (guint i = 0; i < n; i++)
            parser_output_copied(queued[i]);
    }
    return status;
}

/* Kernel id of the calling thread, 0 when proc(5) is unavailable. */
static gint parser_thread_id(void)
{
    gint tid = 0;
    FILE *file = fopen("/proc/thread-self/stat", "r");
    if (!file)
        return 0;
    if (fscanf(file, "%d", &tid) != 1)
        tid = 0;
    fclose(file);
    return tid;
}

/* Scheduler state of one thread of this process, from proc(5): 'R' while it is
 * running or runnable, 'S' or 'D' while it is blocked, 0 once it has exited. */
static char parser_thread_state(gint tid)
{
    char path[64], line[256], state = 0;
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    FILE *file = fopen(path, "r");
    if (!file)
        return 0;
    if (fgets(line, sizeof line, file)) {
        const char *name_end = strrchr(line, ')');
        if (name_end && name_end[1] == ' ')
            state = name_end[2];
    }
    fclose(file);
    return state;
}

static void parser_callback_hook(int entering)
{
    ParserGate *gate = parser_gate;
    g_mutex_lock(&gate->lock);
    if (entering) {
        gate->entries++;
        gate->active++;
        gate->peak = MAX(gate->peak, gate->active);
        if (gate->entries == 1) {
            gate->first_entered = TRUE;
            g_cond_broadcast(&gate->cond);
            while (!gate->release_first)
                g_cond_wait(&gate->cond, &gate->lock);
        }
    }
    else {
        gate->active--;
    }
    g_cond_broadcast(&gate->cond);
    g_mutex_unlock(&gate->lock);
}
#endif

static int file_exists(const char *p)
{
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void *load_mgx(void)
{
    static const char *cands[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                                  "/opt/rocm/lib/libmigraphx_c.so.3", NULL};
    const char *env = getenv("MIGRAPHX_LIB");
    if (env && env[0]) {
        void *h = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    for (int i = 0; cands[i]; i++) {
        void *h = dlopen(cands[i], RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    return NULL;
}

static GstBuffer *map_nv12(GstVideoInfo *info, GstVideoFrame *vf, int w, int h)
{
    gst_video_info_set_format(info, GST_VIDEO_FORMAT_NV12, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info->size, NULL);
    if (!buf)
        return NULL;
    if (!gst_video_frame_map(vf, info, buf, GST_MAP_READWRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    return buf;
}

static void fill_nv12(GstVideoFrame *vf, guint8 Y, guint8 U, guint8 V)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(vf);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(vf);
    guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(vf, 0);
    guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(vf, 1);
    int ypitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 0);
    int uvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 1);
    int uvh = (int)GST_VIDEO_FRAME_COMP_HEIGHT(vf, 1);
    for (int y = 0; y < h; y++)
        memset(yp + y * ypitch, Y, (size_t)w);
    for (int y = 0; y < uvh; y++) {
        guint8 *row = uv + y * uvpitch;
        for (int x = 0; x + 1 < w; x += 2) {
            row[x] = U;
            row[x + 1] = V;
        }
    }
}

static NvInferEngine *open_tiny_batch(gboolean output_tensor_meta, guint batch_size)
{
    char onnx[512];
    NvInferCfg cfg;
    NvInferEngine *eng;
    snprintf(onnx, sizeof onnx, "%s/tests/models/%s", NVINFER_REPO_ROOT,
             output_tensor_meta ? "tiny_conv.onnx" : "tiny_add.onnx");
    CHECK(file_exists(onnx), "tiny ONNX model in-tree");
    if (!file_exists(onnx))
        return NULL;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    cfg.network_type = 100;
    cfg.process_mode = 1;
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = batch_size;
    cfg.net_scale = 1.f;
    cfg.output_tensor_meta = output_tensor_meta;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "engine ready (not dummy)");
    CHECK(nvinfer_engine_backend(eng) && strcmp(nvinfer_engine_backend(eng), "migraphx") == 0,
          "backend migraphx");
    if (eng) {
        const char *tgt = nvinfer_engine_migraphx_target(eng);
        printf("migraphx_target=%s\n", tgt ? tgt : "");
        CHECK(tgt && strcmp(tgt, "gpu") == 0, "migraphx_target=gpu");
    }
    return eng;
}

static NvInferEngine *open_tiny_with_meta(gboolean output_tensor_meta)
{
    return open_tiny_batch(output_tensor_meta, output_tensor_meta ? 2 : 1);
}

static NvInferEngine *open_tiny(void)
{
    return open_tiny_with_meta(FALSE);
}

/* Counter must be live: host-dst kernel path still D2Hs (legacy unit API). */
static void test_host_dst_counts_d2h(void)
{
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf = map_nv12(&info, &vf, 16, 16);
    float dst[3 * 8 * 8];
    NvInferPreprocHipJob job;
    uint64_t c0;
    CHECK(buf != NULL, "map nv12 counter");
    if (!buf)
        return;
    fill_nv12(&vf, 128, 128, 128);
    memset(&job, 0, sizeof job);
    job.y = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
    job.y_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
    job.uv = GST_VIDEO_FRAME_PLANE_DATA(&vf, 1);
    job.uv_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 1);
    job.uv_h = (int)GST_VIDEO_FRAME_COMP_HEIGHT(&vf, 1);
    job.src_w = 16;
    job.src_h = 16;
    job.roi_w = 16;
    job.roi_h = 16;
    job.dst = dst;
    job.C = 3;
    job.H = 8;
    job.W = 8;
    job.scale = 1.f;
    c0 = nvinfer_engine_input_tensor_d2h_count();
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "host-dst preproc");
    CHECK(nvinfer_engine_input_tensor_d2h_count() == c0 + 1, "host dst D2Hs input tensor");
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void test_engine_nv12_device_no_d2h(void)
{
    NvInferEngine *eng = open_tiny();
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    uint64_t d0;
    int hits0;
    if (!eng)
        return;

    buf = map_nv12(&info, &vf, 32, 32);
    CHECK(buf != NULL, "map nv12 engine");
    if (!buf) {
        nvinfer_engine_close(eng);
        return;
    }
    fill_nv12(&vf, 128, 128, 128);

    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 32;
    fm->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(batch, fm);

    hits0 = nvinfer_engine_preproc_hip_hits();
    d0 = nvinfer_engine_input_tensor_d2h_count();
    CHECK(nvinfer_engine_infer_frame(eng, &vf, fm, batch) == TRUE, "infer NV12 device");
    CHECK(nvinfer_engine_preproc_hip_hits() > hits0, "HIP preprocess ran");
    CHECK(nvinfer_engine_last_input_device() == 1, "provider_run device==1");
    CHECK(nvinfer_engine_input_tensor_d2h_count() == d0, "0 D2H of input float tensor");

    /* Second frame: still no input-tensor D2H after setup. */
    hits0 = nvinfer_engine_preproc_hip_hits();
    d0 = nvinfer_engine_input_tensor_d2h_count();
    CHECK(nvinfer_engine_infer_frame(eng, &vf, fm, batch) == TRUE, "infer NV12 again");
    CHECK(nvinfer_engine_preproc_hip_hits() > hits0, "HIP preprocess second frame");
    CHECK(nvinfer_engine_last_input_device() == 1, "second frame still device");
    CHECK(nvinfer_engine_input_tensor_d2h_count() == d0, "0 D2H after setup");

    printf("nvinfer migraphx-device: hits=%d last_device=%d d2h=%llu\n",
           nvinfer_engine_preproc_hip_hits(), nvinfer_engine_last_input_device(),
           (unsigned long long)nvinfer_engine_input_tensor_d2h_count());

    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
}

/* A CUDA_DEVICE NvBufSurface must take the resident source path through HIP
 * preprocess and arrive at MIGraphX as a device tensor. */
static void test_engine_surface_device_no_d2h(void)
{
    NvBufSurfaceCreateParams params = {0};
    NvBufSurface *surf = NULL;
    NvInferEngine *eng = open_tiny();
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    uint64_t d0;
    int hits0;
    if (!eng)
        return;
    params.width = 32;
    params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(NvBufSurfaceCreate(&surf, 1, &params) == 0 && surf, "create CUDA_DEVICE NV12 surface");
    if (!surf) {
        nvinfer_engine_close(eng);
        return;
    }
    surf->numFilled = 1;
    CHECK(NvBufSurfaceMemSet(surf, 0, 0, 128) == 0, "initialize device luma");
    CHECK(NvBufSurfaceMemSet(surf, 0, 1, 128) == 0, "initialize device chroma");
    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 32;
    fm->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(batch, fm);

    nvinfer_engine_bind_surface(eng, surf, 0);
    hits0 = nvinfer_engine_preproc_hip_hits();
    d0 = nvinfer_engine_input_tensor_d2h_count();
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch) == TRUE,
          "infer from CUDA_DEVICE surface");
    CHECK(nvinfer_engine_preproc_hip_hits() > hits0, "resident HIP preprocess ran");
    CHECK(nvinfer_engine_last_input_device() == 1, "resident input passed as device tensor");
    CHECK(nvinfer_engine_input_tensor_d2h_count() == d0,
          "resident input float tensor had no D2H copy");

    nvinfer_engine_bind_surface(eng, NULL, 0);
    nvds_destroy_batch_meta(batch);
    NvBufSurfaceDestroy(surf);
    nvinfer_engine_close(eng);
}

static NvDsInferTensorMeta *frame_tensor_meta(NvDsFrameMeta *frame)
{
    for (NvDsUserMetaList *l = frame ? frame->frame_user_meta_list : NULL; l; l = l->next) {
        NvDsUserMeta *user = l->data;
        if (user && user->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
            return user->user_meta_data;
    }
    return NULL;
}

static gboolean check_primary_batch(NvInferEngine *eng, NvDsBatchMeta *batch, NvBufSurface *surf)
{
    gboolean ok = nvinfer_engine_infer_primary_batch(eng, batch, surf);
    if (!ok)
        fprintf(stderr, "batch failure stage: %s\n", nvinfer_engine_fail_reason(eng));
    return ok;
}

typedef struct {
    GMutex lock;
    GCond cond;
    guint ready;
    gboolean go;
} InferenceGate;

typedef struct {
    NvInferEngine *engine;
    NvBufSurface *surface;
    InferenceGate *gate;
    float expected;
    gboolean legacy;
} IndependentContext;

static float infer_context_value(IndependentContext *context)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->batch_id = 0;
    frame->source_frame_width = frame->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(batch, frame);
    if (context->legacy) {
        nvinfer_engine_bind_surface(context->engine, context->surface, 0);
        CHECK(nvinfer_engine_infer_frame(context->engine, NULL, frame, batch),
              "legacy context completes device inference alongside primary work");
        nvinfer_engine_bind_surface(context->engine, NULL, 0);
    }
    else {
        CHECK(check_primary_batch(context->engine, batch, context->surface),
              "independent context completes device inference");
    }
    NvDsInferTensorMeta *tensor = frame_tensor_meta(frame);
    float value = NAN;
    CHECK(tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0],
          "independent context owns its numerical output");
    if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0])
        value = ((float *)tensor->out_buf_ptrs_host[0])[0];
    nvds_destroy_batch_meta(batch);
    return value;
}

static gpointer run_independent_context(gpointer data)
{
    IndependentContext *context = data;
    g_mutex_lock(&context->gate->lock);
    context->gate->ready++;
    g_cond_broadcast(&context->gate->cond);
    while (!context->gate->go)
        g_cond_wait(&context->gate->cond, &context->gate->lock);
    g_mutex_unlock(&context->gate->lock);
    for (guint i = 0; i < 32; i++) {
        float value = infer_context_value(context);
        CHECK(isfinite(value) && fabsf(value - context->expected) < 1e-5f,
              "parallel contexts retain their own input and output values");
    }
    return NULL;
}

static void test_independent_contexts_preserve_numerical_outputs(gboolean mixed_legacy,
                                                               guint capacity)
{
    InferenceGate gate = {0};
    g_mutex_init(&gate.lock);
    g_cond_init(&gate.cond);
    IndependentContext contexts[2] = {{0}, {0}};
    gboolean ready = TRUE;
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    for (guint i = 0; i < 2; i++) {
        contexts[i].gate = &gate;
        contexts[i].legacy = mixed_legacy && i == 1;
        contexts[i].engine = open_tiny_batch(TRUE, capacity);
        CHECK(NvBufSurfaceCreate(&contexts[i].surface, 1, &params) == 0,
              "independently owned context surface");
        ready = ready && contexts[i].engine && contexts[i].surface;
        if (contexts[i].engine && contexts[i].surface) {
            gint before_capture = g_atomic_int_get(&capture_calls);
            gint before_open = g_atomic_int_get(&scope_opens);
            gint before_close = g_atomic_int_get(&scope_closes);
            CHECK(nvinfer_engine_prepare_primary(contexts[i].engine, TRUE),
                  "prepare independent device programs before worker admission");
            if (graph_requested()) {
                CHECK(g_atomic_int_get(&capture_calls) > before_capture,
                      "primary preparation actually captures before streaming");
                CHECK(g_atomic_int_get(&scope_opens) == before_open + 1 &&
                          g_atomic_int_get(&scope_closes) == before_close + 1 &&
                          !g_atomic_int_get(&scope_depth),
                      "primary preparation opens and seals one quiescent scope");
            }
            uint64_t prepared_calls = nvinfer_engine_provider_call_count();
            CHECK(nvinfer_engine_prepare_primary(contexts[i].engine, TRUE),
                  "preparation is idempotent");
            CHECK(nvinfer_engine_provider_call_count() == prepared_calls,
                  "repeated preparation performs no warm runs");
            contexts[i].surface->numFilled = 1;
            CHECK(NvBufSurfaceMemSet(contexts[i].surface, 0, 0, 30 + 60 * i) == 0,
                  "different numerical inputs per context");
            CHECK(NvBufSurfaceMemSet(contexts[i].surface, 0, 1, 128) == 0,
                  "neutral context chroma");
            contexts[i].expected = infer_context_value(&contexts[i]);
        }
    }
    if (ready) {
        gint prepared_captures = g_atomic_int_get(&capture_calls);
        gint prepared_replays = g_atomic_int_get(&replay_calls);
        gint prepared_opens = g_atomic_int_get(&scope_opens);
        CHECK(isfinite(contexts[0].expected) && isfinite(contexts[1].expected) &&
                  fabsf(contexts[0].expected - contexts[1].expected) > 1e-5f,
              "distinct single-context numerical references");
        GThread *threads[2];
        uint64_t before = nvinfer_engine_provider_call_count();
        for (guint i = 0; i < 2; i++)
            threads[i] = g_thread_new("independent-infer", run_independent_context, &contexts[i]);
        g_mutex_lock(&gate.lock);
        while (gate.ready != 2)
            g_cond_wait(&gate.cond, &gate.lock);
        gate.go = TRUE;
        g_cond_broadcast(&gate.cond);
        g_mutex_unlock(&gate.lock);
        for (guint i = 0; i < 2; i++)
            g_thread_join(threads[i]);
        CHECK(nvinfer_engine_provider_call_count() == before + 64,
              "concurrent batch accounting includes every provider call");
        CHECK(nvinfer_engine_last_input_device() == 1,
              "concurrent contexts keep device input accounting");
        CHECK(g_atomic_int_get(&capture_calls) == prepared_captures &&
                  g_atomic_int_get(&scope_opens) == prepared_opens,
              "workers never admit or create late capture");
        if (graph_requested())
            CHECK(g_atomic_int_get(&replay_calls) >= prepared_replays + 64,
                  "worker numerical inference uses prepared graphs for all calls");
    }
    for (guint i = 0; i < 2; i++) {
        if (contexts[i].surface)
            NvBufSurfaceDestroy(contexts[i].surface);
        nvinfer_engine_close(contexts[i].engine);
    }
    g_cond_clear(&gate.cond);
    g_mutex_clear(&gate.lock);
}

static void test_graph_startup_failure_seals_capture(void)
{
    if (!graph_requested()) {
        /* Not at the start of a line: CTest's "^SKIP" pattern would otherwise
         * report the whole default run as skipped. */
        printf("graph startup sealing: SKIP, needs MAINSTREAM_MIGRAPHX_GRAPH=1 "
               "(CTest nvinfer_migraphx_device_graph)\n");
        return;
    }
    NvInferEngine *engine = open_tiny_with_meta(TRUE);
    if (!engine)
        return;
    gint opens = g_atomic_int_get(&scope_opens), closes = g_atomic_int_get(&scope_closes);
    last_scope_context = NULL;
    reject_startup_runs = TRUE;
    CHECK(!nvinfer_engine_prepare_primary(engine, TRUE), "failed startup inference propagates");
    reject_startup_runs = FALSE;
    CHECK(g_atomic_int_get(&scope_opens) == opens + 1 &&
              g_atomic_int_get(&scope_closes) == closes + 1 && !g_atomic_int_get(&scope_depth),
          "failed primary warm-up still seals its startup scope");
    CHECK(last_scope_context &&
              __real_mgx_graph_capture_scope(last_scope_context, 1) == NV_PROV_ERR_BAD_ARG,
          "failed startup cannot reopen capture admission");
    CHECK(nvinfer_engine_prepare_primary(engine, TRUE),
          "ordinary preparation can retry after failure");
    CHECK(g_atomic_int_get(&scope_opens) == opens + 1,
          "preparation retry keeps capture admission sealed");
    nvinfer_engine_close(engine);
    engine = open_tiny_with_meta(TRUE);
    if (!engine)
        return;
    opens = g_atomic_int_get(&scope_opens);
    gint captures = g_atomic_int_get(&capture_calls);
    last_scope_context = NULL;
    CHECK(nvinfer_engine_prepare_primary(engine, FALSE),
          "engine created during streaming prepares through ordinary execution");
    CHECK(g_atomic_int_get(&scope_opens) == opens && g_atomic_int_get(&capture_calls) == captures,
          "dynamic preparation never admits or creates graph capture");
    CHECK(last_scope_context &&
              __real_mgx_graph_capture_scope(last_scope_context, 1) == NV_PROV_ERR_BAD_ARG,
          "dynamic preparation permanently seals capture admission");
    nvinfer_engine_close(engine);
}

#ifdef MAINSTREAM_TEST_WRAP_HIP
typedef struct {
    NvInferEngine *engine;
    NvBufSurface *surface;
    gint worker;
    gint tid;
} ParserContext;

static gpointer infer_parser_context(gpointer data)
{
    ParserContext *context = data;
    g_private_set(&parser_worker, GINT_TO_POINTER(context->worker));
    g_atomic_int_set(&context->tid, parser_thread_id());
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->batch_id = 0;
    frame->source_id = (guint)context->worker;
    frame->source_frame_width = frame->source_frame_height = 64;
    nvds_add_frame_meta_to_batch(batch, frame);
    CHECK(check_primary_batch(context->engine, batch, context->surface),
          "independent custom parser inference completes");
    CHECK(g_list_length(frame->obj_meta_list) == 1, "each parser context owns one detection");
    if (frame->obj_meta_list) {
        NvDsObjectMeta *object = frame->obj_meta_list->data;
        CHECK(object && object->class_id == (gint)NVINFER_TEST_PARSE_CLASS_ID &&
                  fabsf(object->confidence - NVINFER_TEST_PARSE_CONF) < 1e-5f &&
                  fabsf(object->rect_params.left - NVINFER_TEST_PARSE_LEFT) < 1e-5f &&
                  fabsf(object->rect_params.top - NVINFER_TEST_PARSE_TOP) < 1e-5f &&
                  fabsf(object->rect_params.width - NVINFER_TEST_PARSE_WIDTH) < 1e-5f &&
                  fabsf(object->rect_params.height - NVINFER_TEST_PARSE_HEIGHT) < 1e-5f,
              "serialized parser callbacks preserve class, confidence and coordinates");
    }
    nvds_destroy_batch_meta(batch);
    g_private_set(&parser_worker, NULL);
    return NULL;
}

static void test_output_staging_outside_parser_callback_lock(void)
{
    void *fixture = dlopen(NVINFER_TEST_PARSE_LIB, RTLD_NOW | RTLD_LOCAL);
    void (*set_hook)(void (*)(int)) = fixture ? dlsym(fixture, "NvDsInferTestBboxHook") : NULL;
    CHECK(set_hook, "load controlled bbox callback observer");
    if (!set_hook) {
        if (fixture)
            dlclose(fixture);
        return;
    }
    ParserGate gate = {0};
    g_mutex_init(&gate.lock);
    g_cond_init(&gate.cond);
    ParserContext contexts[2] = {{0}, {0}};
    gboolean ready = TRUE;
    for (guint i = 0; i < 2; i++) {
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        snprintf(cfg.onnx_file, sizeof cfg.onnx_file, "%s/tests/models/tiny_conv.onnx",
                 NVINFER_REPO_ROOT);
        g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PARSE_LIB, sizeof cfg.custom_lib_path);
        g_strlcpy(cfg.parse_bbox_func_name, NVINFER_TEST_PARSE_FUNC_NAME,
                  sizeof cfg.parse_bbox_func_name);
        cfg.network_type = 0;
        cfg.num_classes = 80;
        cfg.cluster_mode = 4;
        cfg.process_mode = 1;
        cfg.batch_size = 1;
        cfg.infer_c = 3;
        cfg.infer_h = cfg.infer_w = 64;
        cfg.net_scale = 1.f;
        contexts[i].engine = nvinfer_engine_open(&cfg);
        CHECK(contexts[i].engine && nvinfer_engine_ready(contexts[i].engine),
              "custom parser context opens a real engine");
        contexts[i].worker = (gint)i + 1;
        NvBufSurfaceCreateParams params = {0};
        params.width = params.height = 64;
        params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        params.layout = NVBUF_LAYOUT_PITCH;
        params.memType = NVBUF_MEM_CUDA_DEVICE;
        CHECK(NvBufSurfaceCreate(&contexts[i].surface, 1, &params) == 0,
              "create independent parser surface");
        ready = ready && contexts[i].engine && nvinfer_engine_ready(contexts[i].engine) &&
                contexts[i].surface;
        if (contexts[i].engine && contexts[i].surface) {
            CHECK(nvinfer_engine_prepare_primary(contexts[i].engine, TRUE),
                  "prepare parser contexts before concurrent work");
            contexts[i].surface->numFilled = 1;
            CHECK(NvBufSurfaceMemSet(contexts[i].surface, 0, 0, 30 + 60 * i) == 0 &&
                      NvBufSurfaceMemSet(contexts[i].surface, 0, 1, 128) == 0,
                  "initialize independent parser inputs");
        }
    }
    CHECK(ready, "both parser contexts are ready for the concurrent gate");
    if (ready) {
        parser_gate = &gate;
        set_hook(parser_callback_hook);
        GThread *first = g_thread_new("parser-first", infer_parser_context, &contexts[0]);
        g_mutex_lock(&gate.lock);
        gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (!gate.first_entered && g_cond_wait_until(&gate.cond, &gate.lock, deadline)) {
        }
        CHECK(gate.first_entered, "first external parser callback is held");
        g_mutex_unlock(&gate.lock);
        GThread *second = g_thread_new("parser-second", infer_parser_context, &contexts[1]);
        g_mutex_lock(&gate.lock);
        deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (!gate.second_staged && g_cond_wait_until(&gate.cond, &gate.lock, deadline)) {
        }
        CHECK(gate.second_inferred, "second context infers while another callback is held");
        CHECK(gate.second_staged, "independent output D2H finishes while another callback is held");
        /* A context that is merely slow must not pass for one that waits: keep
         * the first callback held until the second thread has stayed blocked
         * for the whole window without entering its own callback. */
        gint second_tid = g_atomic_int_get(&contexts[1].tid);
        gint64 blocked_since = 0;
        gboolean second_blocked = FALSE;
        deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (gate.entries < 2 && !second_blocked && g_get_monotonic_time() < deadline) {
            g_cond_wait_until(&gate.cond, &gate.lock, g_get_monotonic_time() + 5000);
            gint64 now = g_get_monotonic_time();
            char state = second_tid ? parser_thread_state(second_tid) : 0;
            if (state != 'S' && state != 'D')
                blocked_since = 0;
            else if (!blocked_since)
                blocked_since = now;
            else
                second_blocked = now - blocked_since >= 150000;
        }
        CHECK(gate.entries == 1, "second external callback waits for the serialized parser");
        CHECK(second_blocked, "second context blocks at the serialized callback while it waits");
        gate.release_first = TRUE;
        g_cond_broadcast(&gate.cond);
        g_mutex_unlock(&gate.lock);
        g_thread_join(first);
        g_thread_join(second);
        CHECK(gate.entries == 2 && gate.peak == 1 && gate.active == 0,
              "external parser callbacks never overlap");
        set_hook(NULL);
        parser_gate = NULL;
    }
    for (guint i = 0; i < 2; i++) {
        if (contexts[i].surface)
            NvBufSurfaceDestroy(contexts[i].surface);
        nvinfer_engine_close(contexts[i].engine);
    }
    g_cond_clear(&gate.cond);
    g_mutex_clear(&gate.lock);
    dlclose(fixture);
}
#endif


/* A timeout or EOS may leave fewer eligible samples than the fixed capacity.
 * The custom bbox parser must be given each actual frame's own output sample,
 * once per frame in frame-list order, and never the padded tail. The fixture
 * parser records the first output value of every call; a reference engine
 * without a parser gives the value each surface entry must produce. */
static void test_custom_parser_partial_primary_batches(void)
{
    void *lib = dlopen(NVINFER_TEST_SLICE_LIB, RTLD_NOW | RTLD_GLOBAL);
    void (*slice_reset)(void) = lib ? dlsym(lib, "NvDsInferTestSliceReset") : NULL;
    int (*slice_calls)(void) = lib ? dlsym(lib, "NvDsInferTestSliceCalls") : NULL;
    float (*slice_value)(int) = lib ? dlsym(lib, "NvDsInferTestSliceValue") : NULL;
    CHECK(slice_reset && slice_calls && slice_value, "slice-recording parser fixture loads");
    if (!slice_reset || !slice_calls || !slice_value)
        return;
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    snprintf(cfg.onnx_file, sizeof cfg.onnx_file, "%s/tests/models/tiny_conv.onnx",
             NVINFER_REPO_ROOT);
    cfg.network_type = 100;
    cfg.process_mode = 1;
    cfg.batch_size = 1;
    cfg.infer_c = 3;
    cfg.infer_h = cfg.infer_w = 64;
    cfg.net_scale = 1.f;
    cfg.output_tensor_meta = TRUE;
    NvInferEngine *reference = nvinfer_engine_open(&cfg);
    CHECK(reference && nvinfer_engine_ready(reference), "parser-free reference engine opens");
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_SLICE_LIB, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_func_name, "NvDsInferParseSliceTest", sizeof cfg.parse_bbox_func_name);
    cfg.network_type = 0;
    cfg.num_classes = 80;
    cfg.cluster_mode = 4;
    cfg.batch_size = 4;
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "custom parser real engine opens");
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 64;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surf = NULL;
    CHECK(NvBufSurfaceCreate(&surf, 4, &params) == 0 && surf, "partial parser device batch");
    if (!eng || !reference || !surf) {
        if (surf)
            NvBufSurfaceDestroy(surf);
        nvinfer_engine_close(eng);
        nvinfer_engine_close(reference);
        return;
    }
    surf->numFilled = 4;
    float expected[4] = {NAN, NAN, NAN, NAN};
    for (guint i = 0; i < 4; i++) {
        CHECK(NvBufSurfaceMemSet(surf, i, 0, 20 + i * 50) == 0, "distinct luma samples");
        CHECK(NvBufSurfaceMemSet(surf, i, 1, 128) == 0, "neutral chroma");
        NvDsBatchMeta *single = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(single);
        frame->batch_id = i;
        frame->source_frame_width = frame->source_frame_height = 64;
        nvds_add_frame_meta_to_batch(single, frame);
        nvinfer_engine_bind_surface(reference, surf, i);
        CHECK(nvinfer_engine_infer_frame(reference, NULL, frame, single) == TRUE,
              "independent single-frame reference inference");
        nvinfer_engine_bind_surface(reference, NULL, 0);
        NvDsInferTensorMeta *tensor = frame_tensor_meta(frame);
        if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0])
            expected[i] = ((float *)tensor->out_buf_ptrs_host[0])[0];
        CHECK(isfinite(expected[i]), "finite single-frame reference output");
        nvds_destroy_batch_meta(single);
    }
    for (guint i = 0; i < 4; i++)
        for (guint j = i + 1; j < 4; j++)
            CHECK(fabsf(expected[i] - expected[j]) > 1e-3f,
                  "surface entries produce distinguishable outputs");
    /* Surface entry used by each frame, in frame-list order. Entries differ
     * from the frame's position so a slice taken by entry index, by a stale
     * position, or from the padded tail yields another entry's value. */
    static const guint entries[][4] = {{3, 2, 1, 0}, {3, 1}, {2}, {0, 1, 2, 3}, {1}};
    static const guint sizes[] = {4, 2, 1, 4, 1};
    for (guint s = 0; s < G_N_ELEMENTS(sizes); s++) {
        guint n = sizes[s];
        NvDsBatchMeta *batch = nvds_create_batch_meta(4);
        for (guint i = 0; i < n; i++) {
            NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
            frame->batch_id = entries[s][i];
            frame->source_id = 20 + i;
            frame->source_frame_width = frame->source_frame_height = 64;
            nvds_add_frame_meta_to_batch(batch, frame);
        }
        slice_reset();
        uint64_t before = nvinfer_engine_provider_call_count();
        CHECK(check_primary_batch(eng, batch, surf),
              "custom parser accepts full and partial batches");
        CHECK(nvinfer_engine_provider_call_count() == before + 1,
              "one provider call for every nonempty partial batch");
        CHECK(g_list_length(batch->frame_meta_list) == n, "no metadata for padded samples");
        CHECK(slice_calls() == (int)n, "parser runs once per actual frame, never for padding");
        guint position = 0;
        for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next, position++) {
            NvDsFrameMeta *frame = l->data;
            float want = expected[frame->batch_id];
            CHECK(fabsf(slice_value((int)position) - want) <= 1e-5f,
                  "parser is given the output sample of its own frame");
            CHECK(g_list_length(frame->obj_meta_list) == 1,
                  "one parsed detection per actual frame");
            if (frame->obj_meta_list) {
                NvDsObjectMeta *object = frame->obj_meta_list->data;
                CHECK(object->class_id == 7 && fabsf(object->confidence - 0.91f) < 0.001f,
                      "partial sample preserves parser class and confidence");
            }
            NvDsInferTensorMeta *tensor = frame_tensor_meta(frame);
            CHECK(tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0],
                  "partial sample owns output tensor metadata");
            if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0])
                CHECK(fabsf(((float *)tensor->out_buf_ptrs_host[0])[0] - want) <= 1e-5f,
                      "tensor metadata holds the output sample of its own frame");
        }
        nvds_destroy_batch_meta(batch);
    }
    NvBufSurfaceDestroy(surf);
    nvinfer_engine_close(eng);
    nvinfer_engine_close(reference);
}

/* A buffer the batched path cannot take is not an error: the caller is told
 * before any work starts, a refusal never reports an older call's reason, and
 * per-frame inference still completes every frame. */
static void test_batch_that_does_not_fit_is_not_overlapped(void)
{
    NvInferEngine *eng = open_tiny_batch(TRUE, 2);
    if (!eng)
        return;
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surf = NULL;
    CHECK(NvBufSurfaceCreate(&surf, 4, &params) == 0 && surf, "four-entry device surface");
    if (!surf) {
        nvinfer_engine_close(eng);
        return;
    }
    surf->numFilled = 4;
    for (guint i = 0; i < 4; i++) {
        CHECK(NvBufSurfaceMemSet(surf, i, 0, 40 + 20 * i) == 0, "initialize luma");
        CHECK(NvBufSurfaceMemSet(surf, i, 1, 128) == 0, "initialize chroma");
    }
    NvDsBatchMeta *fits = nvds_create_batch_meta(4);
    NvDsBatchMeta *oversized = nvds_create_batch_meta(4);
    NvDsBatchMeta *empty = nvds_create_batch_meta(4);
    NvDsBatchMeta *unfilled = nvds_create_batch_meta(4);
    for (guint i = 0; i < 4; i++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(oversized);
        frame->batch_id = i;
        frame->source_frame_width = frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(oversized, frame);
        if (i < 2) {
            frame = nvds_acquire_frame_meta_from_pool(fits);
            frame->batch_id = i;
            frame->source_frame_width = frame->source_frame_height = 32;
            nvds_add_frame_meta_to_batch(fits, frame);
        }
    }
    NvDsFrameMeta *outside = nvds_acquire_frame_meta_from_pool(unfilled);
    outside->batch_id = 4;
    outside->source_frame_width = outside->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(unfilled, outside);

    CHECK(nvinfer_engine_primary_batch_eligible(eng, fits, surf), "fitting batch is eligible");
    CHECK(!nvinfer_engine_primary_batch_eligible(eng, oversized, surf),
          "more frames than batch-size is not eligible");
    CHECK(!nvinfer_engine_primary_batch_eligible(eng, empty, surf),
          "empty frame list is not eligible");
    CHECK(!nvinfer_engine_primary_batch_eligible(eng, unfilled, surf),
          "frame outside the filled surface entries is not eligible");
    CHECK(!nvinfer_engine_primary_batch_eligible(eng, fits, NULL), "no surface is not eligible");

    /* Not overlapping a buffer is not the same as refusing it: the synchronous
     * path refuses an invalid selection and chunks an oversized one. */
    uint64_t before = nvinfer_engine_provider_call_count();
    nvinfer_engine_set_fail_reason(eng, "reason of an earlier call");
    CHECK(nvinfer_engine_process_primary_batch(eng, unfilled, surf) == NVINFER_PRIMARY_FAILED,
          "frame outside the filled surface entries is refused by the batched path");
    CHECK(nvinfer_engine_provider_call_count() == before, "refusal runs no provider call");
    CHECK(strcmp(nvinfer_engine_fail_reason(eng), "reason of an earlier call") != 0,
          "refusal does not report a stale failure reason");
    CHECK(frame_tensor_meta(outside) == NULL, "refusal attaches no output");

    before = nvinfer_engine_provider_call_count();
    CHECK(nvinfer_engine_process_primary_batch(eng, oversized, surf) == NVINFER_PRIMARY_SUCCEEDED,
          "oversized batch runs on the synchronous batched path");
    CHECK(nvinfer_engine_provider_call_count() == before + 2,
          "four frames run as two chunks of the batch-size-2 program");
    for (NvDsFrameMetaList *l = oversized->frame_meta_list; l; l = l->next)
        CHECK(frame_tensor_meta((NvDsFrameMeta *)l->data) != NULL,
              "every frame of the oversized batch gets its output");
    nvinfer_engine_bind_surface(eng, NULL, 0);
    nvinfer_engine_set_fail_reason(eng, "reason of an earlier call");
    CHECK(check_primary_batch(eng, fits, surf), "fitting batch still runs batched");
    CHECK(nvinfer_engine_fail_reason(eng)[0] == '\0', "success leaves no failure reason");

    nvds_destroy_batch_meta(unfilled);
    nvds_destroy_batch_meta(empty);
    nvds_destroy_batch_meta(oversized);
    nvds_destroy_batch_meta(fits);
    NvBufSurfaceDestroy(surf);
    nvinfer_engine_close(eng);
}

static void test_primary_batch_single_provider_run(void)
{
    NvBufSurfaceCreateParams params = {0};
    NvBufSurface *surf = NULL;
    NvInferEngine *eng = NULL;
    params.width = 32;
    params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(NvBufSurfaceCreate(&surf, 2, &params) == 0 && surf, "create two-frame device batch");
    if (!surf) {
        nvinfer_engine_close(eng);
        return;
    }
    eng = open_tiny_with_meta(TRUE);
    if (!eng) {
        NvBufSurfaceDestroy(surf);
        return;
    }
    surf->numFilled = 2;
    for (guint i = 0; i < 2; i++) {
        CHECK(NvBufSurfaceMemSet(surf, i, 0, 10 + 10 * i) == 0, "initialize batch luma");
        CHECK(NvBufSurfaceMemSet(surf, i, 1, 128) == 0, "initialize batch chroma");
    }
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    for (guint i = 0; i < 2; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->batch_id = i;
        fm->source_frame_width = 32;
        fm->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(batch, fm);
    }
    float expected[2] = {0.f, 0.f};
    NvInferEngine *reference = open_tiny_batch(TRUE, 1);
    CHECK(reference != NULL, "independent batch-one reference engine");
    for (guint i = 0; reference && i < 2; i++) {
        NvDsBatchMeta *single = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(single);
        frame->batch_id = i;
        frame->source_frame_width = 32;
        frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(single, frame);
        nvinfer_engine_bind_surface(reference, surf, i);
        CHECK(nvinfer_engine_infer_frame(reference, NULL, frame, single) == TRUE,
              "independent single-frame inference");
        nvinfer_engine_bind_surface(reference, NULL, 0);
        NvDsInferTensorMeta *tensor = frame_tensor_meta(frame);
        CHECK(tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0],
              "independent single-frame output");
        if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0])
            expected[i] = ((float *)tensor->out_buf_ptrs_host[0])[0];
        nvds_destroy_batch_meta(single);
    }

    nvinfer_engine_close(reference);
    uint64_t calls = nvinfer_engine_provider_call_count();
    CHECK(check_primary_batch(eng, batch, surf) == TRUE, "primary device batch inference");
    CHECK(nvinfer_engine_provider_call_count() == calls + 1,
          "two eligible frames cause one provider call");
    CHECK(nvinfer_engine_last_provider_batch() == 2, "provider receives actual batch two");
    float *values[2] = {NULL, NULL};
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        NvDsInferTensorMeta *tensor = frame_tensor_meta(fm);
        CHECK(tensor != NULL, "per-sample output tensor metadata");
        if (tensor && tensor->num_output_layers > 0) {
            values[fm->batch_id] = tensor->out_buf_ptrs_host[0];
            CHECK(values[fm->batch_id] != NULL, "host output copy for sample");
            NvDsInferLayerInfo *layer = &tensor->output_layers_info[0];
            CHECK(layer->inferDims.numDims == 3 && layer->inferDims.d[0] == 4 &&
                      layer->inferDims.d[1] == 8 && layer->inferDims.d[2] == 8,
                  "per-sample metadata drops the batch dimension");
        }
    }
    if (values[0] && values[1]) {
        CHECK(isfinite(values[0][0]) && isfinite(values[1][0]), "finite per-sample outputs");
        CHECK(fabsf(values[0][0] - expected[0]) <= 1e-5f &&
                  fabsf(values[1][0] - expected[1]) <= 1e-5f,
              "batched outputs match independent single-frame results");
    }
    nvds_destroy_batch_meta(batch);

    batch = nvds_create_batch_meta(2);
    for (guint i = 0; i < 2; i++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = 1 - i;
        frame->source_frame_width = 32;
        frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(batch, frame);
    }
    CHECK(check_primary_batch(eng, batch, surf) == TRUE, "reversed frame-list inference");
    CHECK(nvinfer_engine_provider_call_count() == calls + 2, "reversed frame list executes once");
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        NvDsInferTensorMeta *tensor = frame_tensor_meta(frame);
        CHECK(tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0],
              "reversed frame output copy");
        if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0])
            CHECK(fabsf(((float *)tensor->out_buf_ptrs_host[0])[0] - expected[frame->batch_id]) <=
                      1e-5f,
                  "reversed frame list preserves tensor-slot mapping");
    }
    nvds_destroy_batch_meta(batch);

    batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->batch_id = 0;
    fm->source_frame_width = 32;
    fm->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(batch, fm);
    CHECK(check_primary_batch(eng, batch, surf) == TRUE, "partial batch inference");
    CHECK(nvinfer_engine_provider_call_count() == calls + 3, "partial batch executes once");
    CHECK(nvinfer_engine_last_provider_batch() == 1, "provider receives actual partial batch");
    nvds_destroy_batch_meta(batch);
    NvBufSurfaceDestroy(surf);
    nvinfer_engine_close(eng);
}

static void capture_single_sample_references(NvInferEngine *reference, NvBufSurface *surface,
                                              float expected[16])
{
    for (guint i = 0; i < 16; i++) {
        expected[i] = NAN;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = i;
        frame->source_frame_width = frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(batch, frame);
        nvinfer_engine_bind_surface(reference, surface, i);
        CHECK(nvinfer_engine_infer_frame(reference, NULL, frame, batch),
              "independent single-sample chunk reference");
        NvDsInferTensorMeta *tensor = frame_tensor_meta(frame);
        CHECK(tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0],
              "reference owns numerical output");
        if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0])
            expected[i] = ((float *)tensor->out_buf_ptrs_host[0])[0];
        nvds_destroy_batch_meta(batch);
    }
    nvinfer_engine_bind_surface(reference, NULL, 0);
}

/* The mapping and retention checks compare one float per frame, so they only
 * discriminate while every frame has its own reference value. */
static void check_references_distinct(const float values[16], const char *msg)
{
    for (guint i = 0; i < 16; i++)
        for (guint j = i + 1; j < 16; j++)
            CHECK(isfinite(values[i]) && isfinite(values[j]) &&
                      fabsf(values[i] - values[j]) > 1e-4f,
                  msg);
}

static void check_chunk_tensor_values(NvDsBatchMeta *batch, const float expected[16],
                                      int (*copy)(void *, const void *, size_t, int))
{
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        CHECK(frame && frame->batch_id < 16, "chunk preserves valid surface association");
        if (!frame || frame->batch_id >= 16)
            continue;
        CHECK(frame->source_id == 100 + 5 * frame->batch_id,
              "source IDs remain independent of tensor slots");
        guint count = 0;
        for (NvDsUserMetaList *u = frame->frame_user_meta_list; u; u = u->next) {
            NvDsUserMeta *meta = u->data;
            if (meta && meta->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
                count++;
        }
        CHECK(count == 1, "exactly one tensor meta per actual frame");
        NvDsInferTensorMeta *tensor = frame_tensor_meta(frame);
        CHECK(tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0],
              "chunk frame owns host tensor output");
        if (!tensor || !tensor->out_buf_ptrs_host || !tensor->out_buf_ptrs_host[0])
            continue;
        float value = ((float *)tensor->out_buf_ptrs_host[0])[0];
        CHECK(isfinite(value) && fabsf(value - expected[frame->batch_id]) < 1e-5f,
              "chunk value matches independent frame reference");
        if (tensor->out_buf_ptrs_dev && tensor->out_buf_ptrs_dev[0]) {
            float device_value = NAN;
            CHECK(copy &&
                      copy(&device_value, tensor->out_buf_ptrs_dev[0], sizeof device_value, 2) == 0,
                  "read retained device tensor metadata");
            CHECK(isfinite(device_value) && fabsf(device_value - value) < 1e-5f,
                  "device metadata survives later chunks and runs");
        }
    }
}

static void test_large_config_chunks_at_safe_capacity(void)
{
    NvInferEngine *eng = open_tiny_batch(TRUE, 16);
    NvInferEngine *reference = open_tiny_batch(TRUE, 1);
    if (!eng || !reference) {
        nvinfer_engine_close(eng);
        nvinfer_engine_close(reference);
        return;
    }
    CHECK(nvinfer_engine_prepare_primary(eng, TRUE), "prepare conservative capacity-four program");
    void *hip = dlopen("libamdhip64.so", RTLD_NOW | RTLD_LOCAL);
    int (*copy)(void *, const void *, size_t, int) = hip ? dlsym(hip, "hipMemcpy") : NULL;
    CHECK(copy, "HIP tensor metadata readback");
    NvBufSurfaceCreateParams params = {0};
    params.width = 32;
    params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surf = NULL;
    CHECK(NvBufSurfaceCreate(&surf, 16, &params) == 0 && surf,
          "create sixteen-sample device input");
    if (surf) {
        surf->numFilled = 16;
        for (guint i = 0; i < 16; i++) {
            CHECK(NvBufSurfaceMemSet(surf, i, 0, 20 + 7 * i) == 0, "distinct chunk input luma");
            CHECK(NvBufSurfaceMemSet(surf, i, 1, 128) == 0, "neutral chunk input chroma");
        }
        float expected[16], retained_expected[16];
        capture_single_sample_references(reference, surf, expected);
        check_references_distinct(expected, "every frame has a distinct reference output");
        memcpy(retained_expected, expected, sizeof expected);
        NvDsBatchMeta *retained = NULL;
        const guint sizes[] = {16, 13, 5, 1, 0};
        for (guint s = 0; s < G_N_ELEMENTS(sizes); s++) {
            guint n = sizes[s];
            NvDsBatchMeta *batch = nvds_create_batch_meta(16);
            for (guint i = 0; i < n; i++) {
                NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
                frame->batch_id = 15 - i;
                frame->source_id = 100 + 5 * frame->batch_id;
                frame->source_frame_width = frame->source_frame_height = 32;
                nvds_add_frame_meta_to_batch(batch, frame);
            }
            /* batch-size=16 asks for sixteen frames per batch; capacity four is
             * how they run. Up to the configured batch-size a buffer is a
             * candidate for the overlap slots, which chunk it the same way. */
            if (n)
                CHECK(nvinfer_engine_primary_batch_eligible(eng, batch, surf),
                      "a batch within the configured batch-size is eligible above capacity");
            uint64_t before = nvinfer_engine_provider_call_count();
            gboolean ok = check_primary_batch(eng, batch, surf);
            CHECK(ok, "full, partial, reordered, and empty batches accept chunking");
            CHECK(nvinfer_engine_provider_call_count() == before + (n + 3) / 4,
                  "one provider call per nonempty capacity-four chunk");
            if (!ok) {
                nvds_destroy_batch_meta(batch);
                break;
            }
            CHECK(g_list_length(batch->frame_meta_list) == n, "no metadata for padded samples");
            check_chunk_tensor_values(batch, expected, copy);
            if (s == 0) {
                retained = batch;
                for (guint i = 0; i < 16; i++)
                    CHECK(NvBufSurfaceMemSet(surf, i, 0, 200 - 3 * i) == 0,
                          "change inputs before reusing chunk scratch");
                capture_single_sample_references(reference, surf, expected);
                check_references_distinct(expected,
                                          "every changed frame has a distinct reference output");
                for (guint i = 0; i < 16; i++)
                    CHECK(fabsf(expected[i] - retained_expected[i]) > 1e-4f,
                          "changed inputs change every frame's reference output");
            }
            else
                nvds_destroy_batch_meta(batch);
            if (retained)
                check_chunk_tensor_values(retained, retained_expected, copy);
        }
        if (retained)
            nvds_destroy_batch_meta(retained);

        NvDsBatchMeta *invalid = nvds_create_batch_meta(16);
        for (guint i = 0; i < 16; i++) {
            NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(invalid);
            frame->batch_id = i == 15 ? surf->numFilled : i;
            nvds_add_frame_meta_to_batch(invalid, frame);
        }
        uint64_t before = nvinfer_engine_provider_call_count();
        CHECK(nvinfer_engine_process_primary_batch(eng, invalid, surf) == NVINFER_PRIMARY_FAILED,
              "invalid final surface index is an execution error");
        CHECK(nvinfer_engine_provider_call_count() == before,
              "validate the entire selection before executing an earlier chunk");
        for (NvDsFrameMetaList *l = invalid->frame_meta_list; l; l = l->next)
            CHECK(frame_tensor_meta(l->data) == NULL, "invalid selection attaches no output");
        nvds_destroy_batch_meta(invalid);

        NvDsBatchMeta *failing = nvds_create_batch_meta(8);
        for (guint i = 0; i < 8; i++) {
            NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(failing);
            frame->batch_id = i;
            nvds_add_frame_meta_to_batch(failing, frame);
        }
        NvBufSurfaceColorFormat saved_format = surf->surfaceList[4].colorFormat;
        surf->surfaceList[4].colorFormat = NVBUF_COLOR_FORMAT_INVALID;
        before = nvinfer_engine_provider_call_count();
        CHECK(nvinfer_engine_process_primary_batch(eng, failing, surf) == NVINFER_PRIMARY_FAILED,
              "a later chunk failure must not permit legacy retry");
        CHECK(nvinfer_engine_provider_call_count() == before + 1,
              "stop at the failed chunk without executing remaining samples");
        for (NvDsFrameMetaList *l = failing->frame_meta_list; l; l = l->next) {
            NvDsFrameMeta *frame = l->data;
            CHECK((frame_tensor_meta(frame) != NULL) == (frame->batch_id < 4),
                  "only successfully completed chunk frames own output metadata");
        }
        surf->surfaceList[4].colorFormat = saved_format;
        nvds_destroy_batch_meta(failing);

        /* The other side of the retry rule: a failure in the first chunk,
         * before any frame owns metadata, leaves the buffer untouched and
         * lets the caller run the per-frame path instead. Surface 1 fails
         * after surface 0 has already been mapped and preprocessed. */
        NvDsBatchMeta *retried = nvds_create_batch_meta(8);
        for (guint i = 0; i < 8; i++) {
            NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(retried);
            frame->batch_id = i;
            frame->source_id = 100 + 5 * i;
            frame->source_frame_width = frame->source_frame_height = 32;
            nvds_add_frame_meta_to_batch(retried, frame);
        }
        saved_format = surf->surfaceList[1].colorFormat;
        surf->surfaceList[1].colorFormat = NVBUF_COLOR_FORMAT_INVALID;
        before = nvinfer_engine_provider_call_count();
        CHECK(nvinfer_engine_process_primary_batch(eng, retried, surf) ==
                  NVINFER_PRIMARY_UNSUPPORTED,
              "a first-chunk failure before any metadata permits legacy retry");
        CHECK(nvinfer_engine_provider_call_count() == before,
              "a failed first chunk executes no provider call");
        for (NvDsFrameMetaList *l = retried->frame_meta_list; l; l = l->next) {
            NvDsFrameMeta *frame = l->data;
            CHECK(frame_tensor_meta(frame) == NULL && frame->obj_meta_list == NULL,
                  "a retryable failure leaves every frame without metadata");
        }
        surf->surfaceList[1].colorFormat = saved_format;
        /* The legacy path the caller retries through works on the same
         * capacity-four engine and attaches each frame's output once. */
        for (NvDsFrameMetaList *l = retried->frame_meta_list; l; l = l->next) {
            NvDsFrameMeta *frame = l->data;
            nvinfer_engine_bind_surface(eng, surf, frame->batch_id);
            CHECK(nvinfer_engine_infer_frame(eng, NULL, frame, retried) == TRUE,
                  "legacy per-frame inference after a retryable primary failure");
            guint count = 0;
            for (NvDsUserMetaList *u = frame->frame_user_meta_list; u; u = u->next) {
                NvDsUserMeta *meta = u->data;
                if (meta && meta->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
                    count++;
            }
            CHECK(count == 1, "legacy retry attaches exactly one tensor meta per frame");
        }
        nvinfer_engine_bind_surface(eng, NULL, 0);
        nvds_destroy_batch_meta(retried);
        /* Nothing from the abandoned chunk (mapped surfaces, bound surface,
         * scratch input) may disturb the next chunked run. */
        NvDsBatchMeta *after = nvds_create_batch_meta(8);
        for (guint i = 0; i < 8; i++) {
            NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(after);
            frame->batch_id = 7 - i;
            frame->source_id = 100 + 5 * frame->batch_id;
            frame->source_frame_width = frame->source_frame_height = 32;
            nvds_add_frame_meta_to_batch(after, frame);
        }
        before = nvinfer_engine_provider_call_count();
        CHECK(check_primary_batch(eng, after, surf), "chunked inference after a retried buffer");
        CHECK(nvinfer_engine_provider_call_count() == before + 2,
              "two capacity-four chunks after a retried buffer");
        check_chunk_tensor_values(after, expected, copy);
        nvds_destroy_batch_meta(after);
        NvBufSurfaceDestroy(surf);
    }
    nvinfer_engine_close(eng);
    nvinfer_engine_close(reference);
    if (hip)
        dlclose(hip);
}

/* Host tensors still compile/run (offload_copy=1 fallback) via public provider.h. */
static void test_provider_host_fallback(const char *onnx)
{
    ProviderConfig cfg;
    ProviderCtx *ctx = NULL;
    ProviderProgram *prog = NULL;
    ProviderTensor in[2];
    ProviderTensor *outs = NULL;
    int32_t n_out = 0;
    int64_t sh[4] = {1, 3, 8, 8};
    float host[2 * 3 * 8 * 8];
    memset(&cfg, 0, sizeof cfg);
    memset(host, 0, sizeof host);
    cfg.model_path = onnx;
    cfg.precision = NV_PROV_FP32;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK && ctx, "host create");
    CHECK(provider_program_get(ctx, sh, 4, 1, &prog) == NV_PROV_OK && prog, "host program_get");
    memset(in, 0, sizeof in);
    in[0].name = "A";
    in[0].ptr = host;
    in[0].shape = sh;
    in[0].shape_len = 4;
    in[0].device = 0;
    in[1] = in[0];
    in[1].name = "B";
    in[1].ptr = host + 3 * 8 * 8;
    CHECK(provider_run(ctx, prog, in, 2, &outs, &n_out) == NV_PROV_OK, "host provider_run");
    CHECK(outs && n_out > 0 && outs[0].ptr, "host outputs");
    (void)provider_outputs_release(ctx, outs);
    (void)provider_destroy(ctx);
}

/* The provider contract permits a HIP input view with fixed-batch padding.
 * Exercise the public ABI and verify the compiled Add model's output, so a
 * successful return with an uninitialized padded tail cannot pass. */
static void test_provider_device_fixed_batch(const char *onnx)
{
    void *hip = dlopen("libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
    int (*hip_malloc)(void **, size_t) = hip ? dlsym(hip, "hipMalloc") : NULL;
    int (*hip_free)(void *) = hip ? dlsym(hip, "hipFree") : NULL;
    int (*hip_copy)(void *, const void *, size_t, int) = hip ? dlsym(hip, "hipMemcpy") : NULL;
    ProviderConfig cfg = {0};
    ProviderCtx *ctx = NULL;
    ProviderProgram *prog = NULL;
    ProviderTensor inputs[2] = {0};
    ProviderTensor *outputs = NULL;
    int32_t n_out = 0;
    int64_t shape[4] = {1, 3, 8, 8};
    float a[384], b[384], result[384];
    void *da = NULL, *db = NULL;
    if (!hip_malloc || !hip_free || !hip_copy) {
        CHECK(0, "HIP runtime functions for device tensor test");
        goto done;
    }
    for (size_t i = 0; i < 384; i++) {
        a[i] = 1.f;
        b[i] = 2.f;
    }
    CHECK(hip_malloc(&da, sizeof a) == 0 && da, "allocate device A");
    CHECK(hip_malloc(&db, sizeof b) == 0 && db, "allocate device B");
    if (!da || !db)
        goto done;
    CHECK(hip_copy(da, a, sizeof a, 1) == 0, "copy A to device");
    CHECK(hip_copy(db, b, sizeof b, 1) == 0, "copy B to device");

    cfg.model_path = onnx;
    cfg.precision = NV_PROV_FP32;
    cfg.batch_mode = 1;
    cfg.batch_fixed = 2;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK && ctx,
          "device fixed-batch provider create");
    if (!ctx)
        goto done;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK && prog,
          "device fixed-batch program");
    if (!prog)
        goto done;
    inputs[0] =
        (ProviderTensor){.name = "A", .ptr = da, .shape = shape, .shape_len = 4, .device = 1};
    inputs[1] =
        (ProviderTensor){.name = "B", .ptr = db, .shape = shape, .shape_len = 4, .device = 1};
    ProviderStatus status = provider_run(ctx, prog, inputs, 2, &outputs, &n_out);
    if (status != NV_PROV_OK)
        fprintf(stderr, "device fixed-batch run: %s\n", provider_error_string(ctx));
    CHECK(status == NV_PROV_OK, "device fixed-batch run");
    if (status != NV_PROV_OK)
        goto done;
    CHECK(n_out == 1 && outputs && outputs[0].ptr && outputs[0].device, "device output tensor");
    CHECK(outputs[0].shape && outputs[0].shape_len == 4 && outputs[0].shape[0] == 2,
          "padded output batch shape");
    if (n_out == 1 && outputs && outputs[0].ptr && outputs[0].device) {
        int copied = hip_copy(result, outputs[0].ptr, sizeof result, 2) == 0;
        CHECK(copied, "copy device output for numerical check");
        if (copied) {
            for (size_t i = 0; i < 384; i++) {
                float want = i < 192 ? 3.f : 0.f;
                if (!isfinite(result[i]) || result[i] != want) {
                    CHECK(0, "device Add result and zero padded tail");
                    break;
                }
            }
        }
    }

    int64_t full_shape[4] = {2, 3, 8, 8};
    inputs[0].shape = full_shape;
    inputs[1].shape = full_shape;
    CHECK(provider_run(ctx, prog, inputs, 2, &outputs, &n_out) == NV_PROV_OK,
          "provider full-batch Add run");
    if (outputs && n_out > 0 && outputs[0].ptr && outputs[0].device) {
        CHECK(hip_copy(result, outputs[0].ptr, sizeof result, 2) == 0,
              "copy full-batch Add output");
        for (size_t i = 0; i < 384; i++) {
            if (result[i] != 3.f) {
                CHECK(0, "full-batch Add output value");
                break;
            }
        }
    }
done:
    if (outputs && ctx)
        (void)provider_outputs_release(ctx, outputs);
    if (ctx)
        (void)provider_destroy(ctx);
    if (da && hip_free)
        (void)hip_free(da);
    if (db && hip_free)
        (void)hip_free(db);
    if (hip)
        dlclose(hip);
}

/*
 * Element-level overlap contract, through the real nvinfer element and its
 * pads: buffers leave in input order with their own complete metadata; a
 * finished buffer leaves without further input; a buffer the batched path
 * cannot take is inferred per frame instead of failing the stream; serialized
 * events and flushes keep their place; every buffer is released exactly once.
 * Buffers taken by an overlap slot arrive downstream on the publisher thread,
 * all others on the pushing thread, which is how the tests tell the paths apart.
 */
#define RIG_MAX_BUFFERS 16
#define RIG_MAX_FRAMES 8

typedef struct {
    GMutex lock;
    GCond cond;
    GstElement *element;
    GstPad *src;
    GstPad *sink;
    GstBus *bus;
    GThread *pusher;
    guint n_buffers;
    guint64 pts[RIG_MAX_BUFFERS];
    gboolean discont[RIG_MAX_BUFFERS];
    gboolean off_thread[RIG_MAX_BUFFERS];
    guint frames[RIG_MAX_BUFFERS];
    gboolean has_value[RIG_MAX_BUFFERS][RIG_MAX_FRAMES];
    float value[RIG_MAX_BUFFERS][RIG_MAX_FRAMES];
    gboolean eos;
    guint buffers_at_eos;
} ElementRig;

static gint g_rig_surfaces_created;
static gint g_rig_surfaces_destroyed;

static void rig_destroy_surface(gpointer data)
{
    NvBufSurfaceDestroy(data);
    g_atomic_int_inc(&g_rig_surfaces_destroyed);
}

static GstFlowReturn rig_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)parent;
    ElementRig *rig = gst_pad_get_element_private(pad);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    g_mutex_lock(&rig->lock);
    guint index = rig->n_buffers;
    if (index < RIG_MAX_BUFFERS) {
        rig->pts[index] = GST_BUFFER_PTS(buf);
        rig->discont[index] = GST_BUFFER_IS_DISCONT(buf);
        rig->off_thread[index] = g_thread_self() != rig->pusher;
        guint frame_index = 0;
        for (NvDsFrameMetaList *l = batch ? batch->frame_meta_list : NULL;
             l && frame_index < RIG_MAX_FRAMES; l = l->next, frame_index++) {
            NvDsInferTensorMeta *tensor = frame_tensor_meta(l->data);
            if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0]) {
                rig->has_value[index][frame_index] = TRUE;
                rig->value[index][frame_index] = ((float *)tensor->out_buf_ptrs_host[0])[0];
            }
        }
        rig->frames[index] = batch ? g_list_length(batch->frame_meta_list) : 0;
    }
    rig->n_buffers++;
    g_cond_broadcast(&rig->cond);
    g_mutex_unlock(&rig->lock);
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

static gboolean rig_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)parent;
    ElementRig *rig = gst_pad_get_element_private(pad);
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
        g_mutex_lock(&rig->lock);
        rig->eos = TRUE;
        rig->buffers_at_eos = rig->n_buffers;
        g_mutex_unlock(&rig->lock);
    }
    gst_event_unref(event);
    return TRUE;
}

static void rig_push_segment(ElementRig *rig)
{
    GstSegment segment;
    gst_segment_init(&segment, GST_FORMAT_TIME);
    CHECK(gst_pad_push_event(rig->src, gst_event_new_segment(&segment)), "segment accepted");
}

static gboolean rig_start(ElementRig *rig, guint batch_size, guint interval)
{
    memset(rig, 0, sizeof *rig);
    g_mutex_init(&rig->lock);
    g_cond_init(&rig->cond);
    rig->pusher = g_thread_self();
    char dir[] = "/tmp/nvinfer-overlap-XXXXXX";
    char path[256];
    CHECK(mkdtemp(dir) != NULL, "temporary config directory");
    snprintf(path, sizeof path, "%s/overlap.txt", dir);
    FILE *file = fopen(path, "w");
    CHECK(file != NULL, "write element config");
    if (!file)
        return FALSE;
    fprintf(file,
            "[property]\n"
            "gpu-id=0\n"
            "onnx-file=%s/tests/models/tiny_conv.onnx\n"
            "batch-size=%u\n"
            "network-mode=0\n"
            "network-type=100\n"
            "process-mode=1\n"
            "infer-dims=3;8;8\n"
            "net-scale-factor=1\n"
            "gie-unique-id=1\n"
            "output-tensor-meta=1\n"
            "interval=%u\n",
            NVINFER_REPO_ROOT, batch_size, interval);
    fclose(file);
    rig->element = gst_element_factory_make("nvinfer", NULL);
    CHECK(rig->element != NULL, "nvinfer element");
    if (!rig->element)
        return FALSE;
    g_object_set(rig->element, "config-file-path", path, NULL);
    rig->bus = gst_bus_new();
    gst_element_set_bus(rig->element, rig->bus);
    rig->src = gst_pad_new("upstream", GST_PAD_SRC);
    rig->sink = gst_pad_new("downstream", GST_PAD_SINK);
    gst_pad_set_element_private(rig->sink, rig);
    gst_pad_set_chain_function(rig->sink, rig_chain);
    gst_pad_set_event_function(rig->sink, rig_sink_event);
    GstPad *element_sink = gst_element_get_static_pad(rig->element, "sink");
    GstPad *element_src = gst_element_get_static_pad(rig->element, "src");
    CHECK(gst_pad_link(rig->src, element_sink) == GST_PAD_LINK_OK, "link upstream");
    CHECK(gst_pad_link(element_src, rig->sink) == GST_PAD_LINK_OK, "link downstream");
    gst_object_unref(element_sink);
    gst_object_unref(element_src);
    gst_pad_set_active(rig->sink, TRUE);
    gst_pad_set_active(rig->src, TRUE);
    CHECK(gst_element_set_state(rig->element, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "element reaches PLAYING");
    CHECK(gst_pad_push_event(rig->src, gst_event_new_stream_start("overlap-test")),
          "stream-start accepted");
    GstCaps *caps =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT, 32,
                            "height", G_TYPE_INT, 32, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    CHECK(gst_pad_push_event(rig->src, gst_event_new_caps(caps)), "caps accepted");
    gst_caps_unref(caps);
    rig_push_segment(rig);
    return TRUE;
}

/* One device surface per buffer with `frames` filled entries; entry i has
 * luma `luma + 10 * i`. `frames` 0 gives a batch with an empty frame list. */
static GstFlowReturn rig_push(ElementRig *rig, guint frames, guint8 luma, guint64 pts)
{
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    guint entries = frames ? frames : 1;
    NvBufSurface *surf = NULL;
    CHECK(NvBufSurfaceCreate(&surf, entries, &params) == 0 && surf, "element test surface");
    if (!surf)
        return GST_FLOW_ERROR;
    g_atomic_int_inc(&g_rig_surfaces_created);
    surf->numFilled = entries;
    for (guint i = 0; i < entries; i++) {
        CHECK(NvBufSurfaceMemSet(surf, i, 0, (guint8)(luma + 10 * i)) == 0, "element test luma");
        CHECK(NvBufSurfaceMemSet(surf, i, 1, 128) == 0, "element test chroma");
    }
    GstBuffer *buf = gst_buffer_new();
    GST_BUFFER_PTS(buf) = pts;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              surf, rig_destroy_surface);
    NvDsBatchMeta *batch = nvds_create_batch_meta(entries);
    for (guint i = 0; i < frames; i++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = i;
        frame->source_frame_width = frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(batch, frame);
    }
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    CHECK(meta != NULL, "attach batch metadata");
    if (meta)
        meta->meta_type = NVDS_BATCH_GST_META;
    return gst_pad_push(rig->src, buf);
}

/* Bounded so a held buffer fails the test instead of hanging it. */
static gboolean rig_wait_buffers(ElementRig *rig, guint count)
{
    gint64 deadline = g_get_monotonic_time() + 60 * G_TIME_SPAN_SECOND;
    gboolean in_time = TRUE;
    g_mutex_lock(&rig->lock);
    while (rig->n_buffers < count && in_time)
        in_time = g_cond_wait_until(&rig->cond, &rig->lock, deadline);
    gboolean reached = rig->n_buffers >= count;
    g_mutex_unlock(&rig->lock);
    return reached;
}

static gboolean rig_posted_error(ElementRig *rig)
{
    GstMessage *message = gst_bus_pop_filtered(rig->bus, GST_MESSAGE_ERROR);
    if (!message)
        return FALSE;
    GError *error = NULL;
    gchar *debug = NULL;
    gst_message_parse_error(message, &error, &debug);
    fprintf(stderr, "element error: %s (%s)\n", error ? error->message : "?", debug ? debug : "");
    g_clear_error(&error);
    g_free(debug);
    gst_message_unref(message);
    return TRUE;
}

static void rig_stop(ElementRig *rig)
{
    if (rig->element) {
        gst_element_set_state(rig->element, GST_STATE_NULL);
        gst_pad_set_active(rig->src, FALSE);
        gst_pad_set_active(rig->sink, FALSE);
        gst_element_set_bus(rig->element, NULL);
        gst_object_unref(rig->src);
        gst_object_unref(rig->sink);
        gst_object_unref(rig->bus);
        gst_object_unref(rig->element);
    }
    CHECK(g_atomic_int_get(&g_rig_surfaces_created) == g_atomic_int_get(&g_rig_surfaces_destroyed),
          "every pushed buffer and its surface is released exactly once");
    g_cond_clear(&rig->cond);
    g_mutex_clear(&rig->lock);
}

/* Output of an independent single-frame engine for a 32x32 surface of `luma`. */
static float rig_reference(NvInferEngine *reference, guint8 luma)
{
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surf = NULL;
    float value = NAN;
    if (!reference || NvBufSurfaceCreate(&surf, 1, &params) != 0 || !surf)
        return value;
    surf->numFilled = 1;
    (void)NvBufSurfaceMemSet(surf, 0, 0, luma);
    (void)NvBufSurfaceMemSet(surf, 0, 1, 128);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = frame->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(batch, frame);
    nvinfer_engine_bind_surface(reference, surf, 0);
    if (nvinfer_engine_infer_frame(reference, NULL, frame, batch)) {
        NvDsInferTensorMeta *tensor = frame_tensor_meta(frame);
        if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0])
            value = ((float *)tensor->out_buf_ptrs_host[0])[0];
    }
    nvinfer_engine_bind_surface(reference, NULL, 0);
    nvds_destroy_batch_meta(batch);
    NvBufSurfaceDestroy(surf);
    return value;
}

static gboolean rig_value_is(ElementRig *rig, guint buffer, guint frame, float want)
{
    return rig->has_value[buffer][frame] && isfinite(want) &&
           fabsf(rig->value[buffer][frame] - want) <= 1e-5f;
}

static void test_element_overlap_publishes_in_order_without_further_input(void)
{
    static const guint8 lumas[] = {30, 60, 90, 120, 150, 180};
    NvInferEngine *reference = open_tiny_batch(TRUE, 1);
    float expected[G_N_ELEMENTS(lumas)];
    for (guint i = 0; i < G_N_ELEMENTS(lumas); i++)
        expected[i] = rig_reference(reference, lumas[i]);
    nvinfer_engine_close(reference);
    CHECK(fabsf(expected[0] - expected[1]) > 1e-5f, "inputs produce distinguishable outputs");
    ElementRig rig;
    if (!rig_start(&rig, 1, 0)) {
        rig_stop(&rig);
        return;
    }
    CHECK(rig_push(&rig, 1, lumas[0], 0) == GST_FLOW_OK, "first buffer accepted");
    CHECK(rig_wait_buffers(&rig, 1), "a finished buffer leaves without further input");
    for (guint i = 1; i < G_N_ELEMENTS(lumas); i++)
        CHECK(rig_push(&rig, 1, lumas[i], i) == GST_FLOW_OK, "buffer accepted");
    CHECK(rig_wait_buffers(&rig, G_N_ELEMENTS(lumas)),
          "the last buffer leaves without EOS or further input");
    CHECK(gst_pad_push_event(rig.src, gst_event_new_eos()), "EOS accepted");
    CHECK(rig.eos && rig.buffers_at_eos == G_N_ELEMENTS(lumas),
          "EOS follows every buffer downstream");
    CHECK(rig.n_buffers == G_N_ELEMENTS(lumas), "each buffer is delivered exactly once");
    for (guint i = 0; i < G_N_ELEMENTS(lumas) && i < rig.n_buffers; i++) {
        CHECK(rig.pts[i] == i, "buffers leave in input order");
        CHECK(rig.frames[i] == 1 && rig_value_is(&rig, i, 0, expected[i]),
              "each buffer carries the complete output of its own input");
        CHECK(rig.off_thread[i], "fitting device batches take an overlap slot");
        CHECK(!rig.discont[i], "an overlapped buffer is not marked as a discontinuity");
    }
    CHECK(!rig_posted_error(&rig), "no element error");
    rig_stop(&rig);
}

/* nvstreammux batch-size above nvinfer batch-size, and a batch with no frames:
 * both were inferred per frame before overlap existed and must still be. */
static void test_element_batch_that_does_not_fit_uses_per_frame_fallback(void)
{
    NvInferEngine *reference = open_tiny_batch(TRUE, 1);
    float first = rig_reference(reference, 60);
    float second = rig_reference(reference, 70);
    float fitting = rig_reference(reference, 150);
    nvinfer_engine_close(reference);
    ElementRig rig;
    if (!rig_start(&rig, 1, 0)) {
        rig_stop(&rig);
        return;
    }
    CHECK(rig_push(&rig, 1, 150, 0) == GST_FLOW_OK, "fitting buffer accepted");
    CHECK(rig_push(&rig, 2, 60, 1) == GST_FLOW_OK, "two-frame buffer accepted at batch-size 1");
    CHECK(rig_push(&rig, 0, 90, 2) == GST_FLOW_OK, "buffer with no frames accepted");
    CHECK(rig_push(&rig, 1, 150, 3) == GST_FLOW_OK, "fitting buffer accepted after fallback");
    CHECK(rig_wait_buffers(&rig, 4), "all four buffers reach downstream");
    CHECK(!rig_posted_error(&rig), "a batch that does not fit is not a stream error");
    if (rig.n_buffers >= 4) {
        for (guint i = 0; i < 4; i++) {
            CHECK(rig.pts[i] == i, "overlapped and fallback buffers keep input order");
            CHECK(!rig.discont[i], "no buffer is marked as a discontinuity");
        }
        CHECK(rig.off_thread[0] && rig.off_thread[3], "fitting batches take an overlap slot");
        CHECK(!rig.off_thread[1] && !rig.off_thread[2],
              "batches that do not fit stay on the synchronous path");
        CHECK(rig.frames[1] == 2 && rig_value_is(&rig, 1, 0, first) &&
                  rig_value_is(&rig, 1, 1, second),
              "every frame of the oversized batch is inferred per frame");
        CHECK(rig.frames[2] == 0, "empty batch passes through unchanged");
        CHECK(rig_value_is(&rig, 0, 0, fitting) && rig_value_is(&rig, 3, 0, fitting),
              "fitting batches keep their own output");
    }
    CHECK(gst_pad_push_event(rig.src, gst_event_new_eos()), "EOS accepted");
    CHECK(rig.eos && rig.buffers_at_eos == 4, "EOS follows every buffer downstream");
    rig_stop(&rig);
}

/* batch-size above the safe capacity (16 runs as chunks of four): buffers up
 * to the configured batch-size still alternate over both overlap contexts
 * when overlap is enabled for that batch-size.
 * Before, a buffer larger than the capacity stayed on the synchronous path and
 * the second context got no work (N16 lost about 30%). */
static void test_element_large_batch_uses_both_contexts(void)
{
    NvInferEngine *reference = open_tiny_batch(TRUE, 1);
    float expected[6];
    for (guint i = 0; i < 6; i++)
        expected[i] = rig_reference(reference, (guint8)(40 + 10 * i));
    nvinfer_engine_close(reference);
    /* Overlap at batch-size 8 and above is opt-in (the frozen perf protocol
     * sets it); without it these buffers stay on the synchronous path. */
    gchar *saved = g_strdup(g_getenv("MAINSTREAM_NVINFER_OVERLAP"));
    g_setenv("MAINSTREAM_NVINFER_OVERLAP", "1", TRUE);
    ElementRig rig;
    if (!rig_start(&rig, 16, 0))
        goto out;
    for (guint i = 0; i < 4; i++)
        CHECK(rig_push(&rig, 6, 40, i) == GST_FLOW_OK, "six-frame buffer accepted");
    CHECK(rig_wait_buffers(&rig, 4), "every buffer reaches downstream");
    for (guint i = 0; i < 4 && i < rig.n_buffers; i++) {
        CHECK(rig.pts[i] == i, "buffers leave in input order");
        CHECK(rig.off_thread[i], "a buffer within batch-size takes an overlap slot");
        CHECK(rig.frames[i] == 6, "every frame stays in its buffer");
        for (guint f = 0; f < 6; f++)
            CHECK(rig_value_is(&rig, i, f, expected[f]),
                  "every chunked frame carries its own output");
    }
    CHECK(gst_pad_push_event(rig.src, gst_event_new_eos()), "EOS accepted");
    CHECK(rig.eos && rig.buffers_at_eos == 4, "EOS follows every buffer downstream");
    CHECK(!rig_posted_error(&rig), "no element error");
out:
    rig_stop(&rig);
    if (saved)
        g_setenv("MAINSTREAM_NVINFER_OVERLAP", saved, TRUE);
    else
        g_unsetenv("MAINSTREAM_NVINFER_OVERLAP");
    g_free(saved);
}

/* interval=1 infers every other batch. A skipped buffer is pushed by the base
 * class right behind a buffer that an overlap slot still owns. */
static void test_element_interval_skip_keeps_order(void)
{
    NvInferEngine *reference = open_tiny_batch(TRUE, 1);
    float expected = rig_reference(reference, 100);
    nvinfer_engine_close(reference);
    ElementRig rig;
    if (!rig_start(&rig, 1, 1)) {
        rig_stop(&rig);
        return;
    }
    for (guint i = 0; i < 6; i++)
        CHECK(rig_push(&rig, 1, 100, i) == GST_FLOW_OK, "buffer accepted");
    CHECK(rig_wait_buffers(&rig, 6), "inferred and skipped buffers all reach downstream");
    for (guint i = 0; i < 6 && i < rig.n_buffers; i++) {
        CHECK(rig.pts[i] == i, "skipped buffers do not overtake inferred ones");
        CHECK(!rig.discont[i], "a skipped buffer is not marked as a discontinuity");
        if (i % 2 == 0)
            CHECK(rig.off_thread[i] && rig_value_is(&rig, i, 0, expected),
                  "inferred buffer carries its output");
        else
            CHECK(!rig.off_thread[i] && !rig.has_value[i][0],
                  "skipped buffer passes through without inference");
    }
    CHECK(!rig_posted_error(&rig), "no element error");
    rig_stop(&rig);
}

static void test_element_flush_restarts_overlap(void)
{
    NvInferEngine *reference = open_tiny_batch(TRUE, 1);
    float expected = rig_reference(reference, 140);
    nvinfer_engine_close(reference);
    ElementRig rig;
    if (!rig_start(&rig, 1, 0)) {
        rig_stop(&rig);
        return;
    }
    CHECK(rig_push(&rig, 1, 40, 0) == GST_FLOW_OK, "buffer accepted before flush");
    CHECK(rig_push(&rig, 1, 40, 1) == GST_FLOW_OK, "buffer accepted before flush");
    CHECK(gst_pad_push_event(rig.src, gst_event_new_flush_start()), "flush-start accepted");
    CHECK(gst_pad_push_event(rig.src, gst_event_new_flush_stop(TRUE)), "flush-stop accepted");
    g_mutex_lock(&rig.lock);
    guint before = rig.n_buffers;
    g_mutex_unlock(&rig.lock);
    CHECK(before <= 2, "flush delivers no buffer twice");
    rig_push_segment(&rig);
    CHECK(rig_push(&rig, 1, 140, 10) == GST_FLOW_OK, "buffer accepted after flush");
    CHECK(rig_push(&rig, 1, 140, 11) == GST_FLOW_OK, "buffer accepted after flush");
    CHECK(rig_wait_buffers(&rig, before + 2), "overlap resumes after flush");
    g_mutex_lock(&rig.lock);
    CHECK(rig.n_buffers == before + 2, "no pre-flush buffer is published after the flush");
    if (rig.n_buffers == before + 2) {
        CHECK(rig.pts[before] == 10 && rig.pts[before + 1] == 11, "post-flush order is kept");
        CHECK(rig_value_is(&rig, before, 0, expected) &&
                  rig_value_is(&rig, before + 1, 0, expected),
              "post-flush buffers carry their own output");
        CHECK(rig.off_thread[before] && rig.off_thread[before + 1],
              "post-flush buffers take an overlap slot again");
    }
    g_mutex_unlock(&rig.lock);
    CHECK(!rig_posted_error(&rig), "a flush is not a stream error");
    CHECK(gst_pad_push_event(rig.src, gst_event_new_eos()), "EOS accepted after flush");
    rig_stop(&rig);
}

int main(int argc, char **argv)
{
    char tiny[512];
    void *h;
    gst_init(&argc, &argv);
    if (!nvinfer_engine_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    h = load_mgx();
    if (!h) {
        printf("SKIP: libmigraphx_c.so not found (cpu-ci / no MIGraphX)\n");
        return 0;
    }
    dlclose(h);
    snprintf(tiny, sizeof tiny, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    if (!file_exists(tiny)) {
        printf("SKIP no tiny_add.onnx\n");
        return 0;
    }
    test_host_dst_counts_d2h();
    test_provider_host_fallback(tiny);
    test_provider_device_fixed_batch(tiny);
    test_engine_nv12_device_no_d2h();
    test_engine_surface_device_no_d2h();
    test_primary_batch_single_provider_run();
    test_independent_contexts_preserve_numerical_outputs(FALSE, 1);
    test_independent_contexts_preserve_numerical_outputs(TRUE, 1);
    test_independent_contexts_preserve_numerical_outputs(FALSE, 8);
    test_graph_startup_failure_seals_capture();
#ifdef MAINSTREAM_TEST_WRAP_HIP
    test_output_staging_outside_parser_callback_lock();
#endif
    test_custom_parser_partial_primary_batches();
    test_batch_that_does_not_fit_is_not_overlapped();
    test_large_config_chunks_at_safe_capacity();
    CHECK(gst_nvinfer_register(NULL) == TRUE, "register nvinfer element");
    test_element_overlap_publishes_in_order_without_further_input();
    test_element_batch_that_does_not_fit_uses_per_frame_fallback();
    test_element_interval_skip_keeps_order();
    test_element_flush_restarts_overlap();
    test_element_large_batch_uses_both_contexts();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvinfer_migraphx_device: ok\n");
    return 0;
}
