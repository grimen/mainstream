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

static NvInferEngine *open_tiny(void)
{
    char onnx[512];
    NvInferCfg cfg;
    NvInferEngine *eng;
    snprintf(onnx, sizeof onnx, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    CHECK(file_exists(onnx), "tiny_add.onnx in-tree");
    if (!file_exists(onnx))
        return NULL;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    cfg.network_type = 100;
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = 1;
    cfg.net_scale = 1.f;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "engine ready (not dummy)");
    CHECK(nvinfer_engine_backend(eng) && strcmp(nvinfer_engine_backend(eng), "migraphx") == 0,
          "backend migraphx");
    return eng;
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
    test_engine_nv12_device_no_d2h();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvinfer_migraphx_device: ok\n");
    return 0;
}
