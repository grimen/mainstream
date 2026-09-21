/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-app / test5-shaped YAML graph (packet #208).
 *
 * Contract, written before the app (not a mirror of NVIDIA CUDA
 * deepstream-app, not unmodified deepstream_test5_app_main.c):
 *
 *   YAML keys subset of test1/test5: source uri (or generated clip),
 *   streammux batch-size/width/height, primary-gie config-file,
 *   tracker ll-lib-file optional, osd, tiled-display/tiler, sink fakesink.
 *
 *   Graph: source → nvstreammux → nvinfer → nvtracker → nvmultistreamtiler
 *          → nvdsosd → fakesink
 *
 *   Dummy nvinfer (no YOLO onnx). PLAYING → EOS, ≥1 buffer, NvDsBatchMeta
 *   present. SKIP without nvv4l2decoder / nvinfer factories.
 */
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#include "gstnvdsmeta.h"
#include "mainstream_app.h"
#include "nvds_yml_parser.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif
#ifndef DEEPSTREAM_APP_BIN
#define DEEPSTREAM_APP_BIN ""
#endif

#define FRAME_W 320
#define FRAME_H 240
#define NUM_BUFFERS 8

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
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
        return;
    }
    gst_object_unref(p);
}

static void write_pgie_dummy(const char *path)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "dummy pgie");
    if (!f)
        return;
    fputs("[property]\n"
          "gpu-id=0\n"
          "batch-size=1\n"
          "network-mode=0\n"
          "network-type=0\n"
          "infer-dims=3;640;640\n"
          "gie-unique-id=1\n"
          "interval=0\n"
          "process-mode=1\n",
          f);
    fclose(f);
}

static void write_app_yml(const char *path, const char *pgie, const char *uri)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "app yml");
    if (!f)
        return;
    fprintf(f,
            "streammux:\n"
            "  batch-size: 1\n"
            "  width: %d\n"
            "  height: %d\n"
            "  batched-push-timeout: 40000\n"
            "primary-gie:\n"
            "  plugin-type: 0\n"
            "  unique-id: 1\n"
            "  config-file-path: %s\n"
            "tracker:\n"
            "  enable: 1\n"
            "osd:\n"
            "  enable: 1\n"
            "  process-mode: 0\n"
            "  display-text: true\n"
            "  display-bbox: true\n"
            "tiled-display:\n"
            "  enable: 1\n"
            "  rows: 1\n"
            "  columns: 1\n"
            "  width: %d\n"
            "  height: %d\n"
            "sink0:\n"
            "  enable: 1\n"
            "  type: 1\n"
            "  sync: false\n",
            FRAME_W, FRAME_H, pgie, FRAME_W, FRAME_H);
    if (uri && uri[0])
        fprintf(f,
                "source:\n"
                "  uri: %s\n",
                uri);
    fclose(f);
}

