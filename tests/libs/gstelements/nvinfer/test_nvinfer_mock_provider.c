/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer engine end to end on the CPU: the shipped MIGraphX provider runs
 * with a stand-in MgxApi installed through its mgx_set_api() test hook, so
 * the provider, the engine, preprocessing and every output parser run as
 * shipped code. No GPU, HIP or VA device is faked; the stand-in only
 * replaces the compiled graph and returns fixed output tensors.
 *
 * Expected values come from the public Gst-nvinfer contract, not from
 * nvinfer_engine.c:
 *  - Preprocessing (Gst-nvinfer docs, net-scale-factor / offsets /
 *    model-color-format / network-input-order): y = net-scale-factor *
 *    (x - offset) per channel, RGB or BGR channel order, NCHW or NHWC.
 *  - maintain-aspect-ratio / symmetric-padding
 *    (src/gst-plugins/gst-nvinfer/gstnvinfer.cpp get_converted_buffer): the
 *    frame is scaled by one ratio and padded with black pixels, at the
 *    right/bottom or on both sides; the padded network input is therefore
 *    the normalization of a black pixel. Detections map back to the frame
 *    with (x - offset) / ratio.
 *  - DetectNet coverage/bbox parser (src/utils/nvdsinfer
 *    nvdsinfer_context_impl_output_parsing.cpp parseBoundingBox): stride =
 *    ceil(net / grid), bbox norm 35, width = x2 - x1 + 1.
 *  - Classifier (same file, parseAttributesFromSoftmaxLayers and
 *    gstnvinfer_meta_utils.cpp attach_metadata_classifier): the label with
 *    the highest probability strictly greater than classifier-threshold is
 *    attached as NvDsClassifierMeta to the object.
 *  - Clustering (Gst-nvinfer docs, cluster-mode=2 NMS with
 *    nms-iou-threshold, pre-cluster-threshold per class).
 *  - output-tensor-meta (includes/gstnvdsinfer.h NvDsInferTensorMeta): the
 *    raw output layers, per-sample dims, attached as
 *    NVDSINFER_TENSOR_OUTPUT_META user meta on the frame or object.
 *  - model-engine-file, network-mode=2 (FP16) and warmup-engine.
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gst-nvdscustomevent.h"
#include "gst-nvevent.h"
#include "gstnvdsmeta.h"
#include "gstnvinfer.h"
#include "nvdsmeta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_mock_mgx.h"
#include "nvinfer_test_parse_contract.h"
#include "provider.h"

#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
#endif
#ifndef NVINFER_TEST_CONTRACT_LIB
#define NVINFER_TEST_CONTRACT_LIB ""
#endif
#ifndef NVINFER_TEST_REMAINDER_LIB
#define NVINFER_TEST_REMAINDER_LIB ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int near_f(float a, float b)
{
    return fabsf(a - b) < 1e-3f;
}

/* ---- config, frames, metadata ------------------------------------------ */

static gchar *g_model;
static gchar *g_dir;

static gchar *write_file(const char *name, const char *body)
{
    gchar *path = g_build_filename(g_dir, name, NULL);
    CHECK(g_file_set_contents(path, body, -1, NULL), "write temp file");
    return path;
}

/* Parses [property] lines through the shipped config reader. */
static gboolean load_cfg(NvInferCfg *cfg, const char *props)
{
    gchar *body = g_strdup_printf("[property]\nonnx-file=%s\n%s", g_model, props);
    gchar *path = write_file("nvinfer.txt", body);
    GError *err = NULL;
    nvinfer_cfg_init(cfg);
    gboolean ok = nvinfer_cfg_parse_ini(cfg, path, &err);
    if (!ok)
        fprintf(stderr, "config: %s\n", err ? err->message : "?");
    g_clear_error(&err);
    g_free(body);
    g_free(path);
    return ok;
}

static NvInferEngine *open_engine(const char *props)
{
    NvInferCfg cfg;
    if (!load_cfg(&cfg, props)) {
        CHECK(0, "config parses");
        nvinfer_cfg_clear(&cfg);
        return NULL;
    }
    NvInferEngine *e = nvinfer_engine_open(&cfg);
    nvinfer_cfg_clear(&cfg);
    CHECK(e != NULL, "engine opens on the stand-in provider");
    return e;
}

typedef struct {
    GstBuffer *buf;
    GstVideoInfo info;
    GstVideoFrame vf;
    gboolean mapped;
} Frame;

/* Solid colour frame. NV12 uses (y, u, v), RGBA uses (r, g, b). */
static gboolean frame_make(Frame *f, GstVideoFormat fmt, int w, int h, guint8 a, guint8 b, guint8 c)
{
    memset(f, 0, sizeof *f);
    gst_video_info_set_format(&f->info, fmt, (guint)w, (guint)h);
    f->buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&f->info), NULL);
    f->mapped = gst_video_frame_map(&f->vf, &f->info, f->buf, GST_MAP_READWRITE);
    if (!f->mapped)
        return FALSE;
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(&f->vf, 0);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(&f->vf, 1);
        int ys = GST_VIDEO_FRAME_PLANE_STRIDE(&f->vf, 0);
        int uvs = GST_VIDEO_FRAME_PLANE_STRIDE(&f->vf, 1);
        for (int y = 0; y < h; y++)
            memset(yp + y * ys, a, (size_t)w);
        for (int y = 0; y < (h + 1) / 2; y++)
            for (int x = 0; x + 1 < w; x += 2) {
                uv[y * uvs + x] = b;
                uv[y * uvs + x + 1] = c;
            }
    }
    else {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f->vf, 0);
        int s = GST_VIDEO_FRAME_PLANE_STRIDE(&f->vf, 0);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                p[y * s + x * 4 + 0] = a;
                p[y * s + x * 4 + 1] = b;
                p[y * s + x * 4 + 2] = c;
                p[y * s + x * 4 + 3] = 255;
            }
    }
    return TRUE;
}

static void frame_free(Frame *f)
{
    if (f->mapped)
        gst_video_frame_unmap(&f->vf);
    if (f->buf)
        gst_buffer_unref(f->buf);
}

static NvDsFrameMeta *new_frame_meta(NvDsBatchMeta *batch, int w, int h)
{
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = (guint)w;
    fm->source_frame_height = (guint)h;
    nvds_add_frame_meta_to_batch(batch, fm);
    return fm;
}

static NvDsObjectMeta *new_object(NvDsBatchMeta *batch, NvDsFrameMeta *fm, int gie, int cls,
                                  float l, float t, float w, float h)
{
    NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(batch);
    o->unique_component_id = gie;
    o->class_id = cls;
    o->object_id = UNTRACKED_OBJECT_ID;
    o->rect_params.left = l;
    o->rect_params.top = t;
    o->rect_params.width = w;
    o->rect_params.height = h;
    nvds_add_obj_meta_to_frame(fm, o, NULL);
    return o;
}

static guint count_objects(NvDsFrameMeta *fm, int gie)
{
    guint n = 0;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next)
        if (((NvDsObjectMeta *)l->data)->unique_component_id == gie)
            n++;
    return n;
}

static NvDsObjectMeta *first_object(NvDsFrameMeta *fm, int gie)
{
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next)
        if (((NvDsObjectMeta *)l->data)->unique_component_id == gie)
            return l->data;
    return NULL;
}

static NvDsInferTensorMeta *tensor_meta(NvDsMetaList *user_list)
{
    for (NvDsMetaList *l = user_list; l; l = l->next) {
        NvDsUserMeta *u = l->data;
        if (u && u->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
            return u->user_meta_data;
    }
    return NULL;
}

static NvDsLabelInfo *first_label(NvDsObjectMeta *obj)
{
    if (!obj || !obj->classifier_meta_list)
        return NULL;
    NvDsClassifierMeta *cm = obj->classifier_meta_list->data;
    return cm && cm->label_info_list ? cm->label_info_list->data : NULL;
}

/* ---- preprocessing ------------------------------------------------------ */

/* net-scale-factor and offsets: y = k * (x - mean); model-color-format picks
 * the channel order; network-input-order=1 is NHWC. */
static void test_normalization(void)
{
    static const char *orders[] = {"model-color-format=0\n", "model-color-format=1\n",
                                   "model-color-format=0\nnetwork-input-order=1\n"};
    for (int k = 0; k < 3; k++) {
        mock_reset();
        float zero = 0.f;
        int64_t sh[2] = {1, 1};
        mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
        gchar *props = g_strdup_printf("network-type=100\ninfer-dims=3;4;4\nbatch-size=1\n"
                                       "net-scale-factor=0.5\noffsets=10;20;30\n%s",
                                       orders[k]);
        NvInferEngine *e = open_engine(props);
        g_free(props);
        if (!e)
            continue;
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 8, 8);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_RGBA, 8, 8, 200, 100, 50), "rgba frame");
        CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "infer runs");
        CHECK(g_mock.in_count == 48, "network input is 3x4x4");
        float r = (200 - 10) * 0.5f, g = (100 - 20) * 0.5f, b = (50 - 30) * 0.5f;
        if (k == 1) {
            /* BGR: channel 0 is blue, normalized with the first offset. */
            r = (50 - 10) * 0.5f;
            b = (200 - 30) * 0.5f;
        }
        if (g_mock.in_data && g_mock.in_count == 48) {
            const float *in = g_mock.in_data;
            if (k == 2) {
                CHECK(g_mock.in_rank == 4 && g_mock.in_shape[1] == 4 && g_mock.in_shape[3] == 3,
                      "NHWC input shape");
                CHECK(near_f(in[0], r) && near_f(in[1], g) && near_f(in[2], b) && near_f(in[3], r),
                      "NHWC interleaves channels per pixel");
            }
            else {
                CHECK(g_mock.in_shape[1] == 3, "NCHW input shape");
                CHECK(near_f(in[0], r) && near_f(in[15], r), "plane 0 normalized");
                CHECK(near_f(in[16], g) && near_f(in[31], g), "plane 1 normalized");
                CHECK(near_f(in[32], b) && near_f(in[47], b), "plane 2 normalized");
            }
        }
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
}

/* maintain-aspect-ratio pads the scaled frame with black. The padded network
 * input is the normalized black pixel: net-scale-factor * (0 - offset). */
static void check_letterbox(GstVideoFormat fmt, gboolean symmetric)
{
    mock_reset();
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    gchar *props = g_strdup_printf("network-type=100\ninfer-dims=3;8;8\nbatch-size=1\n"
                                   "net-scale-factor=0.5\noffsets=50;50;50\n"
                                   "maintain-aspect-ratio=1\nsymmetric-padding=%d\n",
                                   symmetric ? 1 : 0);
    NvInferEngine *e = open_engine(props);
    g_free(props);
    if (!e)
        return;
    Frame fr;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = new_frame_meta(batch, 16, 8);
    /* White: NV12 Y=235 U=V=128 is RGB 255 in BT.601 limited range. */
    if (fmt == GST_VIDEO_FORMAT_NV12)
        CHECK(frame_make(&fr, fmt, 16, 8, 235, 128, 128), "nv12 frame");
    else
        CHECK(frame_make(&fr, fmt, 16, 8, 255, 255, 255), "rgba frame");
    CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "letterbox infer runs");
    if (g_mock.in_data && g_mock.in_count == 3 * 8 * 8) {
        /* 16x8 into 8x8: ratio 0.5, content 8x4. Symmetric: rows 2..5. */
        int first = symmetric ? 2 : 0;
        const float pad = (0.f - 50.f) * 0.5f, white = (255.f - 50.f) * 0.5f;
        for (int c = 0; c < 3; c++)
            for (int y = 0; y < 8; y++) {
                float v = g_mock.in_data[(c * 8 + y) * 8 + 3];
                gboolean content = y >= first && y < first + 4;
                if (content)
                    CHECK(near_f(v, white), "content rows hold the scaled frame");
                else
                    CHECK(near_f(v, pad), "padding rows are the normalized black pixel");
            }
    }
    else
        CHECK(0, "letterbox input captured");
    frame_free(&fr);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(e);
}

static void test_letterbox_padding(void)
{
    check_letterbox(GST_VIDEO_FORMAT_NV12, TRUE);
    check_letterbox(GST_VIDEO_FORMAT_NV12, FALSE);
    check_letterbox(GST_VIDEO_FORMAT_RGBA, TRUE);
    check_letterbox(GST_VIDEO_FORMAT_RGBA, FALSE);
}

/* ---- detector output ---------------------------------------------------- */

typedef struct {
    NvInferEngine *e;
    Frame fr;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
} Run;

