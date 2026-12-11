/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Primary nvinfer NV12 preprocess on HIP (packet nvinfer-preproc-hip).
 *
 * Contract (before impl): mux/nvinfer push NV12; when a HIP device exists the
 * full-frame path must convert/scale/letterbox to the infer CxHxW float tensor
 * on GPU (not the CPU sample_rgb loop). Letterbox follows existing cfg keys
 * maintain-aspect-ratio / symmetric-padding (pad pixels 0.f). Color is BT.601
 * limited. CPU remains fallback when HIP is absent or the kernel fails.
 *
 * SKIP without HIP. Do not stub-validate: tensor values are the BT.601 +
 * letterbox geometry, and infer_frame must bump nvinfer_engine_preproc_hip_hits.
 */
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

/* ITU-R BT.601 limited (same integer as host nvinfer sample_rgb). */
static void bt601_limited(int y, int u, int v, int *r, int *g, int *b)
{
    int c = y - 16;
    int d = u - 128;
    int e = v - 128;
    int rr = (298 * c + 409 * e + 128) >> 8;
    int gg = (298 * c - 100 * d - 208 * e + 128) >> 8;
    int bb = (298 * c + 516 * d + 128) >> 8;
    *r = rr < 0 ? 0 : rr > 255 ? 255 : rr;
    *g = gg < 0 ? 0 : gg > 255 ? 255 : gg;
    *b = bb < 0 ? 0 : bb > 255 ? 255 : bb;
}

static int nearf(float a, float b)
{
    return fabsf(a - b) < 1e-4f;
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

static void job_from_frame(NvInferPreprocHipJob *j, const GstVideoFrame *vf, float *dst, int C,
                           int H, int W)
{
    memset(j, 0, sizeof *j);
    j->y = GST_VIDEO_FRAME_PLANE_DATA(vf, 0);
    j->y_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 0);
    j->uv = GST_VIDEO_FRAME_PLANE_DATA(vf, 1);
    j->uv_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 1);
    j->uv_h = (int)GST_VIDEO_FRAME_COMP_HEIGHT(vf, 1);
    j->src_w = (int)GST_VIDEO_FRAME_WIDTH(vf);
    j->src_h = (int)GST_VIDEO_FRAME_HEIGHT(vf);
    j->roi_x = 0;
    j->roi_y = 0;
    j->roi_w = j->src_w;
    j->roi_h = j->src_h;
    j->dst = dst;
    j->C = C;
    j->H = H;
    j->W = W;
    j->scale = 1.f;
}

