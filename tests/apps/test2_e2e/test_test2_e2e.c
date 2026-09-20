/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * test2 e2e — deepstream-test2 shape (packet test2-e2e / #83).
 *
 * Contract, written before the app (not a pad-probe PGIE stand-in, not
 * unmodified deepstream_test2_app.c, not ROI/secondary):
 *
 *   appsrc NV12 → nvstreammux → nvinfer (primary) → nvtracker → nvdsosd
 *     → nvvideoconvert → nvv4l2h264enc → appsink
 *
 * Elements are factory-made from MODULE plugins in GST_PLUGIN_DIR
 * (gstnvinfer.so + gstnvtracker.so loaded the same way as nvinfer_e2e).
 *
 * Dummy (cpu-ci, no onnx / no libmigraphx_c): PLAYING → EOS, mux batch
 * meta present, encoder emits ≥1 buffer. nvtracker dummy passthrough OK.
 *
 * YOLO (this box): yolo11n.onnx + infer-dims=3;640;640. When nvinfer
 * produces NvDsObjectMeta, at least one object_id != UNTRACKED_OBJECT_ID
 * (default IOU; ll-lib-file empty). Zero boxes still PASS if the engine
 * is ready (not dummy) and provider_run succeeds.
 */
#include <dlfcn.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif
#ifndef TEST2_E2E_REPO_ROOT
#define TEST2_E2E_REPO_ROOT "."
#endif
#ifndef TEST2_E2E_SOURCE_DIR
#define TEST2_E2E_SOURCE_DIR "."
#endif

#define DUMMY_W 320
#define DUMMY_H 240
#define YOLO_W 640
#define YOLO_H 640
#define DUMMY_FRAMES 4
#define YOLO_FRAMES 4

static int g_fail;
static int g_dummy_log;
static int g_run_failed_log;
static int g_tracker_dummy_log;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    guint frames_with_batch;
    guint frames_with_obj;
    guint encoded;
    guint obj_total;
    guint tracked;
} E2eCtx;

static int file_exists(const char *p)
{
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void try_load(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.so", GST_PLUGIN_DIR, name);
    GError *err = NULL;
    GstPlugin *p = gst_plugin_load_file(path, &err);
    if (!p) {
        fprintf(stderr, "load %s: %s\n", path, err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        return;
    }
    gst_object_unref(p);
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
        TEST2_E2E_REPO_ROOT "/tests/models",
        TEST2_E2E_REPO_ROOT "/docs/research/inference/models",
        TEST2_E2E_REPO_ROOT "/../mainstream-models/docs/research/inference/models",
        "/home/jonas/Dev/mainstream-models/docs/research/inference/models",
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

/* Dark field + person-like figure + bright ball so NMS has a chance. */
static void paint_pattern(GstVideoFrame *f)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    guint8 *y = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
    gint ys = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    gint uvs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
    for (int row = 0; row < h; row++)
        memset(y + row * ys, 16, (size_t)w);
    for (int row = 0; row < h / 2; row++)
        memset(uv + row * uvs, 128, (size_t)w);

    int hx = w * 35 / 100, hy = h * 22 / 100, hr = w * 8 / 100;
    int tx = hx - w * 5 / 100, ty = hy + hr, tw = w * 10 / 100, th = h * 28 / 100;
    int bx = w * 72 / 100, by = h * 58 / 100, br = w * 11 / 100;

    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            int dx = col - hx, dy = row - hy;
            int in_head = dx * dx + dy * dy <= hr * hr;
            int in_torso = col >= tx && col < tx + tw && row >= ty && row < ty + th;
            dx = col - bx;
            dy = row - by;
            int in_ball = dx * dx + dy * dy <= br * br;
            if (!in_head && !in_torso && !in_ball)
                continue;
            y[row * ys + col] = in_ball ? 210 : in_head ? 180 : 90;
            if ((row & 1) == 0 && (col & 1) == 0) {
                guint8 *p = uv + (row / 2) * uvs + col;
                if (in_ball) {
                    p[0] = 80;
                    p[1] = 180;
                }
                else if (in_head) {
                    p[0] = 108;
                    p[1] = 154;
                }
                else {
                    p[0] = 160;
                    p[1] = 90;
                }
            }
        }
    }
}