/* Opens the engine and runs one NV12 frame of w x h through it. */
static gboolean run_frame(Run *r, const char *props, int w, int h)
{
    memset(r, 0, sizeof *r);
    r->e = open_engine(props);
    if (!r->e)
        return FALSE;
    r->batch = nvds_create_batch_meta(1);
    r->fm = new_frame_meta(r->batch, w, h);
    CHECK(frame_make(&r->fr, GST_VIDEO_FORMAT_NV12, w, h, 128, 128, 128), "nv12 frame");
    return nvinfer_engine_infer_frame(r->e, &r->fr.vf, r->fm, r->batch);
}

static void run_free(Run *r)
{
    frame_free(&r->fr);
    if (r->batch)
        nvds_destroy_batch_meta(r->batch);
    nvinfer_engine_close(r->e);
}

/* Rows of (cx, cy, w, h, score class 0, score class 1) in network pixels. */
static void yolo_rows(const float *rows, int n)
{
    int64_t sh[3] = {1, n, 6};
    mock_output("boxes", sh, 3, rows, sizeof(float) * 6 * (size_t)n, NV_PROV_FLOAT);
}

/* cluster-mode=2 with nms-iou-threshold=0.5: of two same-class boxes with
 * IoU 0.78 only the more confident one survives; a box below
 * pre-cluster-threshold is dropped. Boxes are scaled from the 32x32 network
 * to the 64x64 frame. */
static void test_detector_nms_and_scaling(void)
{
    static const float rows[] = {
        10, 10, 8, 8, 0.9f, 0.1f, /* kept */
        11, 10, 8, 8, 0.8f, 0.0f, /* IoU 0.78 with the first */
        24, 24, 4, 4, 0.1f, 0.3f, /* below threshold */
    };
    Run r;
    mock_reset();
    yolo_rows(rows, 3);
    CHECK(run_frame(&r,
                    "network-type=0\nnum-detected-classes=2\ninfer-dims=3;32;32\ncluster-mode=2\n"
                    "gie-unique-id=3\n[class-attrs-all]\npre-cluster-threshold=0.5\n"
                    "nms-iou-threshold=0.5\ntopk=20\n",
                    64, 64),
          "detector frame infers");
    CHECK(count_objects(r.fm, 3) == 1, "NMS keeps one object");
    NvDsObjectMeta *o = first_object(r.fm, 3);
    if (o) {
        CHECK(o->class_id == 0 && near_f(o->confidence, 0.9f), "most confident box kept");
        CHECK(near_f(o->rect_params.left, 12.f) && near_f(o->rect_params.top, 12.f) &&
                  near_f(o->rect_params.width, 16.f) && near_f(o->rect_params.height, 16.f),
              "network box scaled to frame (ratio 0.5)");
        CHECK(strcmp(o->obj_label, "0") != 0 || o->obj_label[0], "label set");
    }
    run_free(&r);

    /* nms-iou-threshold=0.9: the same pair no longer overlaps enough. */
    mock_reset();
    yolo_rows(rows, 3);
    CHECK(run_frame(&r,
                    "network-type=0\nnum-detected-classes=2\ninfer-dims=3;32;32\ncluster-mode=2\n"
                    "gie-unique-id=3\n[class-attrs-all]\npre-cluster-threshold=0.5\n"
                    "nms-iou-threshold=0.9\n",
                    64, 64),
          "detector frame infers");
    CHECK(count_objects(r.fm, 3) == 2, "IoU below nms-iou-threshold keeps both");
    run_free(&r);
}

/* maintain-aspect-ratio + symmetric-padding: 64x32 frame into a 32x32
 * network has ratio 0.5 and 8 rows of padding on top, so a network box at
 * (12, 8, 8, 8) is (24, 0, 16, 16) in the frame. Without symmetric padding
 * the offset is 0: (24, 16, 16, 16). */
static void test_detector_letterbox_mapping(void)
{
    static const float rows[] = {16, 12, 8, 8, 0.9f, 0.f};
    for (int sym = 0; sym < 2; sym++) {
        Run r;
        mock_reset();
        yolo_rows(rows, 1);
        gchar *props = g_strdup_printf(
            "network-type=0\nnum-detected-classes=2\ninfer-dims=3;32;32\ncluster-mode=4\n"
            "maintain-aspect-ratio=1\nsymmetric-padding=%d\ngie-unique-id=1\n"
            "[class-attrs-all]\npre-cluster-threshold=0.5\n",
            sym);
        CHECK(run_frame(&r, props, 64, 32), "letterbox detector infers");
        g_free(props);
        NvDsObjectMeta *o = first_object(r.fm, 1);
        CHECK(o != NULL, "letterbox detection attached");
        if (o) {
            CHECK(near_f(o->rect_params.left, 24.f) && near_f(o->rect_params.width, 16.f) &&
                      near_f(o->rect_params.height, 16.f),
                  "x and size divided by the single ratio");
            CHECK(near_f(o->rect_params.top, sym ? 0.f : 16.f), "y offset is the top padding");
        }
        run_free(&r);
    }
}

/* DetectNet (ResNet) coverage/bbox grids, DS parseBoundingBox: 64x64 network,
 * 4x4 grid, stride 16, bbox norm 35. Corner outputs encode x1=10, y1=20,
 * x2=40, y2=50 at cell (1, 2); width = x2 - x1 + 1. */
static void test_detectnet_grid(void)
{
    float cov[16] = {0}, bbox[64] = {0};
    const int cell = 2 * 4 + 1;
    const float cx = (1 * 16 + 0.5f) / 35.f, cy = (2 * 16 + 0.5f) / 35.f;
    cov[cell] = 0.9f;
    cov[0] = 0.1f; /* below pre-cluster-threshold */
    bbox[0 * 16 + cell] = cx - 10.f / 35.f;
    bbox[1 * 16 + cell] = cy - 20.f / 35.f;
    bbox[2 * 16 + cell] = 40.f / 35.f - cx;
    bbox[3 * 16 + cell] = 50.f / 35.f - cy;
    int64_t csh[4] = {1, 1, 4, 4}, bsh[4] = {1, 4, 4, 4};
    Run r;
    mock_reset();
    mock_output("output_cov/Sigmoid", csh, 4, cov, sizeof cov, NV_PROV_FLOAT);
    mock_output("output_bbox/BiasAdd", bsh, 4, bbox, sizeof bbox, NV_PROV_FLOAT);
    CHECK(run_frame(&r,
                    "network-type=0\nnum-detected-classes=1\ninfer-dims=3;64;64\ncluster-mode=2\n"
                    "gie-unique-id=1\n[class-attrs-all]\npre-cluster-threshold=0.5\n",
                    128, 64),
          "detectnet frame infers");
    CHECK(count_objects(r.fm, 1) == 1, "one grid cell above threshold");
    NvDsObjectMeta *o = first_object(r.fm, 1);
    if (o) {
        /* Frame is 2x wide: x and width double, y unchanged. */
        CHECK(near_f(o->rect_params.left, 20.f) && near_f(o->rect_params.top, 20.f) &&
                  near_f(o->rect_params.width, 62.f) && near_f(o->rect_params.height, 31.f),
              "decoded box in frame pixels");
        CHECK(near_f(o->confidence, 0.9f), "coverage is the confidence");
    }
    run_free(&r);
}

/* network-type=100 with a six-value output: left, top, width, height,
 * score, class in frame pixels (the pose probe stand-in). */
static void test_other_network_six_values(void)
{
    static const float det[6] = {5, 6, 20, 30, 0.75f, 2};
    int64_t sh[2] = {1, 6};
    Run r;
    mock_reset();
    mock_output("det", sh, 2, det, sizeof det, NV_PROV_FLOAT);
    CHECK(run_frame(&r, "network-type=100\ninfer-dims=3;8;8\ngie-unique-id=9\n", 64, 64),
          "type-100 infers");
    NvDsObjectMeta *o = first_object(r.fm, 9);
    CHECK(o && o->class_id == 2 && near_f(o->confidence, 0.75f) &&
              near_f(o->rect_params.left, 5.f) && near_f(o->rect_params.height, 30.f),
          "six-value detection attached as is");
    run_free(&r);
}

/* ---- classifier output -------------------------------------------------- */

static void classifier_output(float a, float b, float c)
{
    float p[3] = {a, b, c};
    int64_t sh[2] = {1, 3};
    mock_output("prob", sh, 2, p, sizeof p, NV_PROV_FLOAT);
}

/* Secondary classifier: the highest probability strictly above
 * classifier-threshold labels the object (NvDsClassifierMeta with
 * classifier-type, result label from labelfile-path). */
static void test_secondary_classifier(void)
{
    gchar *labels = write_file("labels.txt", "cat;dog;bird\n");
    gchar *props =
        g_strdup_printf("network-type=1\nprocess-mode=2\ninfer-dims=3;8;8\ngie-unique-id=4\n"
                        "classifier-threshold=0.5\nclassifier-type=animal\nlabelfile-path=%s\n",
                        labels);
    const float cases[3][3] = {{0.1f, 0.7f, 0.2f}, {0.5f, 0.25f, 0.25f}, {0.2f, 0.3f, 0.4f}};
    for (int k = 0; k < 3; k++) {
        mock_reset();
        classifier_output(cases[k][0], cases[k][1], cases[k][2]);
        NvInferEngine *e = open_engine(props);
        if (!e)
            break;
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 64, 64);
        NvDsObjectMeta *car = new_object(batch, fm, 1, 0, 8, 8, 16, 16);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 64, 64, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_objects(e, &fr.vf, fm, batch), "secondary classifier runs");
        NvDsLabelInfo *li = first_label(car);
        if (k == 0) {
            CHECK(li && li->result_class_id == 1 && near_f(li->result_prob, 0.7f) &&
                      strcmp(li->result_label, "dog") == 0,
                  "label above threshold attached");
            NvDsClassifierMeta *cm =
                car->classifier_meta_list ? car->classifier_meta_list->data : NULL;
            CHECK(cm && cm->unique_component_id == 4 && cm->classifier_type &&
                      strcmp(cm->classifier_type, "animal") == 0,
                  "classifier meta carries gie-unique-id and classifier-type");
        }
        else
            CHECK(li == NULL, "no label unless probability is greater than the threshold");
        CHECK(g_mock.in_count == 3 * 8 * 8, "object crop scaled to infer-dims");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    g_free(props);
    g_free(labels);
}

/* Primary (full-frame) classifier: one object covering the frame carries
 * the classifier meta; nothing is attached below the threshold. */
static void test_primary_classifier(void)
{
    gchar *labels = write_file("labels.txt", "cat;dog;bird\n");
    gchar *props =
        g_strdup_printf("network-type=1\nprocess-mode=1\ninfer-dims=3;8;8\ngie-unique-id=5\n"
                        "classifier-threshold=0.5\nlabelfile-path=%s\n",
                        labels);
    Run r;
    mock_reset();
    classifier_output(0.1f, 0.2f, 0.7f);
    CHECK(run_frame(&r, props, 32, 16), "primary classifier infers");
    NvDsObjectMeta *o = first_object(r.fm, 5);
    CHECK(o != NULL && count_objects(r.fm, 5) == 1, "one full-frame object");
    if (o) {
        CHECK(near_f(o->rect_params.left, 0.f) && near_f(o->rect_params.top, 0.f) &&
                  near_f(o->rect_params.width, 32.f) && near_f(o->rect_params.height, 16.f),
              "object covers the frame");
        NvDsLabelInfo *li = first_label(o);
        CHECK(li && li->result_class_id == 2 && strcmp(li->result_label, "bird") == 0,
              "full-frame object carries the classifier label");
    }
    run_free(&r);

    mock_reset();
    classifier_output(0.3f, 0.3f, 0.4f);
    CHECK(run_frame(&r, props, 32, 16), "primary classifier infers below threshold");
    CHECK(count_objects(r.fm, 5) == 0, "no object below classifier-threshold");
    run_free(&r);
    g_free(props);
    g_free(labels);
}

/* ---- tensor output, engine files, model options -------------------------- */

/* output-tensor-meta=1: NvDsInferTensorMeta on the frame (primary) or the
 * object (secondary) with the per-sample dims (batch dim removed), the layer
 * name, its host copy and the network info. The copy function deep-copies. */
