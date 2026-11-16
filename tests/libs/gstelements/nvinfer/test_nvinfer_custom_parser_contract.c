/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Custom bbox parser: remaining DS behavior (issue #326).
 *
 * Written before the fix, from the Apache DS 9.1 call sites and the open
 * headers, not from nvinfer_engine.c:
 *
 *  - Layer dims (src/utils/nvdsinfer/nvdsinfer_backend.cpp +
 *    nvdsinfer_func_utils.cpp SplitFullDims): NvDsInferLayerInfo.inferDims
 *    is the per-sample shape. d[0] of the full shape is the batch and is
 *    dropped; a 1-D output becomes {1}. numElements = product of the rest.
 *    The Apache YOLO parser reads inferDims.d[0]=features, d[1]=anchors
 *    (tools/yolo_deepstream/.../nvdsparsebbox_Yolo.cpp).
 *  - Coordinate space (gst-nvinfer/gstnvinfer_meta_utils.cpp
 *    attach_metadata_detector + gstnvinfer.cpp get_converted_buffer): parser
 *    boxes are in network-input pixels. nvinfer maps them to the frame with
 *    (x - offset) / scale_ratio. Stretch: ratio = net/frame per axis.
 *    maintain-aspect-ratio: one ratio; symmetric-padding centers the image
 *    (offset = half the padding), otherwise the offset is 0. Then top/left
 *    below 0 clamp to 0.
 *  - Pre-cluster filter (nvdsinfer_context_impl_output_parsing.cpp
 *    preClusteringThreshold, run right after the custom parser): drop objects
 *    with classId >= num-detected-classes or confidence < pre-cluster-threshold.
 *  - OBB: NvDsInferObjectDetectionInfo.rotation_angle is radians
 *    (includes/nvdsinfer.h); NvOSD_RectParams.rotation_angle is degrees
 *    (includes/nvll_osd_struct.h). attach_metadata_detector converts.
 *  - detector_bbox_info.org_bbox_coords holds the detector box as attached.
 *  - Only the detector postprocessor (network-type=0) looks up
 *    parse-bbox-func-name (nvdsinfer_context_impl.cpp DetectPostprocessor).
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gstnvinfer.h"
#include "nvdsmeta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_custom_parser.h"
#include "nvinfer_engine.h"
#include "nvinfer_test_parse_contract.h"

#ifndef NVINFER_TEST_CONTRACT_LIB
#define NVINFER_TEST_CONTRACT_LIB ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef const NvInferTestParseRecord *(*rec_fn)(void);
typedef void (*reset_fn)(void);
static rec_fn g_rec;
static reset_fn g_reset;

static int near_f(float a, float b)
{
    return fabsf(a - b) < 1e-3f;
}

static void base_cfg(NvInferCfg *cfg, const char *func)
{
    nvinfer_cfg_init(cfg);
    g_strlcpy(cfg->custom_lib_path, NVINFER_TEST_CONTRACT_LIB, sizeof cfg->custom_lib_path);
    g_strlcpy(cfg->parse_bbox_func_name, func, sizeof cfg->parse_bbox_func_name);
    cfg->network_type = 0;
    cfg->num_classes = 80;
    cfg->cluster_mode = 4;
    cfg->unique_id = 1;
    cfg->precluster = 0.25f;
    cfg->topk = 20;
}

typedef struct {
    GstBuffer *buf;
    GstVideoInfo info;
    GstVideoFrame vf;
    int mapped;
} Frame;

static int frame_make(Frame *f, int w, int h)
{
    memset(f, 0, sizeof *f);
    gst_video_info_set_format(&f->info, GST_VIDEO_FORMAT_NV12, (guint)w, (guint)h);
    f->buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&f->info), NULL);
    if (!f->buf)
        return 0;
    gst_buffer_memset(f->buf, 0, 0x80, GST_VIDEO_INFO_SIZE(&f->info));
    f->mapped = gst_video_frame_map(&f->vf, &f->info, f->buf, GST_MAP_READ);
    return f->mapped;
}

static void frame_free(Frame *f)
{
    if (f->mapped)
        gst_video_frame_unmap(&f->vf);
    if (f->buf)
        gst_buffer_unref(f->buf);
}