static GstBuffer *make_nv12_buffer(int w, int h, GstClockTime pts)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        paint_pattern(&f);
        gst_video_frame_unmap(&f);
    }
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static GstPadProbeReturn tracker_src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    E2eCtx *ctx = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    ctx->frames_with_batch++;
    NvDsFrameMeta *frame = nvds_get_nth_frame_meta(batch->frame_meta_list, 0);
    if (!frame)
        return GST_PAD_PROBE_OK;
    guint n = 0, tracked = 0;
    for (NvDsMetaList *l = frame->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *obj = (NvDsObjectMeta *)l->data;
        n++;
        if (obj && obj->object_id != UNTRACKED_OBJECT_ID)
            tracked++;
    }
    if (n > 0) {
        ctx->frames_with_obj++;
        ctx->obj_total += n;
        ctx->tracked += tracked;
    }
    return GST_PAD_PROBE_OK;
}

static void nvinfer_log(GstDebugCategory *cat, GstDebugLevel level, const gchar *file,
                        const gchar *function, gint line, GObject *object, GstDebugMessage *message,
                        gpointer user)
{
    (void)cat;
    (void)level;
    (void)file;
    (void)function;
    (void)line;
    (void)object;
    (void)user;
    const gchar *m = gst_debug_message_get(message);
    if (!m)
        return;
    if (strstr(m, "dummy passthrough"))
        g_dummy_log++;
    if (strstr(m, "provider_run failed"))
        g_run_failed_log++;
    if (strstr(m, "NvMOT not ready") || strstr(m, "ll-lib-file dlopen failed") ||
        strstr(m, "NvMOT_Init failed"))
        g_tracker_dummy_log++;
}

static void write_dummy_cfg(const char *path)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "dummy cfg");
    if (!f)
        return;
    fputs("[property]\n"
          "gpu-id=0\n"
          "batch-size=1\n"
          "network-mode=0\n"
          "network-type=0\n"
          "infer-dims=3;640;640\n"
          "gie-unique-id=1\n"
          "interval=0\n",
          f);
    fclose(f);
}

static void write_yolo_cfg(const char *path, const char *onnx, const char *labels)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "yolo cfg");
    if (!f)
        return;
    fprintf(f,
            "[property]\n"
            "gpu-id=0\n"
            "net-scale-factor=0.00392156862745098\n"
            "model-color-format=0\n"
            "onnx-file=%s\n"
            "infer-dims=3;640;640\n"
            "batch-size=1\n"
            "labelfile-path=%s\n"
            "network-mode=0\n"
            "num-detected-classes=80\n"
            "gie-unique-id=1\n"
            "network-type=0\n"
            "cluster-mode=2\n"
            "maintain-aspect-ratio=1\n"
            "symmetric-padding=1\n"
            "process-mode=1\n"
            "\n"
            "[class-attrs-all]\n"
            "pre-cluster-threshold=0.10\n"
            "nms-iou-threshold=0.45\n"
            "topk=20\n",
            onnx, labels);
    fclose(f);
}

static GstElement *make_pipe(const char *cfg, int w, int h)
{
    char launch[2048];
    /* Profile=7 is High444: nvv4l2h264enc then omits option-string
     * profile=baseline, which this tree's x264enc rejects. ll-lib-file
     * omitted → builtin NvMOT IOU (empty is OK). */
    snprintf(launch, sizeof launch,
             "appsrc name=src format=time is-live=false block=true ! "
             "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! "
             "nvstreammux name=mux batch-size=1 width=%d height=%d "
             "batched-push-timeout=40000 ! "
             "nvinfer name=pgie config-file-path=%s ! "
             "nvtracker name=tracker ! "
             "nvdsosd name=osd process-mode=0 ! "
             "nvvideoconvert ! "
             "nvv4l2h264enc name=enc hw-encode=false Profile=7 ! "
             "appsink name=sink sync=false max-buffers=16 drop=false",
             w, h, w, h, cfg);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        CHECK(0, "parse test2-shape pipeline");
    }
    return pipe;
}