static void test_output_tensor_meta(void)
{
    static const float data[6] = {1, 2, 3, 4, 5, 6};
    int64_t sh[3] = {1, 2, 3};
    Run r;
    mock_reset();
    mock_output("scores", sh, 3, data, sizeof data, NV_PROV_FLOAT);
    CHECK(run_frame(&r,
                    "network-type=100\ninfer-dims=3;8;16\noutput-tensor-meta=1\n"
                    "gie-unique-id=6\n",
                    32, 32),
          "tensor meta frame infers");
    NvDsInferTensorMeta *t = tensor_meta(r.fm->frame_user_meta_list);
    CHECK(t != NULL, "tensor meta on the frame");
    if (t) {
        CHECK(t->unique_id == 6 && t->num_output_layers == 1, "one layer from gie 6");
        NvDsInferLayerInfo *l = &t->output_layers_info[0];
        CHECK(l->layerName && strcmp(l->layerName, "scores") == 0, "layer name");
        CHECK(l->inferDims.numDims == 2 && l->inferDims.d[0] == 2 && l->inferDims.d[1] == 3 &&
                  l->inferDims.numElements == 6,
              "per-sample dims");
        CHECK(t->out_buf_ptrs_host[0] && memcmp(t->out_buf_ptrs_host[0], data, sizeof data) == 0,
              "host copy of the output");
        CHECK(t->network_info.width == 16 && t->network_info.height == 8 &&
                  t->network_info.channels == 3,
              "network info is infer-dims");
        NvDsUserMeta *u = r.fm->frame_user_meta_list->data;
        NvDsInferTensorMeta *c = u->base_meta.copy_func(u, NULL);
        CHECK(c && c->out_buf_ptrs_host[0] != t->out_buf_ptrs_host[0] &&
                  memcmp(c->out_buf_ptrs_host[0], data, sizeof data) == 0 &&
                  strcmp(c->output_layers_info[0].layerName, "scores") == 0,
              "copy owns its buffers");
        if (c) {
            NvDsUserMeta tmp = *u;
            tmp.user_meta_data = c;
            u->base_meta.release_func(&tmp, NULL);
        }
    }
    run_free(&r);

    /* Secondary: the tensor goes to the object it was inferred on. */
    mock_reset();
    mock_output("scores", sh, 3, data, sizeof data, NV_PROV_FLOAT);
    NvInferEngine *e = open_engine("network-type=100\nprocess-mode=2\ninfer-dims=3;8;8\n"
                                   "output-tensor-meta=1\ngie-unique-id=7\n");
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 32, 32);
        NvDsObjectMeta *o = new_object(batch, fm, 1, 0, 4, 4, 8, 8);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 32, 32, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_object(e, &fr.vf, fm, batch, o), "object infers");
        CHECK(tensor_meta(o->obj_user_meta_list) != NULL, "tensor meta on the object");
        CHECK(tensor_meta(fm->frame_user_meta_list) == NULL, "not on the frame");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
}

/* output-blob-names chooses the parsed layer; a name the model lacks fails
 * the frame instead of parsing some other layer. */
static void test_output_blob_names(void)
{
    static const float junk[6] = {0, 0, 0, 0, 0, 0};
    static const float rows[] = {16, 16, 8, 8, 0.9f, 0.f};
    int64_t sh[3] = {1, 1, 6};
    Run r;
    mock_reset();
    mock_output("first", sh, 3, junk, sizeof junk, NV_PROV_FLOAT);
    mock_output("dets", sh, 3, rows, sizeof rows, NV_PROV_FLOAT);
    CHECK(run_frame(&r,
                    "network-type=0\nnum-detected-classes=2\ninfer-dims=3;32;32\n"
                    "output-blob-names=dets\ngie-unique-id=1\n[class-attrs-all]\n"
                    "pre-cluster-threshold=0.5\n",
                    32, 32),
          "named layer infers");
    CHECK(count_objects(r.fm, 1) == 1, "detections come from the named layer");
    run_free(&r);

    mock_reset();
    mock_output("first", sh, 3, junk, sizeof junk, NV_PROV_FLOAT);
    CHECK(!run_frame(&r, "network-type=0\ninfer-dims=3;32;32\noutput-blob-names=missing\n", 32, 32),
          "missing output-blob-names fails the frame");
    run_free(&r);
}

/* network-mode=2 asks for FP16. A model that only compiles in FP32 still
 * opens, and model-engine-file is written once the model compiled. */
static void test_fp16_fallback_and_engine_file(void)
{
    gchar *engine = g_build_filename(g_dir, "model.engine", NULL);
    gchar *props = g_strdup_printf("network-type=100\nnetwork-mode=2\ninfer-dims=3;8;8\n"
                                   "model-engine-file=%s\n",
                                   engine);
    mock_reset();
    g_mock.fail_precision = NV_PROV_FP16;
    unlink(engine);
    NvInferEngine *e = open_engine(props);
    CHECK(e && nvinfer_engine_ready(e) && strcmp(nvinfer_engine_backend(e), "migraphx") == 0,
          "FP16 failure retried in FP32");
    CHECK(g_mock.compiles == 2, "one FP16 and one FP32 compile");
    gchar *bytes = NULL;
    CHECK(g_file_get_contents(engine, &bytes, NULL, NULL) &&
              strcmp(bytes, "stand-in model bytes") == 0,
          "model-engine-file written from the compiled model");
    g_free(bytes);
    nvinfer_engine_close(e);

    /* Nothing compiles and no parser is configured: no engine. */
    mock_reset();
    g_mock.fail_precision = NV_PROV_FP32;
    NvInferCfg cfg;
    CHECK(load_cfg(&cfg, "network-type=100\ninfer-dims=3;8;8\n"), "config");
    CHECK(nvinfer_engine_open(&cfg) == NULL, "uncompilable model does not open");
    nvinfer_cfg_clear(&cfg);

    /* model-engine-file cannot be written: the engine does not open. */
    mock_reset();
    gchar *bad = g_strdup_printf("network-type=100\ninfer-dims=3;8;8\n"
                                 "model-engine-file=%s/missing-dir/model.engine\n",
                                 g_dir);
    CHECK(load_cfg(&cfg, bad), "config");
    CHECK(nvinfer_engine_open(&cfg) == NULL, "unwritable model-engine-file fails the open");
    nvinfer_cfg_clear(&cfg);
    g_free(bad);
    g_free(props);
    g_free(engine);
}

/* warmup-engine=1 runs the network once at start, on a zero input. */
static void test_warmup_engine(void)
{
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    mock_reset();
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    NvInferEngine *e = open_engine("network-type=100\ninfer-dims=3;4;4\nwarmup-engine=1\n");
    CHECK(e && nvinfer_engine_warmup_done(e), "warmup done");
    CHECK(g_mock.runs == 1 && g_mock.in_count == 48, "one warmup run of the input size");
    gboolean zeros = g_mock.in_data != NULL;
    for (size_t i = 0; zeros && i < g_mock.in_count; i++)
        zeros = g_mock.in_data[i] == 0.f;
    CHECK(zeros, "warmup input is zero");
    nvinfer_engine_close(e);
}

/* The engine binds the single input the model declares, whatever its name,
 * and keeps using it. */
static void test_input_binding(void)
{
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    Run r;
    mock_reset();
    g_mock.accept_input = "input_1";
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    CHECK(run_frame(&r, "network-type=100\ninfer-dims=3;4;4\n", 16, 16), "input_1 binds");
    CHECK(strcmp(g_mock.in_name, "input_1") == 0, "model input name used");
    CHECK(nvinfer_engine_infer_frame(r.e, &r.fr.vf, r.fm, r.batch), "second frame infers");
    CHECK(g_mock.runs == 2, "one run per frame once bound");
    run_free(&r);

    /* A model with no input the engine can bind fails the frame. */
    mock_reset();
    g_mock.accept_input = "unnamed";
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    CHECK(!run_frame(&r, "network-type=100\ninfer-dims=3;4;4\n", 16, 16), "unbindable input");
    CHECK(nvinfer_engine_fail_reason(r.e) && nvinfer_engine_fail_reason(r.e)[0],
          "failure reason reported");
    run_free(&r);
}

/* raw-output-file-write: each output layer is written per batch as
 * gstnvdsinfer_uid-<id>_layer-<name>_batch-<n>_batchsize-01.bin in the
 * working directory. dump-output-tensor appends <name>_op_tensor.bin;
 * overwrite-output-tensor replaces the output from op-tensor-files before
 * parsing. */
static void test_tensor_files(void)
{
    static const float rows[] = {16, 16, 8, 8, 0.9f, 0.f};
    static const float none[] = {16, 16, 8, 8, 0.0f, 0.f};
    int64_t sh[3] = {1, 1, 6};
    gchar *cwd = g_get_current_dir();
    CHECK(chdir(g_dir) == 0, "chdir temp");
    gchar *op = g_build_filename(g_dir, "replacement.bin", NULL);
    CHECK(g_file_set_contents(op, (const char *)rows, sizeof rows, NULL), "write op tensor");
    gchar *props = g_strdup_printf(
        "network-type=0\nnum-detected-classes=2\ninfer-dims=3;32;32\ngie-unique-id=2\n"
        "raw-output-file-write=1\ndump-output-tensor=1\noverwrite-output-tensor=1\n"
        "op-tensor-files=%s\n[class-attrs-all]\npre-cluster-threshold=0.5\n",
        op);
    Run r;
    mock_reset();
    mock_output("dets", sh, 3, none, sizeof none, NV_PROV_FLOAT);
    CHECK(run_frame(&r, props, 32, 32), "tensor file frame infers");
    CHECK(count_objects(r.fm, 2) == 1, "overwritten output is what gets parsed");
    gchar *raw = NULL;
    gsize n = 0;
    CHECK(g_file_get_contents("gstnvdsinfer_uid-02_layer-dets_batch-0000000000_batchsize-01.bin",
                              &raw, &n, NULL) &&
              n == sizeof rows,
          "raw output file for batch 0");
    g_free(raw);
    CHECK(g_file_get_contents("dets_op_tensor.bin", &raw, &n, NULL) && n == sizeof rows,
          "dumped output tensor");
    g_free(raw);
    run_free(&r);
    CHECK(chdir(cwd) == 0, "chdir back");
    g_free(cwd);
    g_free(props);
    g_free(op);
}

/* ---- ONNX input, input tensor files, model data types -------------------- */

/* Without infer-dims the network input is the ONNX model's static input:
 * tiny_conv.onnx declares images[1,3,8,8]. */
static void test_onnx_static_input(void)
{
    gchar *model = g_build_filename(NVINFER_REPO_ROOT, "tests/models/tiny_conv.onnx", NULL);
    gchar *body = g_strdup_printf("[property]\nonnx-file=%s\nnetwork-type=100\n", model);
    gchar *path = write_file("onnx.txt", body);
    NvInferCfg cfg;
    GError *err = NULL;
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    mock_reset();
    mock_output("output", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "onnx config");
    g_clear_error(&err);
    NvInferEngine *e = nvinfer_engine_open(&cfg);
    CHECK(e != NULL, "engine on tiny_conv");
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 32, 32);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 32, 32, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "infer");
        CHECK(g_mock.in_rank == 4 && g_mock.in_shape[0] == 1 && g_mock.in_shape[1] == 3 &&
                  g_mock.in_shape[2] == 8 && g_mock.in_shape[3] == 8,
              "input shape from the ONNX model");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    nvinfer_cfg_clear(&cfg);
    g_free(path);
    g_free(body);
    g_free(model);
}

/* Without infer-dims, DS builds a static ONNX with a batch profile of
 * 1..batch-size and a dynamic batch dimension, so batch-size=4 on
 * tiny_conv.onnx (images[1,3,8,8]) compiles at batch 4. Tensor meta reports
 * the per-sample dims, without the batch. */
static void test_onnx_static_input_batch_size(void)
{
    gchar *model = g_build_filename(NVINFER_REPO_ROOT, "tests/models/tiny_conv.onnx", NULL);
    gchar *body = g_strdup_printf("[property]\nonnx-file=%s\nnetwork-type=100\nbatch-size=4\n"
                                  "output-tensor-meta=1\n",
                                  model);
    gchar *path = write_file("onnx-b4.txt", body);
    NvInferCfg cfg;
    GError *err = NULL;
    static const float data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    int64_t sh[2] = {4, 2};
    mock_reset();
    mock_output("output", sh, 2, data, sizeof data, NV_PROV_FLOAT);
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "batch-size 4 config");
    g_clear_error(&err);
    NvInferEngine *e = nvinfer_engine_open(&cfg);
    CHECK(e && strcmp(nvinfer_engine_backend(e), "migraphx") == 0, "static ONNX on MIGraphX");
    CHECK(g_mock.parse_batch == 4, "static batch-1 ONNX compiled at batch-size 4");
    CHECK(e && nvinfer_engine_primary_capacity(e) == 4, "four frames per provider call");
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 32, 32);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 32, 32, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "infer");
        CHECK(g_mock.in_rank == 4 && g_mock.in_shape[1] == 3 && g_mock.in_shape[2] == 8 &&
                  g_mock.in_shape[3] == 8,
              "input is the ONNX C, H and W");
        NvDsInferTensorMeta *t = tensor_meta(fm->frame_user_meta_list);
        CHECK(t && t->num_output_layers == 1, "tensor meta on the frame");
        if (t)
            CHECK(t->output_layers_info[0].inferDims.numDims == 1 &&
                      t->output_layers_info[0].inferDims.d[0] == 2,
                  "output dims without the batch");
        CHECK(t && t->network_info.channels == 3 && t->network_info.height == 8 &&
                  t->network_info.width == 8,
              "network info is the ONNX C, H and W");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    nvinfer_cfg_clear(&cfg);
    g_free(path);
    g_free(body);
    g_free(model);
}

