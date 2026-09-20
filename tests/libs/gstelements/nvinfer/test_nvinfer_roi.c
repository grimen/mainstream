/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer secondary ROI contract (packet nvinfer-roi / #84).
 *
 * From ROI-SECONDARY-DESIGN.md + nvinfer-config-keys.txt, written before
 * the crop/classify path:
 *
 *   process-mode=2 infers on NvDsObjectMeta crops (not full-frame, not
 *   passthrough). operate-on-gie-id / operate-on-class-ids /
 *   input-object-min/max-width/height gate candidates. Results land as
 *   NvDsClassifierMeta + NvDsLabelInfo on the object.
 *
 * dummy: no model → PLAYING → EOS. Injected objects stay without
 * classifier meta.
 *
 * resnet: synthetic boxes + ResNet-50 (infer-dims=3;224;224,
 * network-type=1). Matching objects get classifier meta; gated objects
 * do not. cpu-ci prints SKIP when libmigraphx_c or the ONNX is absent.
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gstnvinfer.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvdsmeta.h"

#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
#endif

#define ROI_W 320
#define ROI_H 240
#define DUMMY_FRAMES 4
#define RESNET_FRAMES 2

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    gint gie_id;
    gint class_id;
    float left, top, width, height;
} SynthBox;

typedef struct {
    const SynthBox *boxes;
    guint n_boxes;
    guint frames_with_batch;
    guint frames_with_obj;
    guint obj_total;
    guint cls_total;
    guint cls_on_gie1;
    guint cls_on_gie99;
    guint cls_on_tiny;
    guint cls_on_class7;
    gint last_class_id;
    gfloat last_prob;
} RoiCtx;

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

static int find_onnx(char *out, size_t n, const char *const *names)
{
    const char *roots[] = {
        getenv("MAINSTREAM_MODELS_DIR"),
        NVINFER_REPO_ROOT "/tests/models",
        NVINFER_REPO_ROOT "/docs/research/inference/models",
        NVINFER_REPO_ROOT "/../mainstream-models/docs/research/inference/models",
        "/home/jonas/Dev/mainstream-models/docs/research/inference/models",
        "/home/jonas/Dev/mainstream-models/tests/models",
    };
    for (size_t r = 0; r < sizeof roots / sizeof roots[0]; r++) {
        if (!roots[r] || !roots[r][0])
            continue;
        for (int i = 0; names[i]; i++) {
            snprintf(out, n, "%s/%s", roots[r], names[i]);
            if (file_exists(out))
                return 1;
        }
    }
    return 0;
}

static void wait_eos(GstElement *pipe, const char *tag, GstClockTime to)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, tag);
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, to, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg != NULL, tag);
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "%s error: %s (%s)\n", tag, e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, tag);
        }
        else {
            CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, tag);
        }
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
}

static NvDsBatchMeta *ensure_batch_on_buf(GstBuffer *buf, int w, int h)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch)
        return batch;
    batch = nvds_create_batch_meta(1);
    if (!batch)
        return NULL;
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = w;
    fm->source_frame_height = h;
    fm->pipeline_width = (guint)w;
    fm->pipeline_height = (guint)h;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    return batch;
}

static GstPadProbeReturn inject_boxes(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    RoiCtx *ctx = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    buf = gst_buffer_make_writable(buf);
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    NvDsBatchMeta *batch = ensure_batch_on_buf(buf, ROI_W, ROI_H);
    if (!batch)
        return GST_PAD_PROBE_OK;
    NvDsFrameMeta *fm = nvds_get_nth_frame_meta(batch->frame_meta_list, 0);
    if (!fm)
        return GST_PAD_PROBE_OK;
    /* Re-inject each buffer: objects do not persist across buffers. */
    for (guint i = 0; i < ctx->n_boxes; i++) {
        const SynthBox *b = &ctx->boxes[i];
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->unique_component_id = b->gie_id;
        obj->class_id = b->class_id;
        obj->confidence = 0.9f;
        obj->rect_params.left = b->left;
        obj->rect_params.top = b->top;
        obj->rect_params.width = b->width;
        obj->rect_params.height = b->height;
        nvds_add_obj_meta_to_frame(fm, obj, NULL);
    }
    return GST_PAD_PROBE_OK;
}

static guint classifier_count(const NvDsObjectMeta *obj)
{
    guint n = 0;
    for (NvDsMetaList *l = obj->classifier_meta_list; l; l = l->next)
        n++;
    return n;
}