static void run_pipeline(GstElement *pipe, int w, int h, int nframes, GstClockTime eos_wait,
                         E2eCtx *ctx)
{
    GstElement *tracker = gst_bin_get_by_name(GST_BIN(pipe), "tracker");
    CHECK(tracker != NULL, "nvtracker in bin");
    if (tracker) {
        GstPad *srcpad = gst_element_get_static_pad(tracker, "src");
        CHECK(srcpad != NULL, "nvtracker src");
        if (srcpad)
            gst_pad_add_probe(srcpad, GST_PAD_PROBE_TYPE_BUFFER, tracker_src_probe, ctx, NULL);
        if (srcpad)
            gst_object_unref(srcpad);
        gst_object_unref(tracker);
    }

    printf("test2_e2e: set_state PLAYING (%dx%d, %d frames)\n", w, h, nframes);
    fflush(stdout);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    if (sr == GST_STATE_CHANGE_FAILURE)
        return;

    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    CHECK(src && sink, "appsrc/appsink");
    char caps_s[160];
    snprintf(caps_s, sizeof caps_s, "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1", w,
             h);
    GstCaps *caps = gst_caps_from_string(caps_s);
    gst_app_src_set_caps(GST_APP_SRC(src), caps);
    gst_caps_unref(caps);

    for (int i = 0; i < nframes; i++) {
        GstBuffer *buf = make_nv12_buffer(w, h, (GstClockTime)i * GST_SECOND / 30);
        GstFlowReturn fr = gst_app_src_push_buffer(GST_APP_SRC(src), buf);
        CHECK(fr == GST_FLOW_OK, "appsrc push");
    }
    CHECK(gst_app_src_end_of_stream(GST_APP_SRC(src)) == GST_FLOW_OK, "appsrc EOS");

    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg = NULL;
    GstClockTime start = gst_util_get_timestamp();
    while (gst_util_get_timestamp() - start < eos_wait) {
        if (sink) {
            GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 50 * GST_MSECOND);
            if (sample) {
                GstBuffer *obuf = gst_sample_get_buffer(sample);
                if (obuf && gst_buffer_get_size(obuf) > 0)
                    ctx->encoded++;
                gst_sample_unref(sample);
                continue;
            }
        }
        msg =
            gst_bus_timed_pop_filtered(bus, 50 * GST_MSECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        if (msg)
            break;
    }
    CHECK(msg != NULL, "got EOS or error");
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "pipeline error: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, "pipeline EOS");
        }
        else {
            CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "pipeline EOS");
        }
        gst_message_unref(msg);
    }
    while (sink) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 0);
        if (!sample)
            break;
        GstBuffer *obuf = gst_sample_get_buffer(sample);
        if (obuf && gst_buffer_get_size(obuf) > 0)
            ctx->encoded++;
        gst_sample_unref(sample);
    }

    gst_element_set_state(pipe, GST_STATE_NULL);
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(bus);
}

static void test_factories(void)
{
    static const char *names[] = {"nvvideoconvert", "nvstreammux", "nvinfer",
                                  "nvtracker",      "nvdsosd",     "nvv4l2h264enc"};
    for (int i = 0; i < 6; i++) {
        GstElement *e = gst_element_factory_make(names[i], NULL);
        CHECK(e != NULL, names[i]);
        if (e)
            gst_object_unref(e);
    }
}

static int test_dummy(void)
{
    char dir[] = "/tmp/test2-e2e-dummy-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp dummy");
    char cfg[256];
    snprintf(cfg, sizeof cfg, "%s/dummy.txt", dir);
    write_dummy_cfg(cfg);

    E2eCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    GstElement *pipe = make_pipe(cfg, DUMMY_W, DUMMY_H);
    if (!pipe)
        return 1;
    run_pipeline(pipe, DUMMY_W, DUMMY_H, DUMMY_FRAMES, 20 * GST_SECOND, &ctx);
    CHECK(ctx.frames_with_batch >= 1, "NvDsBatchMeta after mux/nvinfer/nvtracker");
    CHECK(ctx.encoded >= 1, "nvv4l2h264enc emitted coded bytes");
    gst_object_unref(pipe);
    printf("test2_e2e dummy: batch=%u encoded=%u tracked=%u (dummy passthrough EOS)\n",
           ctx.frames_with_batch, ctx.encoded, ctx.tracked);
    return g_fail;
}