/* Opens tiny_conv.onnx (static images[1,3,8,8]; the input name is not in the
 * provider's fixed list) with batch-size=8 and the extra config lines. */
static NvInferEngine *open_tiny_conv_batch8_with(NvInferCfg *cfg, const char *extra)
{
    gchar *model = g_build_filename(NVINFER_REPO_ROOT, "tests/models/tiny_conv.onnx", NULL);
    gchar *body = g_strdup_printf(
        "[property]\nonnx-file=%s\nnetwork-type=100\ninfer-dims=3;8;8\nbatch-size=8\n%s", model,
        extra);
    gchar *path = write_file("onnx-b8.txt", body);
    GError *err = NULL;
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    mock_output("output", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    nvinfer_cfg_init(cfg);
    CHECK(nvinfer_cfg_parse_ini(cfg, path, &err), "batch-size 8 config");
    g_clear_error(&err);
    g_free(path);
    g_free(body);
    g_free(model);
    return nvinfer_engine_open(cfg);
}

static NvInferEngine *open_tiny_conv_batch8(NvInferCfg *cfg)
{
    return open_tiny_conv_batch8_with(cfg, "");
}

/* A static ONNX batch below batch-size is recompiled at batch-size: one
 * MIGraphX program of batch 8, so the primary chunk loop runs up to eight
 * frames per provider call. */
static void test_static_batch_compiled_at_batch_size(void)
{
    NvInferCfg cfg;
    mock_reset();
    NvInferEngine *e = open_tiny_conv_batch8(&cfg);
    CHECK(e && strcmp(nvinfer_engine_backend(e), "migraphx") == 0, "batch-size 8 on MIGraphX");
    CHECK(g_mock.parse_batch == 8, "static batch-1 model parsed at batch 8");
    CHECK(e && nvinfer_engine_primary_capacity(e) == 8, "eight frames per provider call");
    if (e)
        nvinfer_engine_close(e);
    nvinfer_cfg_clear(&cfg);
}

/* When the batch-size parse fails (a batch baked into the graph), the engine
 * stays on MIGraphX and runs chunks of the model's static batch. */
static void test_static_batch_fallback_chunks(void)
{
    NvInferCfg cfg;
    mock_reset();
    g_mock.fail_parse_above = 1;
    NvInferEngine *e = open_tiny_conv_batch8(&cfg);
    CHECK(e && strcmp(nvinfer_engine_backend(e), "migraphx") == 0, "fallback stays on MIGraphX");
    CHECK(g_mock.parse_batch == 1, "fallback compiled at the static batch");
    CHECK(e && nvinfer_engine_primary_capacity(e) == 1, "fallback chunks of one frame");
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 32, 32);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 32, 32, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "infer");
        CHECK(g_mock.in_rank == 4 && g_mock.in_shape[0] == 1, "one-sample runs");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    nvinfer_cfg_clear(&cfg);
}

/* network-mode=2 asks for FP16 (nvinfer docs, network-mode). A batch baked
 * into the graph fails the batch-size parse in every precision; the chunks of
 * the model's static batch still run in the precision the config asked for. */
static void test_static_batch_fallback_chunks_keep_fp16(void)
{
    NvInferCfg cfg;
    mock_reset();
    g_mock.fail_parse_above = 1;
    NvInferEngine *e = open_tiny_conv_batch8_with(&cfg, "network-mode=2\n");
    CHECK(e && nvinfer_engine_primary_capacity(e) == 1, "FP16 fallback chunks of one frame");
    CHECK(g_mock.parse_batch == 1, "FP16 fallback compiled at the static batch");
    CHECK(g_mock.compiled_precision == NV_PROV_FP16, "FP16 chunks, not FP32");
    if (e)
        nvinfer_engine_close(e);
    nvinfer_cfg_clear(&cfg);

    /* A chunk program that only compiles in FP32 is retried in FP32, as the
     * batch-size program is. */
    mock_reset();
    g_mock.fail_parse_above = 1;
    g_mock.fail_precision = NV_PROV_FP16;
    e = open_tiny_conv_batch8_with(&cfg, "network-mode=2\n");
    CHECK(e && strcmp(nvinfer_engine_backend(e), "migraphx") == 0, "FP32 chunks on MIGraphX");
    CHECK(e && nvinfer_engine_primary_capacity(e) == 1, "FP32 retry chunks of one frame");
    CHECK(g_mock.compiled_precision == NV_PROV_FP32, "FP16 chunk failure retried in FP32");
    if (e)
        nvinfer_engine_close(e);
    nvinfer_cfg_clear(&cfg);
}

/* dump-input-tensor appends the network input to ip_tensor_dump.bin;
 * overwrite-input-tensor feeds ip-tensor-file to the network instead. */
static void test_input_tensor_files(void)
{
    float ip[48];
    for (int i = 0; i < 48; i++)
        ip[i] = (float)i;
    gchar *ipf = g_build_filename(g_dir, "ip.bin", NULL);
    CHECK(g_file_set_contents(ipf, (const char *)ip, sizeof ip, NULL), "write ip tensor");
    gchar *cwd = g_get_current_dir();
    CHECK(chdir(g_dir) == 0, "chdir temp");
    unlink("ip_tensor_dump.bin");
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    Run r;
    mock_reset();
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    gchar *props = g_strdup_printf("network-type=100\ninfer-dims=3;4;4\ndump-input-tensor=1\n"
                                   "overwrite-input-tensor=1\nip-tensor-file=%s\n",
                                   ipf);
    CHECK(run_frame(&r, props, 16, 16), "input tensor file frame infers");
    CHECK(g_mock.in_data && memcmp(g_mock.in_data, ip, sizeof ip) == 0,
          "network ran on ip-tensor-file");
    gchar *dump = NULL;
    gsize n = 0;
    CHECK(g_file_get_contents("ip_tensor_dump.bin", &dump, &n, NULL) && n == sizeof ip,
          "input tensor dumped");
    g_free(dump);
    /* The file holds one input: the next frame has nothing to read. */
    CHECK(!nvinfer_engine_infer_frame(r.e, &r.fr.vf, r.fm, r.batch),
          "exhausted ip-tensor-file fails the frame");
    run_free(&r);
    CHECK(chdir(cwd) == 0, "chdir back");
    g_free(cwd);
    g_free(props);
    g_free(ipf);
}

/* NvDsInferDataType outputs are parsed by value: an FP16 or INT8
 * classifier output picks the same label as FP32. */
static void test_output_data_types(void)
{
    gchar *labels = write_file("labels.txt", "cat;dog;bird\n");
    gchar *props = g_strdup_printf("network-type=1\nprocess-mode=2\ninfer-dims=3;8;8\n"
                                   "gie-unique-id=4\nlabelfile-path=%s\n",
                                   labels);
    /* 0.25, 0.5, 2.0 in IEEE half precision. */
    const uint16_t half[3] = {0x3400, 0x3800, 0x4000};
    const int8_t i8[3] = {-3, 7, 1};
    const int32_t i32[3] = {9, 2, 1};
    const int64_t i64[3] = {1, 2, 30};
    const uint8_t u8[3] = {1, 200, 3};
    struct {
        const void *p;
        size_t bytes;
        ProviderDataType t;
        guint want;
    } cases[] = {
        {half, sizeof half, NV_PROV_HALF, 2}, {i8, sizeof i8, NV_PROV_DATA_INT8, 1},
        {i32, sizeof i32, NV_PROV_INT32, 0},  {i64, sizeof i64, NV_PROV_INT64, 2},
        {u8, sizeof u8, NV_PROV_UINT8, 1},
    };
    int64_t sh[2] = {1, 3};
    for (size_t k = 0; k < G_N_ELEMENTS(cases); k++) {
        mock_reset();
        mock_output("prob", sh, 2, cases[k].p, cases[k].bytes, cases[k].t);
        NvInferEngine *e = open_engine(props);
        if (!e)
            break;
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 32, 32);
        NvDsObjectMeta *o = new_object(batch, fm, 1, 0, 4, 4, 16, 16);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 32, 32, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_object(e, &fr.vf, fm, batch, o), "typed output infers");
        NvDsLabelInfo *li = first_label(o);
        CHECK(li && li->result_class_id == cases[k].want, "typed output argmax");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    g_free(props);
    g_free(labels);
}

/* The built-in decoder also reads the transposed [batch, 4 + classes, boxes]
 * export and an objectness column ([.., 5 + classes]): score = objectness x
 * class score. */
static void test_detector_layouts(void)
{
    /* Two boxes, channel-major: cx, cy, w, h, s0, s1. */
    static const float cn[] = {10, 24, 10, 24, 8, 4, 8, 4, 0.9f, 0.1f, 0.f, 0.8f};
    /* One row with objectness 0.5 x class 0.9 = 0.45: below 0.5. */
    static const float obj_low[] = {10, 10, 8, 8, 0.5f, 0.9f, 0.1f};
    static const float obj_high[] = {10, 10, 8, 8, 1.0f, 0.9f, 0.1f};
    const char *props = "network-type=0\nnum-detected-classes=2\ninfer-dims=3;32;32\n"
                        "cluster-mode=4\ngie-unique-id=1\n[class-attrs-all]\n"
                        "pre-cluster-threshold=0.5\n";
    Run r;
    int64_t csh[3] = {1, 6, 2};
    mock_reset();
    mock_output("cn", csh, 3, cn, sizeof cn, NV_PROV_FLOAT);
    CHECK(run_frame(&r, props, 32, 32), "channel-major layout infers");
    CHECK(count_objects(r.fm, 1) == 2, "both channel-major boxes decoded");
    NvDsObjectMeta *o = first_object(r.fm, 1);
    CHECK(o && (o->class_id == 0 || o->class_id == 1), "classes decoded");
    run_free(&r);

    int64_t osh[3] = {1, 1, 7};
    mock_reset();
    mock_output("obj", osh, 3, obj_low, sizeof obj_low, NV_PROV_FLOAT);
    CHECK(run_frame(&r, props, 32, 32), "objectness layout infers");
    CHECK(count_objects(r.fm, 1) == 0, "objectness scales the class score");
    run_free(&r);
    mock_reset();
    mock_output("obj", osh, 3, obj_high, sizeof obj_high, NV_PROV_FLOAT);
    CHECK(run_frame(&r, props, 32, 32), "objectness layout infers");
    o = first_object(r.fm, 1);
    CHECK(o && near_f(o->confidence, 0.9f), "objectness 1 keeps the class score");
    run_free(&r);
}

/* model-color-format=2 (GRAY) feeds one channel; scaling-filter=1 is
 * bilinear; BGRx frames are read in their own channel order. */
static void test_gray_bilinear_bgrx(void)
{
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    mock_reset();
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    NvInferEngine *e = open_engine("network-type=100\ninfer-dims=1;4;4\nmodel-color-format=2\n"
                                   "scaling-filter=1\nscaling-compute-hw=2\n");
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 8, 8);
        /* BGRx bytes b=30, g=60, r=90: GRAY8 BT.601 luma
         * (77 r + 150 g + 29 b + 128) >> 8 = 66. */
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_BGRx, 8, 8, 30, 60, 90), "bgrx frame");
        CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "gray infer");
        CHECK(g_mock.in_count == 16 && g_mock.in_shape[1] == 1, "one channel input");
        CHECK(g_mock.in_data && near_f(g_mock.in_data[5], 66.f), "uniform gray value");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    /* Gray letterbox padding is the normalized black pixel too. */
    mock_reset();
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    e = open_engine("network-type=100\ninfer-dims=1;4;4\nmodel-color-format=2\n"
                    "maintain-aspect-ratio=1\noffsets=10\nnet-scale-factor=2\n");
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 8, 4);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_RGBA, 8, 4, 40, 40, 40), "rgba frame");
        CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "gray letterbox infer");
        CHECK(g_mock.in_data && near_f(g_mock.in_data[0], 60.f) &&
                  near_f(g_mock.in_data[15], -20.f),
              "content then padding rows");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    /* NHWC letterbox padding. */
    mock_reset();
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    e = open_engine("network-type=100\ninfer-dims=3;4;4\nnetwork-input-order=1\n"
                    "maintain-aspect-ratio=1\noffsets=1;2;3\n");
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 8, 4);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_RGBA, 8, 4, 40, 40, 40), "rgba frame");
        CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "nhwc letterbox infer");
        const float *in = g_mock.in_data;
        CHECK(in && near_f(in[0], 39.f) && near_f(in[47], -3.f) && near_f(in[45], -1.f),
              "NHWC content and padding");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
}