static GstPadProbeReturn count_classifier(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    RoiCtx *ctx = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    ctx->frames_with_batch++;
    NvDsFrameMeta *fm = nvds_get_nth_frame_meta(batch->frame_meta_list, 0);
    if (!fm)
        return GST_PAD_PROBE_OK;
    guint nobj = 0;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *obj = (NvDsObjectMeta *)l->data;
        if (!obj)
            continue;
        nobj++;
        guint nc = classifier_count(obj);
        ctx->cls_total += nc;
        if (obj->unique_component_id == 1 && obj->class_id == 0 && obj->rect_params.width >= 32.f)
            ctx->cls_on_gie1 += nc;
        if (obj->unique_component_id == 99)
            ctx->cls_on_gie99 += nc;
        if (obj->rect_params.width < 16.f)
            ctx->cls_on_tiny += nc;
        if (obj->class_id == 7)
            ctx->cls_on_class7 += nc;
        if (nc > 0) {
            NvDsClassifierMeta *cm = (NvDsClassifierMeta *)obj->classifier_meta_list->data;
            if (cm && cm->label_info_list) {
                NvDsLabelInfo *li = (NvDsLabelInfo *)cm->label_info_list->data;
                if (li) {
                    ctx->last_class_id = (gint)li->result_class_id;
                    ctx->last_prob = li->result_prob;
                }
            }
        }
    }
    if (nobj > 0) {
        ctx->frames_with_obj++;
        ctx->obj_total += nobj;
    }
    return GST_PAD_PROBE_OK;
}

static void write_sgie_cfg(const char *path, const char *onnx)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "sgie cfg");
    if (!f)
        return;
    if (onnx && onnx[0]) {
        fprintf(f,
                "[property]\n"
                "gpu-id=0\n"
                "onnx-file=%s\n"
                "infer-dims=3;224;224\n"
                "batch-size=1\n"
                "network-mode=0\n"
                "network-type=1\n"
                "process-mode=2\n"
                "gie-unique-id=2\n"
                "operate-on-gie-id=1\n"
                "operate-on-class-ids=0\n"
                "input-object-min-width=16\n"
                "input-object-min-height=16\n"
                "classifier-threshold=0.0\n"
                "net-scale-factor=0.00392156862745098\n"
                "model-color-format=0\n"
                "interval=0\n",
                onnx);
    }
    else {
        fputs("[property]\n"
              "gpu-id=0\n"
              "batch-size=1\n"
              "network-type=1\n"
              "process-mode=2\n"
              "gie-unique-id=2\n"
              "operate-on-gie-id=1\n"
              "infer-dims=3;224;224\n"
              "interval=0\n",
              f);
    }
    fclose(f);
}

static void run_sgie_pipeline(const char *cfg, const SynthBox *boxes, guint n_boxes, int nframes,
                              GstClockTime to, RoiCtx *ctx)
{
    memset(ctx, 0, sizeof *ctx);
    ctx->boxes = boxes;
    ctx->n_boxes = n_boxes;
    ctx->last_class_id = -1;

    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=%d pattern=ball ! "
             "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! "
             "nvinfer name=sgie config-file-path=%s ! fakesink sync=false",
             nframes, ROI_W, ROI_H, cfg);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse sgie pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    GstElement *sgie = gst_bin_get_by_name(GST_BIN(pipe), "sgie");
    CHECK(sgie != NULL, "sgie in bin");
    if (sgie) {
        GstPad *sink = gst_element_get_static_pad(sgie, "sink");
        GstPad *src = gst_element_get_static_pad(sgie, "src");
        CHECK(sink && src, "sgie pads");
        if (sink)
            gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, inject_boxes, ctx, NULL);
        if (src)
            gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, count_classifier, ctx, NULL);
        if (sink)
            gst_object_unref(sink);
        if (src)
            gst_object_unref(src);
        gst_object_unref(sgie);
    }
    wait_eos(pipe, "sgie pipeline EOS", to);
    gst_object_unref(pipe);
}