/* Run one frame of w x h through a dummy engine; returns object list. */
static NvDsFrameMeta *run_frame(NvInferEngine *eng, NvDsBatchMeta *batch, int w, int h)
{
    Frame fr;
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = (guint)w;
    fm->source_frame_height = (guint)h;
    nvds_add_frame_meta_to_batch(batch, fm);
    CHECK(frame_make(&fr, w, h), "map NV12 frame");
    if (fr.mapped)
        CHECK(nvinfer_engine_infer_frame(eng, &fr.vf, fm, batch) == TRUE, "infer_frame");
    frame_free(&fr);
    return fm;
}

static guint count_objs(const NvDsFrameMeta *fm)
{
    guint n = 0;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next)
        n++;
    return n;
}

static NvDsObjectMeta *find_class(const NvDsFrameMeta *fm, gint cls)
{
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *o = (NvDsObjectMeta *)l->data;
        if (o && o->class_id == cls)
            return o;
    }
    return NULL;
}

/* ---- inferDims: batch dim split off (SplitFullDims) ---------------------- */
static void test_layer_dims_drop_batch(void)
{
    void *h = NULL, *fn = NULL;
    NvInferCfg cfg;
    NvDsInferObjectDetectionInfo *objs = NULL;
    int n = -1;
    static float yolo[1] = {7.f};
    static float nboxes[1] = {3.f};
    static float boxes[1] = {5.f};
    static float img[1] = {9.f};
    static const int64_t sh_yolo[] = {1, 84, 8400};
    static const int64_t sh_num[] = {1};
    static const int64_t sh_boxes[] = {1, 100, 4};
    static const int64_t sh_img[] = {1, 3, 4, 5};
    NvInferHostLayer layers[4] = {
        {"output0", yolo, NV_PROV_FLOAT, sh_yolo, 3},
        {"num_detections", nboxes, NV_PROV_FLOAT, sh_num, 1},
        {"nmsed_boxes", boxes, NV_PROV_FLOAT, sh_boxes, 3},
        {"proto", img, NV_PROV_FLOAT, sh_img, 4},
    };
    const NvInferTestParseRecord *r;

    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_CONTRACT_LIB, "NvDsInferParseCustomRecord", &h,
                                     &fn),
          "open Record parser");
    if (!fn)
        return;
    base_cfg(&cfg, "NvDsInferParseCustomRecord");
    g_reset();
    CHECK(nvinfer_custom_parse_bbox(fn, layers, 4, &cfg, 640, 480, 3, &objs, &n),
          "parse_bbox returns TRUE");
    r = g_rec();
    CHECK(r->calls == 1, "parser called once");
    CHECK(r->n_layers == 4, "four output layers");

    CHECK(strcmp(r->layers[0].name, "output0") == 0, "layerName kept");
    CHECK(r->layers[0].num_dims == 2, "[1,84,8400] → numDims 2 (batch dropped)");
    CHECK(r->layers[0].d[0] == 84 && r->layers[0].d[1] == 8400, "[1,84,8400] → d={84,8400}");
    CHECK(r->layers[0].num_elements == 84u * 8400u, "numElements = 84*8400");
    CHECK(near_f(r->layers[0].first, 7.f), "buffer = host tensor data");
    CHECK(r->layers[0].is_input == 0, "isInput = 0");
    CHECK(r->layers[0].data_type == 0, "dataType = FLOAT");

    CHECK(r->layers[1].num_dims == 1 && r->layers[1].d[0] == 1, "[1] → numDims 1, d={1}");
    CHECK(r->layers[1].num_elements == 1, "[1] → numElements 1");

    CHECK(r->layers[2].num_dims == 2 && r->layers[2].d[0] == 100 && r->layers[2].d[1] == 4,
          "[1,100,4] → d={100,4}");
    CHECK(r->layers[2].num_elements == 400, "[1,100,4] → numElements 400");

    CHECK(r->layers[3].num_dims == 3 && r->layers[3].d[0] == 3 && r->layers[3].d[1] == 4 &&
              r->layers[3].d[2] == 5,
          "[1,3,4,5] → d={3,4,5}");
    CHECK(r->layers[3].num_elements == 60, "[1,3,4,5] → numElements 60");

    CHECK(r->net_w == 640 && r->net_h == 480 && r->net_c == 3, "NvDsInferNetworkInfo");
    CHECK(r->num_classes == 80, "numClassesConfigured = num-detected-classes");
    CHECK(r->n_pre == 80 && near_f(r->pre0, 0.25f), "perClassPreclusterThreshold");
    CHECK(n == 0, "Record parser returns no objects");
    g_free(objs);
    nvinfer_custom_parser_close(h);
}