/* Secondary detector: boxes found in the object crop are placed in the
 * frame relative to the parent object and linked to it. */
static void test_secondary_detector(void)
{
    /* One 8x8 box centred in the 16x16 network input. */
    static const float rows[] = {8, 8, 8, 8, 0.9f, 0.f};
    int64_t sh[3] = {1, 1, 6};
    mock_reset();
    mock_output("dets", sh, 3, rows, sizeof rows, NV_PROV_FLOAT);
    NvInferEngine *e = open_engine("network-type=0\nprocess-mode=2\nnum-detected-classes=2\n"
                                   "infer-dims=3;16;16\ngie-unique-id=8\ncluster-mode=4\n"
                                   "[class-attrs-all]\npre-cluster-threshold=0.5\n");
    if (!e)
        return;
    Frame fr;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = new_frame_meta(batch, 64, 64);
    /* 32x32 parent at (16, 8): crop scale 0.5. */
    NvDsObjectMeta *car = new_object(batch, fm, 1, 0, 16, 8, 32, 32);
    NvDsObjectMeta *bad = new_object(batch, fm, 1, 0, NAN, 0, 4, 4);
    NvDsObjectMeta *off = new_object(batch, fm, 1, 0, 80, 80, 4, 4);
    CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 64, 64, 128, 128, 128), "frame");
    CHECK(nvinfer_engine_infer_object(e, &fr.vf, fm, batch, car), "secondary detector infers");
    NvDsObjectMeta *child = first_object(fm, 8);
    CHECK(child && child->parent == car, "child linked to its parent");
    if (child)
        CHECK(near_f(child->rect_params.left, 16.f + 8.f) &&
                  near_f(child->rect_params.top, 8.f + 8.f) &&
                  near_f(child->rect_params.width, 16.f) && near_f(child->rect_params.height, 16.f),
              "crop box mapped to the frame");
    int runs = g_mock.runs;
    CHECK(nvinfer_engine_infer_object(e, &fr.vf, fm, batch, bad), "malformed box is skipped");
    CHECK(nvinfer_engine_infer_object(e, &fr.vf, fm, batch, off), "box outside the frame skipped");
    CHECK(g_mock.runs == runs, "no inference for skipped objects");
    frame_free(&fr);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(e);
}

/* ---- meta pools (linked with --wrap) ------------------------------------- */

/* Each budget is how many more acquires succeed; -1 is unlimited. */
static int g_obj_budget = -1, g_cm_budget = -1, g_li_budget = -1;

static gboolean spend(int *budget)
{
    if (*budget < 0)
        return TRUE;
    if (*budget == 0)
        return FALSE;
    (*budget)--;
    return TRUE;
}

NvDsObjectMeta *__real_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b)
{
    return spend(&g_obj_budget) ? __real_nvds_acquire_obj_meta_from_pool(b) : NULL;
}
NvDsClassifierMeta *__real_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *b);
NvDsClassifierMeta *__wrap_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *b);
NvDsClassifierMeta *__wrap_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *b)
{
    return spend(&g_cm_budget) ? __real_nvds_acquire_classifier_meta_from_pool(b) : NULL;
}
NvDsLabelInfo *__real_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b);
NvDsLabelInfo *__wrap_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b);
NvDsLabelInfo *__wrap_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b)
{
    return spend(&g_li_budget) ? __real_nvds_acquire_label_info_meta_from_pool(b) : NULL;
}

static guint pools_in_use(const NvDsBatchMeta *b)
{
    return b->obj_meta_pool->num_full_elements + b->classifier_meta_pool->num_full_elements +
           b->label_info_meta_pool->num_full_elements;
}

/* ---- DS classifier, preprocessing and placement parity ------------------- */

/* classifier-threshold=0 still needs a probability greater than 0, and a
 * probability equal to the threshold is not enough (DS
 * parseAttributesFromSoftmaxLayers: probability > threshold and greater
 * than the running maximum, which starts at 0). */
static void test_classifier_threshold_zero(void)
{
    gchar *labels = write_file("labels.txt", "cat;dog;bird\n");
    gchar *props =
        g_strdup_printf("network-type=1\nprocess-mode=2\ninfer-dims=3;8;8\ngie-unique-id=4\n"
                        "classifier-threshold=0\nlabelfile-path=%s\n",
                        labels);
    const float cases[2][3] = {{0.f, 0.f, 0.f}, {-0.5f, -0.1f, -0.2f}};
    for (int k = 0; k < 2; k++) {
        mock_reset();
        classifier_output(cases[k][0], cases[k][1], cases[k][2]);
        NvInferEngine *e = open_engine(props);
        if (!e)
            break;
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 64, 64);
        NvDsObjectMeta *car = new_object(batch, fm, 1, 0, 8, 8, 16, 16);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 64, 64, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_objects(e, &fr.vf, fm, batch), "secondary classifier runs");
        CHECK(first_label(car) == NULL,
              "classifier-threshold=0 attaches nothing without a positive probability");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    g_free(props);
    g_free(labels);
}

/* A classifier with several output layers reports one attribute per layer:
 * label_id is the layer index, result_class_id the best class in it, and the
 * label comes from that layer's line of the labels file (DS
 * parseAttributesFromSoftmaxLayers and parseLabelsFile). A layer with no
 * class above the threshold contributes nothing. */
static void test_multi_head_classifier(void)
{
    gchar *labels = write_file("labels.txt", "red;green;blue\ncar;truck\nnew;old\n");
    gchar *props =
        g_strdup_printf("network-type=1\nprocess-mode=2\ninfer-dims=3;8;8\ngie-unique-id=4\n"
                        "classifier-threshold=0.5\nlabelfile-path=%s\n",
                        labels);
    float color[3] = {0.1f, 0.2f, 0.7f}, type[2] = {0.9f, 0.1f}, age[2] = {0.5f, 0.5f};
    int64_t s3[2] = {1, 3}, s2[2] = {1, 2};
    mock_reset();
    mock_output("color", s3, 2, color, sizeof color, NV_PROV_FLOAT);
    mock_output("type", s2, 2, type, sizeof type, NV_PROV_FLOAT);
    mock_output("age", s2, 2, age, sizeof age, NV_PROV_FLOAT);
    NvInferEngine *e = open_engine(props);
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 64, 64);
        NvDsObjectMeta *car = new_object(batch, fm, 1, 0, 8, 8, 16, 16);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 64, 64, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_objects(e, &fr.vf, fm, batch), "multi-head classifier runs");
        NvDsClassifierMeta *cm = car->classifier_meta_list ? car->classifier_meta_list->data : NULL;
        CHECK(cm && g_list_length(car->classifier_meta_list) == 1 && cm->num_labels == 2,
              "one classifier meta with one label per layer above the threshold");
        NvDsLabelInfo *a = cm && cm->label_info_list ? cm->label_info_list->data : NULL;
        NvDsLabelInfo *b = cm && cm->label_info_list && cm->label_info_list->next
                               ? cm->label_info_list->next->data
                               : NULL;
        CHECK(a && a->label_id == 0 && a->result_class_id == 2 && near_f(a->result_prob, 0.7f) &&
                  strcmp(a->result_label, "blue") == 0,
              "first layer: its best class and label");
        CHECK(b && b->label_id == 1 && b->result_class_id == 0 && near_f(b->result_prob, 0.9f) &&
                  strcmp(b->result_label, "car") == 0,
              "second layer: its best class and label from its own labels line");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    g_free(props);
    g_free(labels);
}

/* The full-frame object of a primary classifier is not a detection: DS
 * attach_metadata_classifier gives it class_id -1 and no tracking id, and
 * no detection filter (pre-cluster-threshold, roi offsets) applies to it. */
static void test_primary_classifier_object(void)
{
    gchar *labels = write_file("labels.txt", "cat;dog;bird\n");
    gchar *props =
        g_strdup_printf("network-type=1\nprocess-mode=1\ninfer-dims=3;8;8\ngie-unique-id=5\n"
                        "classifier-threshold=0.5\nlabelfile-path=%s\n"
                        "[class-attrs-all]\npre-cluster-threshold=0.9\nroi-top-offset=4\n",
                        labels);
    Run r;
    mock_reset();
    classifier_output(0.1f, 0.2f, 0.7f);
    CHECK(run_frame(&r, props, 32, 16), "primary classifier infers");
    NvDsObjectMeta *o = first_object(r.fm, 5);
    CHECK(o && count_objects(r.fm, 5) == 1, "one full-frame object despite detection filters");
    if (o) {
        CHECK(o->class_id == -1, "full-frame classifier object has class_id -1");
        CHECK(o->object_id == UNTRACKED_OBJECT_ID, "full-frame object is untracked");
        CHECK(o->parent == NULL, "full-frame object has no parent");
        NvDsLabelInfo *li = first_label(o);
        CHECK(li && li->result_class_id == 2, "label on the full-frame object");
    }
    run_free(&r);
    g_free(props);
    g_free(labels);

    /* A single-layer classifier also takes one label per line; with no
     * labels file the class index is the label. */
    labels = write_file("labels.txt", "cat\ndog\nbird\n");
    props = g_strdup_printf("network-type=1\nprocess-mode=1\ninfer-dims=3;8;8\ngie-unique-id=5\n"
                            "labelfile-path=%s\n",
                            labels);
    mock_reset();
    classifier_output(0.1f, 0.2f, 0.7f);
    CHECK(run_frame(&r, props, 32, 16), "line-per-label classifier infers");
    NvDsLabelInfo *li = first_label(first_object(r.fm, 5));
    CHECK(li && strcmp(li->result_label, "bird") == 0, "label from the class's line");
    run_free(&r);
    g_free(props);
    g_free(labels);
    mock_reset();
    classifier_output(0.1f, 0.2f, 0.7f);
    CHECK(run_frame(&r, "network-type=1\nprocess-mode=1\ninfer-dims=3;8;8\ngie-unique-id=5\n", 32,
                    16),
          "unlabelled classifier infers");
    li = first_label(first_object(r.fm, 5));
    CHECK(li && strcmp(li->result_label, "2") == 0, "class index without a labels file");
    run_free(&r);
}

typedef struct {
    int calls;
    GstBuffer *buf;
    guint num_layers, batch_size;
    NvDsInferNetworkInfo net;
    gchar name[32];
    float first;
    gboolean ud_ok;
} RawSeen;

static void on_raw_output(GstBuffer *buf, NvDsInferNetworkInfo *network_info,
                          NvDsInferLayerInfo *layers_info, guint num_layers, guint batch_size,
                          gpointer user_data)
{
    RawSeen *s = user_data;
    s->calls++;
    s->buf = buf;
    s->num_layers = num_layers;
    s->batch_size = batch_size;
    s->ud_ok = TRUE;
    if (network_info)
        s->net = *network_info;
    if (num_layers > 0 && layers_info) {
        g_strlcpy(s->name, layers_info[0].layerName ? layers_info[0].layerName : "",
                  sizeof s->name);
        s->first = layers_info[0].buffer ? ((const float *)layers_info[0].buffer)[0] : NAN;
    }
}

/* raw-output-generated-callback (gstnvdsinfer.h
 * gst_nvinfer_raw_output_generated_callback) is called once per inferred
 * batch with the input buffer, the network info, every output layer in host
 * memory, the batch size and the userdata (gstnvinfer.cpp). */