static void test_select_gates(void)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_select_object(&cfg, 1, 0, 80.f, 80.f), "default selects any object");

    cfg.operate_on_gie_id = 1;
    CHECK(nvinfer_cfg_select_object(&cfg, 1, 0, 80.f, 80.f), "matching operate-on-gie-id");
    CHECK(!nvinfer_cfg_select_object(&cfg, 99, 0, 80.f, 80.f), "mismatched operate-on-gie-id");

    cfg.n_operate_on_class_ids = 2;
    cfg.operate_on_class_ids[0] = 0;
    cfg.operate_on_class_ids[1] = 2;
    CHECK(nvinfer_cfg_select_object(&cfg, 1, 0, 80.f, 80.f), "operate-on-class-ids hit");
    CHECK(!nvinfer_cfg_select_object(&cfg, 1, 7, 80.f, 80.f), "operate-on-class-ids miss");

    cfg.n_operate_on_class_ids = 0;
    cfg.min_input_object_width = 16;
    cfg.min_input_object_height = 16;
    CHECK(!nvinfer_cfg_select_object(&cfg, 1, 0, 8.f, 80.f), "input-object-min-width");
    CHECK(!nvinfer_cfg_select_object(&cfg, 1, 0, 80.f, 8.f), "input-object-min-height");
    CHECK(nvinfer_cfg_select_object(&cfg, 1, 0, 16.f, 16.f), "min size inclusive");

    cfg.max_input_object_width = 100;
    cfg.max_input_object_height = 100;
    CHECK(!nvinfer_cfg_select_object(&cfg, 1, 0, 200.f, 50.f), "input-object-max-width");
    CHECK(nvinfer_cfg_select_object(&cfg, 1, 0, 50.f, 50.f), "inside max size");
}

static int test_dummy(void)
{
    test_select_gates();

    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
                         "nvinfer process-mode=2 unique-id=2 ! fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "dummy secondary parse");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return g_fail;
    }
    wait_eos(pipe, "dummy secondary EOS", 15 * GST_SECOND);
    gst_object_unref(pipe);

    char dir[] = "/tmp/nvinfer-roi-dummy-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp dummy roi");
    char cfg[256];
    snprintf(cfg, sizeof cfg, "%s/sgie.txt", dir);
    write_sgie_cfg(cfg, NULL);

    static const SynthBox boxes[] = {
        {1, 0, 40.f, 30.f, 80.f, 90.f},
        {99, 0, 160.f, 40.f, 70.f, 70.f},
    };
    RoiCtx ctx;
    run_sgie_pipeline(cfg, boxes, 2, DUMMY_FRAMES, 15 * GST_SECOND, &ctx);
    CHECK(ctx.frames_with_batch >= 1, "dummy secondary sees batch meta");
    CHECK(ctx.obj_total >= 1, "dummy secondary sees injected objects");
    CHECK(ctx.cls_total == 0, "dummy secondary does not attach classifier meta");
    printf("nvinfer_roi dummy: batch=%u objs=%u classifiers=%u (EOS, no model)\n",
           ctx.frames_with_batch, ctx.obj_total, ctx.cls_total);
    return g_fail;
}

static int preflight_resnet(const char *onnx, const char *cache)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    cfg.network_type = 1;
    cfg.network_mode = 0;
    cfg.process_mode = 2;
    cfg.infer_c = 3;
    cfg.infer_h = 224;
    cfg.infer_w = 224;
    cfg.batch_size = 1;
    cfg.unique_id = 2;
    cfg.operate_on_gie_id = 1;
    cfg.net_scale = 0.00392156862745098f;
    if (cache && cache[0])
        setenv("MAINSTREAM_MXR_CACHE", cache, 1);

    printf("nvinfer_roi: engine_open resnet infer-dims=3;224;224\n");
    fflush(stdout);
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "engine_open resnet50");
    if (!eng)
        return 0;
    CHECK(nvinfer_engine_ready(eng), "engine ready");
    CHECK(nvinfer_engine_backend(eng) && strcmp(nvinfer_engine_backend(eng), "migraphx") == 0,
          "backend migraphx");

    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, ROI_W, ROI_H);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE), "map preflight");
    /* Dark field + a bright crop so the ROI is not empty. */
    guint8 *y = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
    guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(&vf, 1);
    gint ys = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
    gint uvs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 1);
    for (int row = 0; row < ROI_H; row++)
        memset(y + row * ys, 16, (size_t)ROI_W);
    for (int row = 0; row < ROI_H / 2; row++)
        memset(uv + row * uvs, 128, (size_t)ROI_W);
    for (int row = 30; row < 120; row++)
        memset(y + row * ys + 40, 180, 80);

    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = ROI_W;
    fm->source_frame_height = ROI_H;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = 1;
    obj->class_id = 0;
    obj->rect_params.left = 40;
    obj->rect_params.top = 30;
    obj->rect_params.width = 80;
    obj->rect_params.height = 90;
    nvds_add_obj_meta_to_frame(fm, obj, NULL);

    gboolean ran = nvinfer_engine_infer_objects(eng, &vf, fm, batch);
    CHECK(ran == TRUE, "infer_objects resnet50");
    CHECK(obj->classifier_meta_list != NULL, "preflight classifier meta attached");
    if (obj->classifier_meta_list) {
        NvDsClassifierMeta *cm = (NvDsClassifierMeta *)obj->classifier_meta_list->data;
        CHECK(cm && cm->unique_component_id == 2, "classifier unique_component_id is sgie id");
        CHECK(cm && cm->label_info_list != NULL, "NvDsLabelInfo on classifier");
        if (cm && cm->label_info_list) {
            NvDsLabelInfo *li = (NvDsLabelInfo *)cm->label_info_list->data;
            CHECK(li != NULL, "label info");
            if (li)
                printf("nvinfer_roi: preflight class_id=%u prob=%f label=%s\n", li->result_class_id,
                       (double)li->result_prob, li->result_label);
        }
    }
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
    return 1;
}