/* ---- network-input pixels → frame pixels --------------------------------- */
static void netbox_case(const char *tag, int infer_w, int infer_h, int maintain, int symmetric,
                        int frame_w, int frame_h, float el, float et, float ew, float eh)
{
    NvInferCfg cfg;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    NvDsObjectMeta *o;
    char msg[256];

    base_cfg(&cfg, "NvDsInferParseCustomNetBox");
    cfg.infer_c = 3;
    cfg.infer_w = infer_w;
    cfg.infer_h = infer_h;
    cfg.maintain_aspect = maintain;
    cfg.symmetric_padding = symmetric;
    eng = nvinfer_engine_open(&cfg);
    snprintf(msg, sizeof msg, "%s: engine_open", tag);
    CHECK(eng != NULL, msg);
    if (!eng)
        return;
    batch = nvds_create_batch_meta(1);
    g_reset();
    fm = run_frame(eng, batch, frame_w, frame_h);
    snprintf(msg, sizeof msg, "%s: parser saw net %dx%d", tag, infer_w, infer_h);
    CHECK(g_rec()->net_w == (unsigned)infer_w && g_rec()->net_h == (unsigned)infer_h, msg);
    snprintf(msg, sizeof msg, "%s: one object", tag);
    CHECK(count_objs(fm) == 1, msg);
    o = find_class(fm, (gint)NVINFER_TEST_NETBOX_CLASS);
    if (o) {
        snprintf(msg, sizeof msg, "%s: rect %.2f,%.2f %.2fx%.2f, want %.2f,%.2f %.2fx%.2f", tag,
                 o->rect_params.left, o->rect_params.top, o->rect_params.width,
                 o->rect_params.height, el, et, ew, eh);
        CHECK(near_f(o->rect_params.left, el) && near_f(o->rect_params.top, et) &&
                  near_f(o->rect_params.width, ew) && near_f(o->rect_params.height, eh),
              msg);
    }
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
}

static void test_netbox_scaled_to_frame(void)
{
    /* parser box (10,40) 30x40 in network pixels */
    /* stretch 320x240 → 160x120: ratio 0.5 on both axes */
    netbox_case("stretch", 160, 120, 0, 0, 320, 240, 20.f, 80.f, 60.f, 80.f);
    /* stretch 320x240 → 160x160: x 0.5, y 2/3 */
    netbox_case("stretch-xy", 160, 160, 0, 0, 320, 240, 20.f, 60.f, 60.f, 60.f);
    /* letterbox 320x240 → 160x160, image 160x120 at top, pad bottom */
    netbox_case("letterbox", 160, 160, 1, 0, 320, 240, 20.f, 80.f, 60.f, 80.f);
    /* symmetric: image 160x120 centered, offset_top = 20 */
    netbox_case("letterbox-sym", 160, 160, 1, 1, 320, 240, 20.f, 40.f, 60.f, 80.f);
    /* network == frame: unchanged */
    netbox_case("identity", 320, 240, 0, 0, 320, 240, 10.f, 40.f, 30.f, 40.f);
}