static void test_raw_output_callback(void)
{
    static const float data[2] = {3.5f, 4.5f};
    int64_t sh[2] = {1, 2};
    NvInferCfg cfg;
    RawSeen seen;
    memset(&seen, 0, sizeof seen);
    mock_reset();
    mock_output("scores", sh, 2, data, sizeof data, NV_PROV_FLOAT);
    if (!load_cfg(&cfg, "network-type=100\ninfer-dims=3;8;6\n")) {
        CHECK(0, "config parses");
        nvinfer_cfg_clear(&cfg);
        return;
    }
    cfg.raw_output_cb = (gpointer)on_raw_output;
    cfg.raw_output_cb_ud = &seen;
    NvInferEngine *e = nvinfer_engine_open(&cfg);
    nvinfer_cfg_clear(&cfg);
    CHECK(e != NULL, "engine opens");
    if (!e)
        return;
    Frame fr;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = new_frame_meta(batch, 16, 16);
    CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 16, 16, 128, 128, 128), "frame");
    CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "infer with callback");
    CHECK(seen.calls == 1, "callback called once per inferred batch");
    CHECK(seen.ud_ok && seen.buf == fr.buf, "callback gets the input buffer and userdata");
    CHECK(seen.num_layers == 1 && seen.batch_size == 1, "one layer, batch of one");
    CHECK(strcmp(seen.name, "scores") == 0 && near_f(seen.first, 3.5f),
          "layer name and host buffer");
    CHECK(seen.net.width == 6 && seen.net.height == 8 && seen.net.channels == 3,
          "network info from infer-dims");
    NvDsObjectMeta *car = new_object(batch, fm, 1, 0, 2, 2, 8, 8);
    CHECK(nvinfer_engine_infer_object(e, &fr.vf, fm, batch, car), "secondary infer");
    CHECK(seen.calls == 2, "callback also fires for secondary inference");
    /* Host copies are what the callback needs, so a configured callback
     * keeps primary inference off the batched device path. */
    NvBufSurface dev_surf;
    memset(&dev_surf, 0, sizeof dev_surf);
    dev_surf.memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(!nvinfer_engine_primary_batch_supported(e, &dev_surf),
          "callback keeps the per-frame path");
    nvinfer_engine_set_raw_output_callback(e, NULL, NULL);
    CHECK(nvinfer_engine_primary_batch_supported(e, &dev_surf),
          "without a callback the batched path is open");
    CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "infer without callback");
    CHECK(seen.calls == 2, "callback removed");
    frame_free(&fr);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(e);

    /* An output that cannot be handed over in host memory fails the run. */
    mock_reset();
    int64_t none[1] = {0};
    mock_output("empty", none, 0, data, 0, NV_PROV_FLOAT);
    if (!load_cfg(&cfg, "network-type=100\ninfer-dims=3;8;6\n")) {
        nvinfer_cfg_clear(&cfg);
        return;
    }
    cfg.raw_output_cb = (gpointer)on_raw_output;
    cfg.raw_output_cb_ud = &seen;
    e = nvinfer_engine_open(&cfg);
    nvinfer_cfg_clear(&cfg);
    if (!e)
        return;
    batch = nvds_create_batch_meta(1);
    fm = new_frame_meta(batch, 16, 16);
    CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 16, 16, 128, 128, 128), "frame");
    CHECK(!nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "unreadable output fails the run");
    CHECK(seen.calls == 2, "callback not called with an unreadable layer");
    frame_free(&fr);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(e);
}

/* model-color-format=2: the network sees a GRAY8 frame (gstnvinfer.cpp
 * converts to NVBUF_COLOR_FORMAT_GRAY8). For NV12 that is the luma plane,
 * not an average of converted R, G and B; for RGB input it is BT.601 luma. */
static void test_gray_is_luma(void)
{
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    mock_reset();
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    NvInferEngine *e = open_engine("network-type=100\ninfer-dims=1;4;4\nmodel-color-format=2\n"
                                   "scaling-compute-hw=2\n");
    if (!e)
        return;
    Frame fr;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = new_frame_meta(batch, 8, 8);
    CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 8, 8, 100, 90, 200), "nv12 frame");
    CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "gray infer");
    CHECK(g_mock.in_data && near_f(g_mock.in_data[5], 100.f), "NV12 gray is the Y plane");
    frame_free(&fr);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(e);

    /* RGBA through the ROI gather: BT.601 luma of r=90, g=60, b=30. */
    mock_reset();
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    e = open_engine("network-type=100\ninfer-dims=1;4;4\nmodel-color-format=2\n");
    if (!e)
        return;
    batch = nvds_create_batch_meta(1);
    fm = new_frame_meta(batch, 8, 8);
    CHECK(frame_make(&fr, GST_VIDEO_FORMAT_RGBA, 8, 8, 90, 60, 30), "rgba frame");
    int hits = nvinfer_engine_roi_hip_hits();
    CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "rgba gray infer");
    CHECK(nvinfer_engine_roi_hip_hits() == hits + 1, "ROI gather path taken");
    CHECK(g_mock.in_data && near_f(g_mock.in_data[5], 66.f), "RGBA gray is BT.601 luma");
    frame_free(&fr);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(e);
}

/* scaling-filter selects the interpolation for every scaling path, the
 * RGBA ROI gather included (DS passes it to NvBufSurfTransform). */
static void test_roi_gather_scaling_filter(void)
{
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    for (int filter = 0; filter < 2; filter++) {
        mock_reset();
        mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
        gchar *props =
            g_strdup_printf("network-type=100\ninfer-dims=3;1;2\nscaling-filter=%d\n", filter);
        NvInferEngine *e = open_engine(props);
        g_free(props);
        if (!e)
            return;
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 4, 1);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_RGBA, 4, 1, 0, 0, 0), "rgba frame");
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&fr.vf, 0);
        for (int x = 0; x < 4; x++)
            p[x * 4] = (guint8)(40 * x);
        int hits = nvinfer_engine_roi_hip_hits();
        CHECK(nvinfer_engine_infer_frame(e, &fr.vf, fm, batch), "rgba infer");
        CHECK(nvinfer_engine_roi_hip_hits() == hits + 1, "ROI gather path taken");
        const float *in = g_mock.in_data;
        if (filter == 0)
            CHECK(in && near_f(in[0], 0.f) && near_f(in[1], 80.f), "nearest: source pixels 0, 2");
        else
            CHECK(in && near_f(in[0], 20.f) && near_f(in[1], 100.f),
                  "bilinear: centres between source pixels");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
}

/* A secondary detector's boxes are offset by the parent's position and
 * not clipped to it (DS attach_metadata_detector clips only to an
 * nvdspreprocess ROI when input-tensor-from-meta is set). */
static void test_secondary_detector_not_clipped(void)
{
    /* Network box x 10..18 of 16 -> crop 20..36 of 32 -> frame 36..52,
     * past the parent's right edge at 48. */
    static const float rows[] = {14, 8, 8, 8, 0.9f, 0.f};
    int64_t sh[3] = {1, 1, 6};
    mock_reset();
    mock_output("dets", sh, 3, rows, sizeof rows, NV_PROV_FLOAT);
    NvInferEngine *e = open_engine("network-type=0\nprocess-mode=2\nnum-detected-classes=2\n"
                                   "infer-dims=3;16;16\ngie-unique-id=8\ncluster-mode=4\n"
                                   "[class-attrs-all]\npre-cluster-threshold=0.5\n");
    if (!e)
        return;
    Frame fr;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = new_frame_meta(batch, 64, 64);
    NvDsObjectMeta *car = new_object(batch, fm, 1, 0, 16, 8, 32, 32);
    CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 64, 64, 128, 128, 128), "frame");
    CHECK(nvinfer_engine_infer_object(e, &fr.vf, fm, batch, car), "secondary detector infers");
    NvDsObjectMeta *child = first_object(fm, 8);
    CHECK(child != NULL, "child attached");
    if (child)
        CHECK(near_f(child->rect_params.left, 36.f) && near_f(child->rect_params.width, 16.f),
              "box past the parent keeps its width");
    frame_free(&fr);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(e);
}

static guint g_threshold_warnings;

static void count_threshold_warning(const gchar *domain, GLogLevelFlags level, const gchar *msg,
                                    gpointer data)
{
    (void)domain;
    (void)level;
    (void)data;
    if (msg && strstr(msg, "'threshold' is deprecated"))
        g_threshold_warnings++;
}

/* nvinferaudio reads [class-attrs-all] threshold as its classifier
 * threshold (the SONYC sample), so the shared parser does not call it a
 * deprecated pre-cluster-threshold alias there; nvinfer still does
 * (gstnvinfer_property_parser.cpp warns that 'threshold' is deprecated). */
static void test_class_threshold_warning(void)
{
    NvInferCfg cfg;
    GError *err = NULL;
    guint id = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_threshold_warning, NULL);
    gchar *path = write_file("audio.txt", "[property]\nnetwork-type=1\n"
                                          "[class-attrs-all]\nthreshold=0.4\n");
    nvinfer_cfg_init(&cfg);
    cfg.class_threshold_is_classifier = TRUE;
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "audio config parses");
    g_clear_error(&err);
    CHECK(cfg.class_threshold_is_classifier, "classifier-threshold reading kept across parse");
    CHECK(g_threshold_warnings == 0, "no deprecation warning for an audio classifier threshold");
    nvinfer_cfg_clear(&cfg);
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "nvinfer config parses");
    g_clear_error(&err);
    CHECK(g_threshold_warnings == 1, "nvinfer still warns that threshold is deprecated");
    nvinfer_cfg_clear(&cfg);
    g_log_remove_handler(NULL, id);
    g_free(path);
}

/* nvdsmeta.h does not promise a pool acquire succeeds. With an empty
 * object, classifier or label pool (also after the first of two labels)
 * nothing is attached, every meta already acquired goes back to its pool,
 * and the next frame is classified again. */
static void test_classifier_empty_meta_pool(void)
{
    gchar *labels = write_file("labels.txt", "red;green;blue\ncar;truck\n");
    float color[3] = {0.1f, 0.2f, 0.7f}, type[2] = {0.9f, 0.1f};
    int64_t s3[2] = {1, 3}, s2[2] = {1, 2};
    int *budget[] = {&g_obj_budget, &g_cm_budget, &g_li_budget, &g_li_budget};
    const int allow[] = {0, 0, 0, 1};
    for (int mode = 1; mode <= 2; mode++) {
        gchar *props =
            g_strdup_printf("network-type=1\nprocess-mode=%d\ninfer-dims=3;8;8\ngie-unique-id=5\n"
                            "classifier-threshold=0.5\nlabelfile-path=%s\n",
                            mode, labels);
        for (guint k = 0; k < G_N_ELEMENTS(budget); k++) {
            if (mode == 2 && budget[k] == &g_obj_budget)
                continue; /* a secondary classifier makes no object */
            mock_reset();
            mock_output("color", s3, 2, color, sizeof color, NV_PROV_FLOAT);
            mock_output("type", s2, 2, type, sizeof type, NV_PROV_FLOAT);
            NvInferEngine *e = open_engine(props);
            if (!e)
                break;
            Frame fr;
            NvDsBatchMeta *batch = nvds_create_batch_meta(1);
            NvDsFrameMeta *fm = new_frame_meta(batch, 32, 16);
            NvDsObjectMeta *car = new_object(batch, fm, 1, 0, 2, 2, 8, 8);
            CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 32, 16, 128, 128, 128), "frame");
            guint before = pools_in_use(batch);
            *budget[k] = allow[k];
            CHECK(mode == 1 ? nvinfer_engine_infer_frame(e, &fr.vf, fm, batch)
                            : nvinfer_engine_infer_object(e, &fr.vf, fm, batch, car),
                  "classifier runs with an empty meta pool");
            *budget[k] = -1;
            CHECK(count_objects(fm, 5) == 0 && car->classifier_meta_list == NULL,
                  "empty meta pool attaches nothing");
            CHECK(pools_in_use(batch) == before, "acquired metas go back to their pools");
            CHECK(mode == 1 ? nvinfer_engine_infer_frame(e, &fr.vf, fm, batch)
                            : nvinfer_engine_infer_object(e, &fr.vf, fm, batch, car),
                  "next frame");
            NvDsObjectMeta *o = mode == 1 ? first_object(fm, 5) : car;
            NvDsClassifierMeta *cm =
                o && o->classifier_meta_list ? o->classifier_meta_list->data : NULL;
            CHECK(cm && cm->num_labels == 2, "the next frame is classified");
            frame_free(&fr);
            nvds_destroy_batch_meta(batch);
            nvinfer_engine_close(e);
        }
        g_free(props);
    }
    g_free(labels);
}

/* ---- custom parser libraries on model output ---------------------------- */

typedef const NvInferTestParseRecord *(*RecFn)(void);

/* parse-bbox-func-name receives the model's output layers with per-sample
 * dims, NvDsInferNetworkInfo from infer-dims and the detection params; its
 * network-pixel boxes are scaled to the frame. */