static int test_resnet(void)
{
    if (getenv("NVINFER_FORCE_SKIP")) {
        printf("SKIP: libmigraphx_c.so not found (cpu-ci / no MIGraphX)\n");
        return 0;
    }
    void *h = load_mgx();
    if (!h) {
        printf("SKIP: libmigraphx_c.so not found (cpu-ci / no MIGraphX)\n");
        return 0;
    }
    dlclose(h);

    char onnx[512];
    static const char *names[] = {"resnet50-v2-7.onnx", "resnet50.onnx", NULL};
    if (!find_onnx(onnx, sizeof onnx, names)) {
        printf("SKIP: resnet50-v2-7.onnx not found (cpu-ci / no weights)\n");
        return 0;
    }
    printf("nvinfer_roi: using %s\n", onnx);

    char dir[] = "/tmp/nvinfer-roi-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp roi");
    char cache[256], cfg[256];
    snprintf(cache, sizeof cache, "%s/mxr", dir);
    snprintf(cfg, sizeof cfg, "%s/sgie.txt", dir);
    mkdir(cache, 0755);
    write_sgie_cfg(cfg, onnx);

    preflight_resnet(onnx, cache);

    /* Matching PGIE box, plus three gated negatives from the design table. */
    static const SynthBox boxes[] = {
        {1, 0, 40.f, 30.f, 80.f, 90.f},   /* operate-on-gie-id=1, class 0, large */
        {99, 0, 160.f, 40.f, 70.f, 70.f}, /* wrong gie */
        {1, 0, 10.f, 10.f, 8.f, 8.f},     /* below min size */
        {1, 7, 200.f, 120.f, 60.f, 60.f}, /* class-id not in operate-on-class-ids */
    };
    RoiCtx ctx;
    run_sgie_pipeline(cfg, boxes, 4, RESNET_FRAMES, 180 * GST_SECOND, &ctx);
    CHECK(ctx.frames_with_batch >= 1, "resnet secondary batch meta");
    CHECK(ctx.obj_total >= 1, "resnet secondary saw injected objects");
    CHECK(ctx.cls_on_gie1 >= 1, "matching object got NvDsClassifierMeta");
    CHECK(ctx.cls_on_gie99 == 0, "operate-on-gie-id skipped other GIE");
    CHECK(ctx.cls_on_tiny == 0, "input-object-min-width/height skipped tiny box");
    CHECK(ctx.cls_on_class7 == 0, "operate-on-class-ids skipped class 7");
    CHECK(ctx.last_class_id >= 0, "argmax class_id attached");
    printf("nvinfer_roi resnet: objs=%u cls_match=%u cls_wrong_gie=%u cls_tiny=%u "
           "cls_class7=%u last_class=%d\n",
           ctx.obj_total, ctx.cls_on_gie1, ctx.cls_on_gie99, ctx.cls_on_tiny, ctx.cls_on_class7,
           ctx.last_class_id);
    return g_fail;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "register");
    const char *mode = argc > 1 ? argv[1] : "dummy";
    int rc;
    if (strcmp(mode, "resnet") == 0)
        rc = test_resnet();
    else
        rc = test_dummy();
    if (rc) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer_roi %s: all checks passed\n", mode);
    return 0;
}