static void test_stretch_gray_bt601(void)
{
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf = map_nv12(&info, &vf, 32, 32);
    CHECK(buf != NULL, "map nv12 32");
    if (!buf)
        return;
    fill_nv12(&vf, 128, 128, 128);
    int er, eg, eb;
    bt601_limited(128, 128, 128, &er, &eg, &eb);
    float dst[3 * 8 * 8];
    memset(dst, 0x7f, sizeof dst);
    NvInferPreprocHipJob job;
    job_from_frame(&job, &vf, dst, 3, 8, 8);
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "hip stretch");
    CHECK(nearf(dst[0], (float)er), "stretch R[0]");
    CHECK(nearf(dst[8 * 8], (float)eg), "stretch G[0]");
    CHECK(nearf(dst[2 * 8 * 8], (float)eb), "stretch B[0]");
    CHECK(nearf(dst[4 * 8 + 4], (float)er), "stretch R center");
    printf("stretch Y=128 → RGB %d,%d,%d\n", er, eg, eb);
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void test_bgr_chroma(void)
{
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf = map_nv12(&info, &vf, 16, 16);
    CHECK(buf != NULL, "map nv12 chroma");
    if (!buf)
        return;
    fill_nv12(&vf, 81, 90, 240);
    int er, eg, eb;
    bt601_limited(81, 90, 240, &er, &eg, &eb);
    float rgb[3 * 8 * 8];
    float bgr[3 * 8 * 8];
    NvInferPreprocHipJob job;
    job_from_frame(&job, &vf, rgb, 3, 8, 8);
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "hip rgb");
    job.dst = bgr;
    job.bgr = 1;
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "hip bgr");
    CHECK(nearf(rgb[0], (float)er) && nearf(rgb[2 * 8 * 8], (float)eb), "rgb order");
    CHECK(nearf(bgr[0], (float)eb) && nearf(bgr[2 * 8 * 8], (float)er), "bgr order");
    printf("chroma RGB %d,%d,%d vs BGR first=%.0f\n", er, eg, eb, (double)bgr[0]);
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void test_letterbox_symmetric(void)
{
    /* 32x16 → 16x16: scale=min(16/32,16/16)=0.5 → 16x8, pad_y=4. */
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf = map_nv12(&info, &vf, 32, 16);
    CHECK(buf != NULL, "map nv12 letterbox");
    if (!buf)
        return;
    fill_nv12(&vf, 128, 128, 128);
    int er, eg, eb;
    bt601_limited(128, 128, 128, &er, &eg, &eb);
    float dst[3 * 16 * 16];
    memset(dst, 0x7f, sizeof dst);
    NvInferPreprocHipJob job;
    job_from_frame(&job, &vf, dst, 3, 16, 16);
    job.maintain_aspect = 1;
    job.symmetric_padding = 1;
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "hip letterbox");
    CHECK(nearf(dst[0], 0.f) && nearf(dst[3], 0.f), "top pad");
    CHECK(nearf(dst[15 * 16], 0.f), "bottom pad");
    CHECK(nearf(dst[4 * 16 + 8], (float)er), "letterbox content R");
    CHECK(nearf(dst[16 * 16 + 4 * 16 + 8], (float)eg), "letterbox content G");
    CHECK(nearf(dst[2 * 16 * 16 + 4 * 16 + 8], (float)eb), "letterbox content B");
    printf("letterbox pad_y=4 RGB %d\n", er);
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void test_letterbox_topleft(void)
{
    /* No symmetric-padding: image at origin, bottom 8 rows pad. */
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf = map_nv12(&info, &vf, 32, 16);
    CHECK(buf != NULL, "map nv12 topleft");
    if (!buf)
        return;
    fill_nv12(&vf, 128, 128, 128);
    int er, eg, eb;
    bt601_limited(128, 128, 128, &er, &eg, &eb);
    (void)eg;
    (void)eb;
    float dst[3 * 16 * 16];
    NvInferPreprocHipJob job;
    job_from_frame(&job, &vf, dst, 3, 16, 16);
    job.maintain_aspect = 1;
    job.symmetric_padding = 0;
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "hip topleft");
    CHECK(nearf(dst[0], (float)er), "top-left content");
    CHECK(nearf(dst[8 * 16], 0.f), "below image pad");
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void test_net_scale(void)
{
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf = map_nv12(&info, &vf, 16, 16);
    CHECK(buf != NULL, "map nv12 scale");
    if (!buf)
        return;
    fill_nv12(&vf, 128, 128, 128);
    int er, eg, eb;
    bt601_limited(128, 128, 128, &er, &eg, &eb);
    float dst[3 * 4 * 4];
    NvInferPreprocHipJob job;
    job_from_frame(&job, &vf, dst, 3, 4, 4);
    job.scale = 0.5f;
    job.off[0] = 1.f;
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "hip net-scale");
    CHECK(nearf(dst[0], ((float)er - 1.f) * 0.5f), "scaled R");
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void test_gray_scale_and_offset(void)
{
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf = map_nv12(&info, &vf, 16, 16);
    CHECK(buf != NULL, "map nv12 grayscale scale");
    if (!buf)
        return;
    fill_nv12(&vf, 128, 128, 128);
    int er, eg, eb;
    bt601_limited(128, 128, 128, &er, &eg, &eb);
    float dst[4 * 4];
    NvInferPreprocHipJob job;
    job_from_frame(&job, &vf, dst, 1, 4, 4);
    job.gray = 1;
    job.scale = 1.f / 127.5f;
    job.off[0] = 127.5f;
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "hip grayscale scale and offset");
    /* GRAY8 from NV12 is the luma plane (DS converts to
     * NVBUF_COLOR_FORMAT_GRAY8), not an average of converted R, G, B. */
    (void)er;
    (void)eg;
    (void)eb;
    float expected = (128.f - 127.5f) / 127.5f;
    CHECK(nearf(dst[0], expected), "grayscale offset applies before scale");
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void test_real_ocr_roi(void)
{
    const char *path = getenv("NVINFER_TEST_NV12_FRAME");
    if (!path)
        return;
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL, "open real NV12 frame");
    if (!file)
        return;
    uint8_t *y = malloc(1280 * 720);
    uint8_t *uv = malloc(1280 * 360);
    CHECK(y && uv, "allocate NV12 frame");
    CHECK(fread(y, 1, 1280 * 720, file) == 1280 * 720, "read luma");
    CHECK(fread(uv, 1, 1280 * 360, file) == 1280 * 360, "read chroma");
    fclose(file);
    float dst[64 * 200];
    memset(dst, 0x7f, sizeof dst);
    NvInferPreprocHipJob job;
    memset(&job, 0, sizeof job);
    job.y = y;
    job.y_pitch = 1280;
    job.uv = uv;
    job.uv_pitch = 1280;
    job.uv_h = 360;
    job.src_w = 1280;
    job.src_h = 720;
    job.roi_x = 257;
    job.roi_y = 553;
    job.roi_w = 156;
    job.roi_h = 47;
    job.dst = dst;
    job.C = 1;
    job.H = 64;
    job.W = 200;
    job.gray = 1;
    job.filter = 1;
    job.scale = 1.f / 127.5f;
    job.off[0] = 127.5f;
    CHECK(nvinfer_preproc_nv12_hip(&job) == 0, "real OCR ROI conversion");
    for (int i = 0; i < 64 * 200; i++)
        CHECK(dst[i] >= -1.01f && dst[i] <= 1.01f, "real OCR pixels are normalized");
    free(y);
    free(uv);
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
    CHECK(eng && nvinfer_engine_ready(eng), "engine ready");
    return eng;
}