static int preflight_yolo(const char *onnx, const char *cache)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    cfg.network_type = 0;
    cfg.network_mode = 0;
    cfg.infer_c = 3;
    cfg.infer_h = 640;
    cfg.infer_w = 640;
    cfg.batch_size = 1;
    cfg.num_classes = 80;
    cfg.cluster_mode = 2;
    cfg.precluster = 0.10f;
    cfg.nms_iou = 0.45f;
    cfg.topk = 20;
    cfg.net_scale = 0.00392156862745098f;
    cfg.maintain_aspect = TRUE;
    cfg.symmetric_padding = TRUE;
    cfg.unique_id = 1;
    if (cache && cache[0])
        setenv("MAINSTREAM_MXR_CACHE", cache, 1);

    printf("test2_e2e: engine_open yolo11n infer-dims=3;640;640\n");
    fflush(stdout);
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "engine_open yolo11n (infer-dims)");
    if (!eng)
        return 0;
    CHECK(nvinfer_engine_ready(eng), "engine ready");
    CHECK(nvinfer_engine_backend(eng) && strcmp(nvinfer_engine_backend(eng), "migraphx") == 0,
          "backend migraphx");

    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, YOLO_W, YOLO_H);
    GstBuffer *buf = make_nv12_buffer(YOLO_W, YOLO_H, 0);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map preflight frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = YOLO_W;
    fm->source_frame_height = YOLO_H;
    nvds_add_frame_meta_to_batch(batch, fm);
    gboolean ran = nvinfer_engine_infer_frame(eng, &vf, fm, batch);
    CHECK(ran == TRUE, "provider_run yolo11n (not dummy)");
    guint nobj = 0;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next)
        nobj++;
    printf("test2_e2e: preflight provider_run ok, NvDsObjectMeta=%u\n", nobj);
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
    return (int)nobj;
}

static int test_yolo(void)
{
    if (getenv("TEST2_FORCE_SKIP") || getenv("NVINFER_FORCE_SKIP")) {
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
    static const char *yolo_names[] = {"yolo11n.onnx", "yolov8n.onnx", "yolov8s.onnx", NULL};
    if (!find_onnx(onnx, sizeof onnx, yolo_names)) {
        printf("SKIP: yolo11n.onnx not found (cpu-ci / no weights)\n");
        return 0;
    }
    printf("test2_e2e: using %s\n", onnx);

    char dir[] = "/tmp/test2-e2e-yolo-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp yolo");
    char cache[256], cfg[256];
    snprintf(cache, sizeof cache, "%s/mxr", dir);
    snprintf(cfg, sizeof cfg, "%s/pgie.txt", dir);
    mkdir(cache, 0755);
    write_yolo_cfg(cfg, onnx, TEST2_E2E_SOURCE_DIR "/labels_coco.txt");

    g_dummy_log = 0;
    g_run_failed_log = 0;
    g_tracker_dummy_log = 0;
    gst_debug_add_log_function(nvinfer_log, NULL, NULL);
    gst_debug_set_threshold_for_name("nvinfer", GST_LEVEL_WARNING);
    gst_debug_set_threshold_for_name("nvtracker", GST_LEVEL_WARNING);

    int pre_objs = preflight_yolo(onnx, cache);
    (void)pre_objs;

    E2eCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    GstElement *pipe = make_pipe(cfg, YOLO_W, YOLO_H);
    if (!pipe)
        return 1;
    run_pipeline(pipe, YOLO_W, YOLO_H, YOLO_FRAMES, 180 * GST_SECOND, &ctx);
    CHECK(ctx.frames_with_batch >= 1, "NvDsBatchMeta after mux/nvinfer/nvtracker");
    CHECK(ctx.encoded >= 1, "nvv4l2h264enc emitted coded bytes");
    CHECK(g_dummy_log == 0, "nvinfer/nvtracker did not dummy-out (engine ready)");
    CHECK(g_run_failed_log == 0, "provider_run did not fail in pipeline");
    CHECK(g_tracker_dummy_log == 0, "nvtracker used builtin IOU (not dummy)");
    if (ctx.obj_total > 0) {
        CHECK(ctx.tracked >= 1, "object_id != UNTRACKED_OBJECT_ID on at least one object");
        printf("test2_e2e yolo: objects=%u tracked=%u frames_with_obj=%u encoded=%u\n",
               ctx.obj_total, ctx.tracked, ctx.frames_with_obj, ctx.encoded);
    }
    else
        printf("test2_e2e yolo: 0 NvDsObjectMeta on synthetic NV12 (engine ran, not dummy); "
               "encoded=%u tracked=%u\n",
               ctx.encoded, ctx.tracked);
    gst_object_unref(pipe);
    return g_fail;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    const char *mode = argc > 1 ? argv[1] : "dummy";
    try_load("gstnvvideoconvert");
    try_load("gstnvmultistream");
    try_load("gstnvdsosd");
    try_load("gstnvv4l2enc");
    try_load("gstnvinfer");
    try_load("gstnvtracker");
    test_factories();
    if (strcmp(mode, "yolo") == 0) {
        if (test_yolo()) {
            fprintf(stderr, "%d checks failed\n", g_fail);
            return 1;
        }
        printf("test2_e2e yolo: all checks passed\n");
        return 0;
    }
    if (test_dummy()) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("test2_e2e dummy: all checks passed\n");
    return 0;
}
