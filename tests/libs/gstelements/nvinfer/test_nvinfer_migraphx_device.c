/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract (#155): after HIP NV12 preprocess, provider_run must see a HIP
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

#include <gst/gst.h>
#include <gst/video/video.h>

#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_preproc_hip.h"
#include "nvdsmeta.h"
#include "provider.h"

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
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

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
    CHECK(check_primary_batch(eng, batch, surf) == TRUE,
          "primary device batch inference");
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
    CHECK(nvinfer_engine_provider_call_count() == calls + 2,
          "reversed frame list executes once");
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
    CHECK(check_primary_batch(eng, batch, surf) == TRUE,
          "partial batch inference");
    CHECK(nvinfer_engine_provider_call_count() == calls + 3,
          "partial batch executes once");
    CHECK(nvinfer_engine_last_provider_batch() == 1, "provider receives actual partial batch");
    nvds_destroy_batch_meta(batch);
    NvBufSurfaceDestroy(surf);
    nvinfer_engine_close(eng);
}

static void test_large_config_uses_safe_fallback(void)
{
    NvInferEngine *eng = open_tiny_batch(FALSE, 16);
    if (!eng)
        return;
    NvBufSurfaceCreateParams params = {0};
    params.width = 32;
    params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surf = NULL;
    CHECK(NvBufSurfaceCreate(&surf, 16, &params) == 0 && surf,
          "create large-config fallback surface");
    if (surf) {
        surf->numFilled = 16;
        CHECK(NvBufSurfaceMemSet(surf, 0, 0, 128) == 0, "initialize fallback luma");
        CHECK(NvBufSurfaceMemSet(surf, 0, 1, 128) == 0, "initialize fallback chroma");
        NvDsBatchMeta *oversized = nvds_create_batch_meta(16);
        for (guint i = 0; i < 16; i++) {
            NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(oversized);
            frame->batch_id = i;
            frame->source_frame_width = 32;
            frame->source_frame_height = 32;
            nvds_add_frame_meta_to_batch(oversized, frame);
        }
        CHECK(!nvinfer_engine_infer_primary_batch(eng, oversized, surf),
              "oversized mux batch uses per-frame fallback");
        nvds_destroy_batch_meta(oversized);
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_frame_width = 32;
        frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(batch, frame);
        nvinfer_engine_bind_surface(eng, surf, 0);
        CHECK(nvinfer_engine_infer_frame(eng, NULL, frame, batch) == TRUE,
              "large config completes per-frame inference");
        nvinfer_engine_bind_surface(eng, NULL, 0);
        nvds_destroy_batch_meta(batch);
        NvBufSurfaceDestroy(surf);
    }
    nvinfer_engine_close(eng);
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
    test_large_config_uses_safe_fallback();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvinfer_migraphx_device: ok\n");
    return 0;
}