static void test_engine_nv12_hits(void)
{
    NvInferEngine *eng = open_tiny();
    if (!eng)
        return;

    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf = map_nv12(&info, &vf, 32, 32);
    CHECK(buf != NULL, "map nv12 engine");
    if (!buf) {
        nvinfer_engine_close(eng);
        return;
    }
    fill_nv12(&vf, 128, 128, 128);

    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 32;
    fm->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(batch, fm);

    int pre_pre = nvinfer_engine_preproc_hip_hits();
    int pre_roi = nvinfer_engine_roi_hip_hits();
    CHECK(nvinfer_engine_infer_frame(eng, &vf, fm, batch) == TRUE, "infer NV12");
    int dpre = nvinfer_engine_preproc_hip_hits() - pre_pre;
    int droi = nvinfer_engine_roi_hip_hits() - pre_roi;
    CHECK(dpre >= 1, "NV12 used HIP preprocess (not CPU sample_rgb)");
    CHECK(droi == 0, "NV12 did not take RGBA gather");
    printf("nvinfer preproc-hip hits=%d roi_hits_delta=%d\n", dpre, droi);

    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 32, 32);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    CHECK(buf != NULL, "rgba buf");
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE), "map rgba");
    memset(GST_VIDEO_FRAME_PLANE_DATA(&vf, 0), 40, (size_t)info.size);
    pre_pre = nvinfer_engine_preproc_hip_hits();
    pre_roi = nvinfer_engine_roi_hip_hits();
    CHECK(nvinfer_engine_infer_frame(eng, &vf, fm, batch) == TRUE, "infer RGBA");
    dpre = nvinfer_engine_preproc_hip_hits() - pre_pre;
    droi = nvinfer_engine_roi_hip_hits() - pre_roi;
    CHECK(dpre == 0, "RGBA does not increment NV12 HIP hits");
    CHECK(droi >= 1, "RGBA still uses roi-gather");
    printf("rgba gather hits=%d preproc_delta=%d\n", droi, dpre);

    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!nvinfer_engine_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    test_stretch_gray_bt601();
    test_bgr_chroma();
    test_letterbox_symmetric();
    test_letterbox_topleft();
    test_net_scale();
    test_gray_scale_and_offset();
    test_real_ocr_roi();
    test_engine_nv12_hits();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvinfer_preproc_hip: ok\n");
    return 0;
}