/* ---- pre-cluster filter, OBB angle, clamp, org_bbox_coords --------------- */
static void test_mixed_output(guint cluster_mode)
{
    NvInferCfg cfg;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    NvDsObjectMeta *o;
    char msg[128];

    base_cfg(&cfg, "NvDsInferParseCustomMixed");
    cfg.cluster_mode = cluster_mode;
    cfg.infer_c = 3;
    cfg.infer_w = 160;
    cfg.infer_h = 120;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "mixed: engine_open");
    if (!eng)
        return;
    batch = nvds_create_batch_meta(1);
    g_reset();
    fm = run_frame(eng, batch, 160, 120);
    CHECK(g_rec()->calls == 1, "mixed: parser called once");

    snprintf(msg, sizeof msg, "cluster-mode=%u: 3 of 5 parser objects survive (got %u)",
             cluster_mode, count_objs(fm));
    CHECK(count_objs(fm) == 3, msg);
    CHECK(find_class(fm, (gint)NVINFER_TEST_MIX_OOR_CLASS) == NULL,
          "classId >= num-detected-classes dropped");
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *x = (NvDsObjectMeta *)l->data;
        CHECK(x->confidence >= 0.25f, "confidence < pre-cluster-threshold dropped");
        CHECK(near_f(x->detector_bbox_info.org_bbox_coords.left, x->rect_params.left) &&
                  near_f(x->detector_bbox_info.org_bbox_coords.top, x->rect_params.top) &&
                  near_f(x->detector_bbox_info.org_bbox_coords.width, x->rect_params.width) &&
                  near_f(x->detector_bbox_info.org_bbox_coords.height, x->rect_params.height),
              "detector_bbox_info.org_bbox_coords = attached rect");
    }
    o = find_class(fm, (gint)NVINFER_TEST_MIX_KEEP_CLASS);
    CHECK(o && near_f(o->confidence, 0.9f), "in-range confident object kept");
    CHECK(o && near_f(o->rect_params.rotation_angle, 0.f), "axis-aligned angle 0");
    o = find_class(fm, (gint)NVINFER_TEST_MIX_OBB_CLASS);
    CHECK(o != NULL, "OBB object kept");
    if (o) {
        snprintf(msg, sizeof msg, "rotation_angle radians → degrees (got %.3f, want 30)",
                 o->rect_params.rotation_angle);
        CHECK(near_f(o->rect_params.rotation_angle, 30.f), msg);
    }
    o = find_class(fm, (gint)NVINFER_TEST_MIX_NEG_CLASS);
    CHECK(o != NULL, "negative-origin object kept");
    if (o) {
        CHECK(near_f(o->rect_params.left, 0.f) && near_f(o->rect_params.top, 0.f),
              "left/top < 0 clamp to 0");
        CHECK(near_f(o->rect_params.width, 20.f) && near_f(o->rect_params.height, 20.f),
              "clamp keeps width/height");
    }
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
}

/* ---- bbox parser is a detector-only hook --------------------------------- */
static void test_non_detector_skips_bbox_parser(void)
{
    static const guint types[] = {1, 2, 100};
    for (size_t i = 0; i < G_N_ELEMENTS(types); i++) {
        NvInferCfg cfg;
        NvInferEngine *eng;
        char msg[128];
        base_cfg(&cfg, "NvDsInferParseCustomNetBox");
        cfg.network_type = types[i];
        cfg.infer_c = 3;
        cfg.infer_w = 160;
        cfg.infer_h = 120;
        g_reset();
        eng = nvinfer_engine_open(&cfg);
        if (eng) {
            NvDsBatchMeta *batch = nvds_create_batch_meta(1);
            NvDsFrameMeta *fm = run_frame(eng, batch, 160, 120);
            snprintf(msg, sizeof msg, "network-type=%u: no bbox objects", types[i]);
            CHECK(count_objs(fm) == 0, msg);
            nvds_destroy_batch_meta(batch);
            nvinfer_engine_close(eng);
        }
        snprintf(msg, sizeof msg, "network-type=%u: parse-bbox-func-name not called", types[i]);
        CHECK(g_rec()->calls == 0, msg);
    }
}

/* ---- element path: config file, NV12 frames, scaled box ------------------ */
typedef struct {
    guint frames, objs;
    gfloat left, top, width, height;
} Probe;

static GstPadProbeReturn probe_cb(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Probe *p = user;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    (void)pad;
    batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    if (!batch)
        return GST_PAD_PROBE_OK;
    fm = nvds_get_nth_frame_meta(batch->frame_meta_list, 0);
    if (!fm)
        return GST_PAD_PROBE_OK;
    p->frames++;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *o = (NvDsObjectMeta *)l->data;
        p->objs++;
        p->left = o->rect_params.left;
        p->top = o->rect_params.top;
        p->width = o->rect_params.width;
        p->height = o->rect_params.height;
    }
    return GST_PAD_PROBE_OK;
}