static void check_yaml_applied(gchar *yml, const char *pgie_path)
{
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    GstElement *pgie = gst_element_factory_make("nvinfer", NULL);
    GstElement *tracker = gst_element_factory_make("nvtracker", NULL);
    GstElement *osd = gst_element_factory_make("nvdsosd", NULL);
    GstElement *tiler = gst_element_factory_make("nvmultistreamtiler", NULL);
    GstElement *sink = gst_element_factory_make("fakesink", NULL);
    CHECK(mux && pgie && tracker && osd && tiler && sink, "named factories");
    if (!mux || !pgie || !tracker || !osd || !tiler || !sink)
        return;

    NvDsGieType t = NVDS_GIE_PLUGIN_INFER_SERVER;
    CHECK(nvds_parse_gie_type(&t, yml, "primary-gie") == NVDS_YAML_PARSER_SUCCESS, "gie_type");
    CHECK(t == NVDS_GIE_PLUGIN_INFER, "plugin-type 0 → nvinfer");
    CHECK(nvds_parse_streammux(mux, yml, "streammux") == NVDS_YAML_PARSER_SUCCESS, "parse mux");
    CHECK(nvds_parse_gie(pgie, yml, "primary-gie") == NVDS_YAML_PARSER_SUCCESS, "parse gie");
    CHECK(nvds_parse_tracker(tracker, yml, "tracker") == NVDS_YAML_PARSER_SUCCESS, "parse tracker");
    CHECK(nvds_parse_osd(osd, yml, "osd") == NVDS_YAML_PARSER_SUCCESS, "parse osd");
    CHECK(nvds_parse_tiler(tiler, yml, "tiled-display") == NVDS_YAML_PARSER_SUCCESS, "parse tiler");
    CHECK(nvds_parse_fake_sink(sink, yml, "sink0") == NVDS_YAML_PARSER_SUCCESS, "parse sink0");

    guint w = 0, h = 0, bs = 0, uid = 0, rows = 0, cols = 0, tw = 0, th = 0;
    gint timeout = 0, process = -1;
    gchar *cfg = NULL, *ll = (gchar *)"x";
    gboolean disp = FALSE, bbox = FALSE, sync = TRUE;
    g_object_get(mux, "width", &w, "height", &h, "batch-size", &bs, "batched-push-timeout",
                 &timeout, NULL);
    g_object_get(pgie, "unique-id", &uid, "config-file-path", &cfg, NULL);
    g_object_get(tracker, "ll-lib-file", &ll, NULL);
    g_object_get(osd, "process-mode", &process, "display-text", &disp, "display-bbox", &bbox, NULL);
    g_object_get(tiler, "rows", &rows, "columns", &cols, "width", &tw, "height", &th, NULL);
    g_object_get(sink, "sync", &sync, NULL);

    CHECK(w == FRAME_W && h == FRAME_H, "mux width/height from YAML");
    CHECK(bs == 1, "mux batch-size from YAML");
    CHECK(timeout == 40000, "mux batched-push-timeout from YAML");
    CHECK(uid == 1, "nvinfer unique-id from YAML");
    CHECK(cfg && strstr(cfg, pgie_path) != NULL, "nvinfer config-file-path from YAML");
    CHECK(ll == NULL || ll[0] == '\0', "tracker ll-lib-file optional/empty");
    CHECK(process == 0, "osd process-mode from YAML");
    CHECK(disp == TRUE, "osd display-text from YAML");
    CHECK(bbox == TRUE, "osd display-bbox from YAML");
    CHECK(rows == 1 && cols == 1, "tiler rows/columns from YAML");
    CHECK(tw == FRAME_W && th == FRAME_H, "tiler width/height from YAML");
    CHECK(sync == FALSE, "fakesink sync from YAML");

    g_free(cfg);
    g_free(ll);
    gst_object_unref(mux);
    gst_object_unref(pgie);
    gst_object_unref(tracker);
    gst_object_unref(osd);
    gst_object_unref(tiler);
    gst_object_unref(sink);
}