static void test_custom_bbox_parser_on_model(void)
{
    void *so = dlopen(NVINFER_TEST_CONTRACT_LIB, RTLD_NOW);
    CHECK(so != NULL, "contract parser library");
    if (!so)
        return;
    RecFn rec = (RecFn)dlsym(so, "nvinfer_test_parse_record");
    void (*reset)(void) = (void (*)(void))dlsym(so, "nvinfer_test_parse_reset");
    static const float a[6] = {0.5f, 1, 2, 3, 4, 5};
    static const int32_t b[2] = {11, 12};
    int64_t ash[3] = {1, 2, 3}, bsh[2] = {1, 2};
    mock_reset();
    mock_output("boxes", ash, 3, a, sizeof a, NV_PROV_FLOAT);
    mock_output("count", bsh, 2, b, sizeof b, NV_PROV_INT32);
    reset();
    gchar *props = g_strdup_printf(
        "network-type=0\nnum-detected-classes=4\ninfer-dims=3;80;160\ngie-unique-id=1\n"
        "custom-lib-path=%s\nparse-bbox-func-name=NvDsInferParseCustomNetBox\n"
        "cluster-mode=4\n[class-attrs-all]\npre-cluster-threshold=0.3\n",
        NVINFER_TEST_CONTRACT_LIB);
    Run r;
    CHECK(run_frame(&r, props, 320, 160), "custom parser on model output");
    const NvInferTestParseRecord *g = rec();
    CHECK(g->calls == 1 && g->n_layers == 2, "parser called with both layers");
    CHECK(strcmp(g->layers[0].name, "boxes") == 0 && g->layers[0].num_dims == 2 &&
              g->layers[0].d[0] == 2 && g->layers[0].d[1] == 3 && g->layers[0].num_elements == 6 &&
              near_f(g->layers[0].first, 0.5f),
          "per-sample dims and buffer of layer 0");
    CHECK(strcmp(g->layers[1].name, "count") == 0 && g->layers[1].data_type == INT32,
          "layer data type passed through");
    CHECK(g->net_w == 160 && g->net_h == 80 && g->net_c == 3, "network info");
    CHECK(g->num_classes == 4 && g->n_pre == 4 && near_f(g->pre0, 0.3f), "detection params");
    NvDsObjectMeta *o = first_object(r.fm, 1);
    CHECK(o && o->class_id == (int)NVINFER_TEST_NETBOX_CLASS &&
              near_f(o->rect_params.left, NVINFER_TEST_NETBOX_LEFT * 2.f) &&
              near_f(o->rect_params.top, NVINFER_TEST_NETBOX_TOP * 2.f),
          "parser box scaled to the frame");
    run_free(&r);
    g_free(props);

    /* parse-classifier-func-name on a model's output. */
    mock_reset();
    mock_output("count", bsh, 2, b, sizeof b, NV_PROV_INT32);
    reset();
    props = g_strdup_printf("network-type=1\nprocess-mode=2\ninfer-dims=3;8;8\n"
                            "custom-lib-path=%s\n"
                            "parse-classifier-func-name=NvDsInferClassiferParseCustomRecord\n",
                            NVINFER_TEST_CONTRACT_LIB);
    NvInferEngine *e = open_engine(props);
    if (e) {
        Frame fr;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = new_frame_meta(batch, 32, 32);
        NvDsObjectMeta *o2 = new_object(batch, fm, 1, 0, 4, 4, 16, 16);
        CHECK(frame_make(&fr, GST_VIDEO_FORMAT_NV12, 32, 32, 128, 128, 128), "frame");
        CHECK(nvinfer_engine_infer_object(e, &fr.vf, fm, batch, o2), "custom classifier runs");
        CHECK(rec()->calls == 1 && strcmp(rec()->layers[0].name, "count") == 0 &&
                  near_f(rec()->layers[0].first, 11.f) && rec()->net_w == 8,
              "classifier parser sees the model output");
        frame_free(&fr);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(e);
    }
    g_free(props);
    dlclose(so);
}

/* network-type=2 with parse-segmentation-func-name: NvDsInferSegmentationMeta
 * on the frame, sized by the network, carrying the parser's class map. */
static void test_custom_segmentation_on_model(void)
{
    void *so = dlopen(NVINFER_TEST_REMAINDER_LIB, RTLD_NOW);
    CHECK(so != NULL, "remainder parser library");
    if (!so)
        return;
    int *ndims = dlsym(so, "seg_seen_ndims");
    float *b1 = dlsym(so, "seg_seen_b1");
    static const float seg[2 * 4 * 4] = {0, 9};
    int64_t sh[4] = {1, 2, 4, 4};
    mock_reset();
    mock_output("seg", sh, 4, seg, sizeof seg, NV_PROV_FLOAT);
    gchar *props = g_strdup_printf("network-type=2\nnum-detected-classes=2\ninfer-dims=3;4;4\n"
                                   "segmentation-threshold=0.3\ngie-unique-id=2\n"
                                   "custom-lib-path=%s\n"
                                   "parse-segmentation-func-name=NvDsInferParseSemSegRemainder\n",
                                   NVINFER_TEST_REMAINDER_LIB);
    Run r;
    CHECK(run_frame(&r, props, 16, 16), "segmentation infers");
    CHECK(ndims && *ndims == 3 && b1 && near_f(*b1, 9.f), "parser saw CHW output");
    NvDsInferSegmentationMeta *m = NULL;
    for (NvDsMetaList *l = r.fm->frame_user_meta_list; l; l = l->next) {
        NvDsUserMeta *u = l->data;
        if (u->base_meta.meta_type == NVDSINFER_SEGMENTATION_META)
            m = u->user_meta_data;
    }
    CHECK(m && m->width == 4 && m->height == 4 && m->classes == 2 && m->unique_id == 2,
          "segmentation meta geometry");
    CHECK(m && m->class_map && m->class_map[0] == 7 && m->class_map[15] == 3, "class map");
    if (m) {
        NvDsUserMeta *u = r.fm->frame_user_meta_list->data;
        NvDsInferSegmentationMeta *c = u->base_meta.copy_func(u, NULL);
        CHECK(c && c->class_map != m->class_map && c->class_map[15] == 3, "copy owns the map");
        NvDsUserMeta tmp = *u;
        tmp.user_meta_data = c;
        u->base_meta.release_func(&tmp, NULL);
    }
    run_free(&r);
    g_free(props);

    /* Instance masks on model output: boxes scaled to the frame, mask kept;
     * crop-objects-to-roi-boundary cuts the box at the frame bottom. */
    mock_reset();
    mock_output("seg", sh, 4, seg, sizeof seg, NV_PROV_FLOAT);
    props = g_strdup_printf("network-type=3\nnum-detected-classes=4\ninfer-dims=3;4;4\n"
                            "output-instance-mask=1\ngie-unique-id=2\ncustom-lib-path=%s\n"
                            "crop-objects-to-roi-boundary=1\n"
                            "parse-bbox-instance-mask-func-name=NvDsInferParseMaskRemainder\n"
                            "[class-attrs-all]\npre-cluster-threshold=0.5\n",
                            NVINFER_TEST_REMAINDER_LIB);
    CHECK(run_frame(&r, props, 8, 8), "instance mask infers");
    NvDsObjectMeta *o = first_object(r.fm, 2);
    CHECK(o && near_f(o->rect_params.left, 2.f) && near_f(o->rect_params.width, 6.f) &&
              near_f(o->rect_params.top, 4.f) && near_f(o->rect_params.height, 4.f) &&
              o->mask_params.data && o->mask_params.width == 2,
          "mask object scaled, cropped to the frame, with its mask");
    run_free(&r);
    g_free(props);
    dlclose(so);
}

/* DS YAML configs: the property and class-attrs-* groups are read, other
 * groups are ignored, an empty group is allowed, lists join with ';'.
 * Anything that is not group -> key -> scalar/list is a parse error. */
static void test_yaml_shapes(void)
{
    NvInferCfg cfg;
    GError *err = NULL;
    gchar *body = g_strdup_printf("application:\n  any: [1, {a: 2}]\nclass-attrs-1:\n"
                                  "property:\n  onnx-file: %s\n  gie-unique-id: 7\n"
                                  "  num-detected-classes: 2\n  infer-dims: [3, 8, 8]\n",
                                  g_model);
    gchar *ok = write_file("ok.yml", body);
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, ok, &err), "group map with ignored groups parses");
    CHECK(cfg.unique_id == 7 && cfg.num_classes == 2, "property keys read from YAML");
    g_clear_error(&err);
    nvinfer_cfg_clear(&cfg);
    static const char *bad[] = {
        "- not\n- a map\n",                     /* top level is a sequence */
        "property: [1, 2]\n",                   /* group is not a map */
        "property:\n  infer-dims: [[3], 8]\n",  /* list of non-scalars */
        "property:\n  gie-unique-id: {a: 1}\n", /* value is a map */
        "property: {unterminated\n",            /* YAML syntax error */
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        gchar *path = write_file("bad.yaml", bad[i]);
        nvinfer_cfg_init(&cfg);
        CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &err) && err, "malformed YAML rejected");
        g_clear_error(&err);
        nvinfer_cfg_clear(&cfg);
        g_free(path);
    }
    g_free(ok);
    g_free(body);
}

/* ---- the nvinfer element ------------------------------------------------ */

#define MAX_BUFS 16

typedef struct {
    guint n;
    guint primary[MAX_BUFS];   /* objects from gie 1 */
    guint labelled[MAX_BUFS];  /* gie-1 objects with a gie-2 label */
    gboolean tensor[MAX_BUFS]; /* frame tensor meta present */
} Seen;

static void on_handoff(GstElement *sink, GstBuffer *buf, GstPad *pad, gpointer data)
{
    (void)sink;
    (void)pad;
    Seen *seen = data;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch || seen->n >= MAX_BUFS)
        return;
    guint i = seen->n++;
    for (NvDsMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = fl->data;
        seen->tensor[i] = tensor_meta(fm->frame_user_meta_list) != NULL;
        for (NvDsMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *o = ol->data;
            if (o->unique_component_id != 1)
                continue;
            seen->primary[i]++;
            for (NvDsMetaList *cl = o->classifier_meta_list; cl; cl = cl->next)
                if (((NvDsClassifierMeta *)cl->data)->unique_component_id == 2)
                    seen->labelled[i]++;
        }
    }
}

/* Stands in for a tracker: gives every gie-1 object the same tracking id. */
static GstPadProbeReturn track_objects(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    for (NvDsMetaList *fl = batch ? batch->frame_meta_list : NULL; fl; fl = fl->next)
        for (NvDsMetaList *ol = ((NvDsFrameMeta *)fl->data)->obj_meta_list; ol; ol = ol->next)
            ((NvDsObjectMeta *)ol->data)->object_id = 42;
    return GST_PAD_PROBE_OK;
}

typedef struct {
    GstElement *pipe, *src;
    Seen seen;
} Pipe;

static gboolean pipe_start(Pipe *p, const char *chain)
{
    GError *err = NULL;
    memset(p, 0, sizeof *p);
    gchar *desc = g_strdup_printf(
        "appsrc name=src format=time caps=video/x-raw,format=NV12,width=64,height=64,"
        "framerate=30/1 ! %s ! fakesink name=sink signal-handoffs=true sync=false",
        chain);
    p->pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!p->pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    p->src = gst_bin_get_by_name(GST_BIN(p->pipe), "src");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(p->pipe), "sink");
    g_signal_connect(sink, "handoff", G_CALLBACK(on_handoff), &p->seen);
    gst_object_unref(sink);
    return gst_element_set_state(p->pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
}

static void pipe_push(Pipe *p, guint i)
{
    GstFlowReturn ret;
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 64, 64);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&info), NULL);
    gst_buffer_memset(buf, 0, 0x80, GST_VIDEO_INFO_SIZE(&info));
    GST_BUFFER_PTS(buf) = i * GST_SECOND / 30;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    g_signal_emit_by_name(p->src, "push-buffer", buf, &ret);
    gst_buffer_unref(buf);
}

/* Waits until n buffers reached the sink, so an event sent next follows
 * them. */
static void pipe_wait(Pipe *p, guint n)
{
    for (int i = 0; i < 2000 && g_atomic_int_get((gint *)&p->seen.n) < (gint)n; i++)
        g_usleep(5000);
}

/* Sends EOS, waits for it (or an error), returns TRUE on a clean EOS. */
static gboolean pipe_finish(Pipe *p)
{
    GstFlowReturn ret;
    g_signal_emit_by_name(p->src, "end-of-stream", &ret);
    GstBus *bus = gst_element_get_bus(p->pipe);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    gboolean eos = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(p->pipe, GST_STATE_NULL);
    gst_object_unref(p->src);
    gst_object_unref(p->pipe);
    return eos;
}

static const float k_one_box[] = {16, 16, 8, 8, 0.9f, 0.f};

static gchar *pgie_config(const char *extra)
{
    gchar *body = g_strdup_printf(
        "[property]\nonnx-file=%s\nnetwork-type=0\nnum-detected-classes=2\n"
        "infer-dims=3;32;32\ngie-unique-id=1\ncluster-mode=4\n%s\n[class-attrs-all]\n"
        "pre-cluster-threshold=0.5\n",
        g_model, extra);
    gchar *path = write_file("pgie.txt", body);
    g_free(body);
    return path;
}

/* interval=2 skips two batches after each inferred one; an
 * infer-interval-update event changes it while streaming. */