static void test_gst_letterbox_config(void)
{
    char dir[] = "/tmp/nvinfer-326-XXXXXX";
    char path[256], launch[1024];
    FILE *f;
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *pad;
    GstBus *bus;
    GstMessage *msg;
    Probe p;

    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    f = fopen(path, "w");
    CHECK(f != NULL, "write ini");
    if (!f)
        return;
    fprintf(f,
            "[property]\n"
            "batch-size=1\n"
            "network-type=0\n"
            "num-detected-classes=80\n"
            "gie-unique-id=1\n"
            "infer-dims=3;160;160\n"
            "maintain-aspect-ratio=1\n"
            "symmetric-padding=1\n"
            "cluster-mode=2\n"
            "custom-lib-path=%s\n"
            "parse-bbox-func-name=NvDsInferParseCustomNetBox\n"
            "\n"
            "[class-attrs-all]\n"
            "pre-cluster-threshold=0.25\n",
            NVINFER_TEST_CONTRACT_LIB);
    fclose(f);

    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=3 ! "
             "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
             "nvinfer config-file-path=%s ! fakesink name=sink sync=false",
             path);
    pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    memset(&p, 0, sizeof p);
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, probe_cb, &p, NULL);
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    CHECK(p.frames == 3, "3 frames");
    CHECK(p.objs == p.frames, "one object per frame");
    {
        char m[160];
        snprintf(m, sizeof m, "gst letterbox rect %.2f,%.2f %.2fx%.2f, want 20,40 60x80", p.left,
                 p.top, p.width, p.height);
        CHECK(near_f(p.left, 20.f) && near_f(p.top, 40.f) && near_f(p.width, 60.f) &&
                  near_f(p.height, 80.f),
              m);
    }
    gst_object_unref(bus);
    gst_object_unref(pad);
    gst_object_unref(sink);
    gst_object_unref(pipe);
    unlink(path);
    rmdir(dir);
}

static void test_classifier_integer_tokens(void)
{
    void *h = NULL, *fn = NULL;
    NvInferCfg cfg;
    NvInferClassifierAttr *attrs = NULL;
    int n = -1;
    static float confidence[6] = {0.9f, 0.9f, 0.9f, 0.9f, 0.9f, 0.9f};
    static float tokens[6] = {0.f, 1.f, 2.f, 3.f, 4.f, 5.f};
    static float logits[6] = {0.f, 0.f, 0.f, 4.f, 0.f, 0.f};
    static const int64_t shape[] = {1, 6};
    NvInferHostLayer layers[3] = {
        {"conf", confidence, NV_PROV_FLOAT, shape, 2},
        {"idx", tokens, NV_PROV_FLOAT, shape, 2},
        {"logits", logits, NV_PROV_FLOAT, shape, 2},
    };

    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_CONTRACT_LIB,
                                     "NvDsInferClassiferParseCustomRecord", &h, &fn),
          "open classifier record parser");
    if (!fn)
        return;
    nvinfer_cfg_init(&cfg);
    g_reset();
    CHECK(nvinfer_custom_parse_classifier(fn, layers, 3, &cfg, 24, 16, 3, &attrs, &n),
          "classifier parser returns TRUE");
    const NvInferTestParseRecord *r = g_rec();
    CHECK(r->calls == 1 && r->n_layers == 3, "classifier received all layers");
    CHECK(r->layers[0].data_type == 0 && near_f(r->layers[0].first, 0.9f),
          "confidence tensor remains FLOAT");
    CHECK(r->layers[1].data_type == 3 && near_f(r->layers[1].first, 0.f),
          "discrete token tensor is converted to INT32");
    CHECK(r->layers[2].data_type == 0 && near_f(r->layers[2].first, 0.f),
          "integer-valued logits remain FLOAT");
    CHECK(n == 0 && attrs == NULL, "record parser returns no classifier attributes");
    g_free(attrs);
    nvinfer_custom_parser_close(h);
}

int main(int argc, char **argv)
{
    void *h;
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "register");
    CHECK(NVINFER_TEST_CONTRACT_LIB[0] != 0, "NVINFER_TEST_CONTRACT_LIB");
    /* Same path as custom-lib-path → same handle, shared call record. */
    h = dlopen(NVINFER_TEST_CONTRACT_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(h != NULL, "dlopen contract fixture");
    if (!h)
        return 1;
    g_rec = (rec_fn)dlsym(h, "nvinfer_test_parse_record");
    g_reset = (reset_fn)dlsym(h, "nvinfer_test_parse_reset");
    CHECK(g_rec && g_reset, "fixture record symbols");
    if (!g_rec || !g_reset)
        return 1;

    test_layer_dims_drop_batch();
    test_classifier_integer_tokens();
    test_netbox_scaled_to_frame();
    test_mixed_output(4);
    test_mixed_output(2);
    test_non_detector_skips_bbox_parser();
    test_gst_letterbox_config();

    dlclose(h);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer_custom_parser_contract: all checks passed\n");
    return 0;
}