static gboolean generate_clip(const char *path)
{
    const char *enc = NULL;
    const char *parse = have_factory("h264parse") ? "h264parse ! " : "";
    const char *mux = NULL;
    const char *fmt = "I420";
    gchar *desc;
    gboolean ok;
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;

    if (!have_factory("videotestsrc"))
        return FALSE;
    if (have_factory("x264enc"))
        enc = "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=15";
    else if (have_factory("vah264enc")) {
        enc = "vah264enc";
        fmt = "NV12";
    }
    else if (have_factory("nvv4l2h264enc")) {
        enc = "nvv4l2h264enc";
        fmt = "NV12";
    }
    else
        return FALSE;

    if (have_factory("qtmux"))
        mux = "qtmux";
    else if (have_factory("mp4mux"))
        mux = "mp4mux";

    if (mux)
        desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                               "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                               "%s ! %s%s ! filesink location=%s",
                               NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, parse, mux, path);
    else
        desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                               "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                               "%s ! video/x-h264,stream-format=byte-stream,alignment=au ! "
                               "%sfilesink location=%s",
                               NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, parse, path);

    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!pipe) {
        fprintf(stderr, "clip parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    bus = gst_element_get_bus(pipe);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        gst_object_unref(bus);
        gst_object_unref(pipe);
        return FALSE;
    }
    msg = gst_bus_timed_pop_filtered(bus, 25 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return ok && access(path, R_OK) == 0;
}

static void run_app_expect_eos(const char *yml)
{
    MainstreamAppStats st;
    memset(&st, 0, sizeof st);
    int rc = mainstream_app_run(yml, &st);
    CHECK(rc == 0, "mainstream_app_run");
    CHECK(st.eos, "PLAYING → EOS");
    CHECK(st.buffers >= 1, "≥1 buffer");
    CHECK(st.batch_meta >= 1, "NvDsBatchMeta present");
    printf("deepstream_app: buffers=%u batch-meta=%u eos=%d\n", st.buffers, st.batch_meta, st.eos);
}

static void run_cli(const char *yml)
{
    gchar *out = NULL, *err = NULL;
    gint status = 1;
    gchar *argv[] = {(gchar *)DEEPSTREAM_APP_BIN, (gchar *)"-c", (gchar *)yml, NULL};
    GError *gerr = NULL;
    gchar *envp[64];
    guint nenv = 0;
    gchar **cur;
    gboolean have_plugin_path = FALSE;

    if (!DEEPSTREAM_APP_BIN[0] || access(DEEPSTREAM_APP_BIN, X_OK) != 0) {
        fprintf(stderr, "no deepstream-app binary, skip CLI\n");
        return;
    }

    for (cur = environ; cur && *cur && nenv + 2 < G_N_ELEMENTS(envp); cur++) {
        if (g_str_has_prefix(*cur, "GST_PLUGIN_PATH="))
            have_plugin_path = TRUE;
        envp[nenv++] = *cur;
    }
    if (!have_plugin_path) {
        envp[nenv++] = g_strdup_printf("GST_PLUGIN_PATH=%s", GST_PLUGIN_DIR);
    }
    envp[nenv] = NULL;

    if (!g_spawn_sync(NULL, argv, envp, G_SPAWN_DEFAULT, NULL, NULL, &out, &err, &status, &gerr)) {
        fprintf(stderr, "spawn deepstream-app: %s\n", gerr ? gerr->message : "?");
        g_clear_error(&gerr);
        CHECK(0, "spawn deepstream-app -c");
        return;
    }
    if (out && out[0])
        fputs(out, stdout);
    if (err && err[0])
        fputs(err, stderr);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "deepstream-app -c exit 0");
    g_free(out);
    g_free(err);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    try_load("gstnvvideoconvert");
    try_load("gstnvmultistream");
    try_load("gstnvinfer");
    try_load("gstnvtracker");
    try_load("gstnvdsosd");
    try_load("gstnvmultistreamtiler");
    try_load("gstnvurisrcbin");
    try_load("gstnvv4l2dec");
    try_load("gstnvv4l2enc");

    if (!have_factory("nvinfer") || !have_factory("nvv4l2decoder")) {
        printf("SKIP without nvv4l2decoder / nvinfer factories\n");
        return 0;
    }

    char tmpl[] = "/tmp/deepstream-app-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir)
        return 1;
    char pgie[256], yml[256], clip[256], uri[280];
    snprintf(pgie, sizeof pgie, "%s/pgie.txt", dir);
    snprintf(yml, sizeof yml, "%s/dstest5.yml", dir);
    snprintf(clip, sizeof clip, "%s/clip.mp4", dir);

    write_pgie_dummy(pgie);
    write_app_yml(yml, pgie, NULL);
    check_yaml_applied(yml, pgie);
    printf("deepstream_app dummy generated-clip YAML\n");
    run_app_expect_eos(yml);
    run_cli(yml);

    if (generate_clip(clip)) {
        snprintf(uri, sizeof uri, "file://%s", clip);
        write_app_yml(yml, pgie, uri);
        printf("deepstream_app file:// YAML %s\n", uri);
        run_app_expect_eos(yml);
    }
    else {
        printf("deepstream_app: no encoder for file:// clip (generated path already ran)\n");
    }

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("deepstream_app dummy: ok\n");
    return 0;
}