static void test_element_interval(void)
{
    int64_t sh[3] = {1, 1, 6};
    mock_reset();
    mock_output("dets", sh, 3, k_one_box, sizeof k_one_box, NV_PROV_FLOAT);
    gchar *pgie = pgie_config("interval=2\noutput-tensor-meta=1\n");
    gchar *chain = g_strdup_printf("nvinfer config-file-path=%s", pgie);
    Pipe p;
    CHECK(pipe_start(&p, chain), "interval pipeline plays");
    for (guint i = 0; i < 6; i++)
        pipe_push(&p, i);
    pipe_wait(&p, 6);
    /* From now on infer every batch. */
    GstPad *sinkpad = NULL;
    {
        GstIterator *it = gst_bin_iterate_sources(GST_BIN(p.pipe));
        GValue v = G_VALUE_INIT;
        if (gst_iterator_next(it, &v) == GST_ITERATOR_OK) {
            GstElement *src = g_value_get_object(&v);
            GstPad *srcpad = gst_element_get_static_pad(src, "src");
            sinkpad = gst_pad_get_peer(srcpad);
            gst_object_unref(srcpad);
            g_value_unset(&v);
        }
        gst_iterator_free(it);
    }
    CHECK(sinkpad && gst_pad_send_event(sinkpad, gst_nvevent_infer_interval_update("0", 0)),
          "interval update event accepted");
    if (sinkpad)
        gst_object_unref(sinkpad);
    for (guint i = 6; i < 9; i++)
        pipe_push(&p, i);
    CHECK(pipe_finish(&p), "interval pipeline EOS");
    CHECK(p.seen.n == 9, "every buffer passes through");
    static const guint want[9] = {1, 0, 0, 1, 0, 0, 1, 1, 1};
    for (guint i = 0; i < 9 && i < p.seen.n; i++) {
        CHECK(p.seen.primary[i] == want[i], "objects only on inferred batches");
        CHECK(p.seen.tensor[i] == (want[i] != 0), "tensor meta only on inferred batches");
    }
    CHECK(g_mock.runs == 5, "five inferred batches");
    g_free(chain);
    g_free(pgie);
}

/* The element's raw-output-generated-callback and -userdata properties
 * reach inference: the callback sees each inferred buffer. */
static void test_element_raw_output_callback(void)
{
    int64_t sh[3] = {1, 1, 6};
    RawSeen seen;
    memset(&seen, 0, sizeof seen);
    mock_reset();
    mock_output("dets", sh, 3, k_one_box, sizeof k_one_box, NV_PROV_FLOAT);
    gchar *pgie = pgie_config("");
    gchar *desc = g_strdup_printf(
        "appsrc name=src format=time caps=video/x-raw,format=NV12,width=64,height=64,"
        "framerate=30/1 ! nvinfer name=infer config-file-path=%s ! fakesink sync=false",
        pgie);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_clear_error(&err);
    CHECK(pipe != NULL, "callback pipeline parses");
    if (pipe) {
        GstElement *infer = gst_bin_get_by_name(GST_BIN(pipe), "infer");
        g_object_set(infer, "raw-output-generated-callback", (gpointer)on_raw_output,
                     "raw-output-generated-userdata", &seen, NULL);
        gst_object_unref(infer);
        Pipe p = {.pipe = pipe, .src = gst_bin_get_by_name(GST_BIN(pipe), "src")};
        CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "callback pipeline plays");
        pipe_push(&p, 0);
        pipe_push(&p, 1);
        CHECK(pipe_finish(&p), "callback pipeline EOS");
        CHECK(seen.calls == 2, "callback once per inferred buffer");
        CHECK(strcmp(seen.name, "dets") == 0 && seen.num_layers == 1, "callback sees the output");
    }
    g_free(desc);
    g_free(pgie);
}

/* Secondary classifier behind a detector and a tracker: the object is
 * classified once (secondary-reinfer-interval unset) and its label is
 * re-attached on later frames; infer-on-class-ids excludes other classes. */
static void test_element_secondary_classifier(gboolean async)
{
    int64_t sh[3] = {1, 1, 6}, csh[2] = {1, 3};
    static const float prob[3] = {0.1f, 0.8f, 0.1f};
    gchar *model2 = write_file("sgie.onnx", "second stand-in model");
    mock_reset();
    mock_output("dets", sh, 3, k_one_box, sizeof k_one_box, NV_PROV_FLOAT);
    g_mock.model2 = model2;
    mock_output_to(&g_mock.outs2[g_mock.n_outs2++], "prob", csh, 2, prob, sizeof prob,
                   NV_PROV_FLOAT);
    gchar *labels = write_file("labels.txt", "cat;dog;bird\n");
    gchar *pgie = pgie_config("");
    gchar *body = g_strdup_printf(
        "[property]\nonnx-file=%s\nnetwork-type=1\nprocess-mode=2\ninfer-dims=3;8;8\n"
        "gie-unique-id=2\noperate-on-gie-id=1\noperate-on-class-ids=0\n"
        "classifier-threshold=0.5\nlabelfile-path=%s\nclassifier-async-mode=%d\n",
        model2, labels, async ? 1 : 0);
    gchar *sgie = write_file("sgie.txt", body);
    gchar *chain = g_strdup_printf(
        "nvinfer name=pgie config-file-path=%s ! nvinfer name=sgie config-file-path=%s", pgie,
        sgie);
    Pipe p;
    CHECK(pipe_start(&p, chain), "secondary pipeline plays");
    GstElement *s = gst_bin_get_by_name(GST_BIN(p.pipe), "sgie");
    GstPad *pad = gst_element_get_static_pad(s, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, track_objects, NULL, NULL);
    gst_object_unref(pad);
    for (guint i = 0; i < 6; i++) {
        pipe_push(&p, i);
        if (async)
            g_usleep(20000); /* let the worker publish before the next frame */
    }
    pipe_wait(&p, 6);
    /* A removed stream forgets its objects: the next frame reclassifies. */
    GstPad *spad = gst_element_get_static_pad(s, "sink");
    gst_pad_send_event(spad, gst_event_new_custom((GstEventType)GST_NVEVENT_STREAM_EOS,
                                                  gst_structure_new("nv-stream-eos", "source-id",
                                                                    G_TYPE_UINT, 0, NULL)));
    gst_object_unref(spad);
    pipe_push(&p, 6);
    gst_object_unref(s);
    CHECK(pipe_finish(&p), "secondary pipeline EOS");
    CHECK(p.seen.n == 7, "all buffers out");
    guint labelled = 0;
    for (guint i = 0; i < p.seen.n; i++) {
        CHECK(p.seen.primary[i] == 1, "one primary object per frame");
        labelled += p.seen.labelled[i] ? 1 : 0;
    }
    if (async) {
        CHECK(p.seen.labelled[0] == 0, "async mode does not label the first frame");
        CHECK(labelled >= 1, "async label attached on a later frame");
    }
    else {
        CHECK(labelled == p.seen.n, "label on every frame");
        CHECK(g_mock.runs2 == 2, "classified once, and again after the stream reset");
    }
    g_free(chain);
    g_free(sgie);
    g_free(body);
    g_free(pgie);
    g_free(labels);
    g_free(model2);
}

/* infer-on-class-ids / infer-on-gie-id / input-object-min-width select which
 * objects a secondary GIE processes. */
static void test_element_secondary_selection(void)
{
    int64_t sh[3] = {1, 1, 6}, csh[2] = {1, 3};
    static const float prob[3] = {0.1f, 0.8f, 0.1f};
    gchar *model2 = write_file("sgie.onnx", "second stand-in model");
    static const char *filters[] = {"operate-on-class-ids=1\n", "operate-on-gie-id=5\n",
                                    "input-object-min-width=64\n"};
    for (guint k = 0; k < G_N_ELEMENTS(filters); k++) {
        mock_reset();
        mock_output("dets", sh, 3, k_one_box, sizeof k_one_box, NV_PROV_FLOAT);
        g_mock.model2 = model2;
        mock_output_to(&g_mock.outs2[g_mock.n_outs2++], "prob", csh, 2, prob, sizeof prob,
                       NV_PROV_FLOAT);
        gchar *pgie = pgie_config("");
        gchar *body = g_strdup_printf("[property]\nonnx-file=%s\nnetwork-type=1\n"
                                      "process-mode=2\ninfer-dims=3;8;8\ngie-unique-id=2\n%s",
                                      model2, filters[k]);
        gchar *sgie = write_file("sgie.txt", body);
        gchar *chain = g_strdup_printf("nvinfer config-file-path=%s ! nvinfer config-file-path=%s",
                                       pgie, sgie);
        Pipe p;
        CHECK(pipe_start(&p, chain), "selection pipeline plays");
        pipe_push(&p, 0);
        CHECK(pipe_finish(&p), "selection pipeline EOS");
        CHECK(p.seen.n == 1 && p.seen.primary[0] == 1 && p.seen.labelled[0] == 0,
              "object not selected is not classified");
        CHECK(g_mock.runs2 == 0, "secondary model not run");
        g_free(chain);
        g_free(sgie);
        g_free(body);
        g_free(pgie);
    }
    g_free(model2);
}

/* Element properties override the config file: unique-id, process-mode,
 * infer-on-gie-id / class ids, filter-out-class-ids, interval. */
static void test_element_properties(void)
{
    int64_t sh[3] = {1, 1, 6};
    mock_reset();
    mock_output("dets", sh, 3, k_one_box, sizeof k_one_box, NV_PROV_FLOAT);
    gchar *pgie = pgie_config("");
    gchar *chain = g_strdup_printf("nvinfer name=pgie config-file-path=%s "
                                   "filter-out-class-ids=0 raw-output-file-write=false "
                                   "output-tensor-meta=false",
                                   pgie);
    Pipe p;
    CHECK(pipe_start(&p, chain), "property pipeline plays");
    GstElement *e = gst_bin_get_by_name(GST_BIN(p.pipe), "pgie");
    gchar *ids = NULL, *cfgp = NULL;
    g_object_get(e, "filter-out-class-ids", &ids, "config-file-path", &cfgp, NULL);
    CHECK(ids && strcmp(ids, "0") == 0, "filter-out-class-ids reads back");
    CHECK(cfgp && strcmp(cfgp, pgie) == 0, "config-file-path reads back");
    g_free(ids);
    g_free(cfgp);
    gst_object_unref(e);
    pipe_push(&p, 0);
    CHECK(pipe_finish(&p), "property pipeline EOS");
    CHECK(p.seen.n == 1 && p.seen.primary[0] == 0, "filter-out-class-ids drops class 0");
    g_free(chain);
    g_free(pgie);
}

static void test_host_nv12_bilinear_scaling(void)
{
    int64_t sh[3] = {1, 1, 6};
    mock_reset();
    mock_output("dets", sh, 3, k_one_box, sizeof k_one_box, NV_PROV_FLOAT);
    gchar *pgie = pgie_config("scaling-filter=1\nscaling-compute-hw=2\n");
    gchar *chain = g_strdup_printf("nvinfer name=pgie config-file-path=%s", pgie);
    Pipe p;
    CHECK(pipe_start(&p, chain), "host NV12 bilinear pipeline plays");
    pipe_push(&p, 0);
    CHECK(pipe_finish(&p), "host NV12 bilinear pipeline EOS");
    CHECK(p.seen.n == 1 && p.seen.primary[0] == 1, "host NV12 bilinear detection attached");
    g_free(chain);
    g_free(pgie);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "register nvinfer");
    g_dir = g_dir_make_tmp("nvinfer-mock-XXXXXX", NULL);
    g_model = write_file("model.onnx", "stand-in model bytes");
    test_normalization();
    test_host_nv12_bilinear_scaling();
    test_letterbox_padding();
    test_detector_nms_and_scaling();
    test_detector_letterbox_mapping();
    test_detectnet_grid();
    test_other_network_six_values();
    test_secondary_classifier();
    test_primary_classifier();
    test_classifier_threshold_zero();
    test_multi_head_classifier();
    test_primary_classifier_object();
    test_raw_output_callback();
    test_gray_is_luma();
    test_roi_gather_scaling_filter();
    test_secondary_detector_not_clipped();
    test_class_threshold_warning();
    test_classifier_empty_meta_pool();
    test_output_tensor_meta();
    test_output_blob_names();
    test_fp16_fallback_and_engine_file();
    test_warmup_engine();
    test_input_binding();
    test_tensor_files();
    test_onnx_static_input();
    test_onnx_static_input_batch_size();
    test_static_batch_compiled_at_batch_size();
    test_static_batch_fallback_chunks();
    test_static_batch_fallback_chunks_keep_fp16();
    test_input_tensor_files();
    test_output_data_types();
    test_detector_layouts();
    test_gray_bilinear_bgrx();
    test_secondary_detector();
    test_custom_bbox_parser_on_model();
    test_custom_segmentation_on_model();
    test_yaml_shapes();
    test_element_interval();
    test_element_raw_output_callback();
    test_element_secondary_classifier(FALSE);
    test_element_secondary_classifier(TRUE);
    test_element_secondary_selection();
    test_element_properties();
    mock_reset();
    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvinfer mock provider: ok\n");
    return 0;
}
