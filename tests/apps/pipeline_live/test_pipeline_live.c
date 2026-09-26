/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * One live pipeline using convert (RGBA↔NV12), secondary nvinfer (ROI on
 * RGBA), nvmsgconv, nvmsgbroker.
 *
 * Contract (DS app shape), not a mirror of this file:
 *   videotestsrc RGBA → nvvideoconvert NV12 → mux → nvvideoconvert RGBA
 *     → nvinfer process-mode=2 → nvdsosd → nvmsgconv → nvmsgbroker
 *   Probe injects one bbox (dummy PGIE does not). PLAYING → EOS.
 *   dummy=true: file: adapter writes the broker stub token.
 *   dummy=false: <dir>/live contains JSON from nvmsgconv dummy-payload
 *     (objectId / dummy from msg2p), not only the six-byte stub.
 *
 * Dummy: no ONNX. Resnet: SKIP without resnet50-v2-7.onnx / libmigraphx_c.
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif
#ifndef PIPELINE_LIVE_REPO_ROOT
#define PIPELINE_LIVE_REPO_ROOT "."
#endif

#define FRAME_W 320
#define FRAME_H 240
#define BOX_LEFT 20
#define BOX_TOP 20
#define BOX_W 40
#define BOX_H 30

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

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

static int find_onnx(char *out, size_t n)
{
    static const char *names[] = {"resnet50-v2-7.onnx", NULL};
    const char *roots[] = {
        getenv("MAINSTREAM_MODELS_DIR"),
        PIPELINE_LIVE_REPO_ROOT "/tests/models",
        PIPELINE_LIVE_REPO_ROOT "/docs/research/inference/models",
        PIPELINE_LIVE_REPO_ROOT "/../mainstream-models/docs/research/inference/models",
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

static int have_migraphx(void)
{
    const char *env = getenv("MIGRAPHX_LIB");
    const char *cands[] = {env, "libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                           "/opt/rocm/lib/libmigraphx_c.so.3"};
    for (size_t i = 0; i < sizeof cands / sizeof cands[0]; i++) {
        if (!cands[i] || !cands[i][0])
            continue;
        void *h = dlopen(cands[i], RTLD_LAZY);
        if (h) {
            dlclose(h);
            return 1;
        }
    }
    return 0;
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
          "network-type=1\n"
          "infer-dims=3;224;224\n"
          "gie-unique-id=2\n"
          "process-mode=2\n"
          "interval=0\n",
          f);
    fclose(f);
}

static void write_resnet_cfg(const char *path, const char *onnx)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "resnet cfg");
    if (!f)
        return;
    fprintf(f,
            "[property]\n"
            "gpu-id=0\n"
            "onnx-file=%s\n"
            "net-scale-factor=0.00392156862745098\n"
            "model-color-format=0\n"
            "infer-dims=3;224;224\n"
            "batch-size=1\n"
            "network-mode=0\n"
            "network-type=1\n"
            "gie-unique-id=2\n"
            "process-mode=2\n"
            "operate-on-gie-id=-1\n",
            onnx);
    fclose(f);
}

static GstPadProbeReturn inject_bbox(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    (void)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    NvDsFrameMeta *frame = nvds_get_nth_frame_meta(batch->frame_meta_list, 0);
    if (!frame)
        return GST_PAD_PROBE_OK;
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    if (!obj)
        return GST_PAD_PROBE_OK;
    obj->class_id = 0;
    obj->unique_component_id = 1;
    obj->rect_params.left = BOX_LEFT;
    obj->rect_params.top = BOX_TOP;
    obj->rect_params.width = BOX_W;
    obj->rect_params.height = BOX_H;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    return GST_PAD_PROBE_OK;
}

/* True if file is only the broker stub token (optional NULs/newlines). */
static int is_stub_dummy_only(const char *buf, size_t n)
{
    size_t i = 0;
    int saw = 0;
    while (i < n) {
        if (buf[i] == '\n' || buf[i] == '\0') {
            i++;
            continue;
        }
        if (i + 5 <= n && memcmp(buf + i, "dummy", 5) == 0) {
            saw = 1;
            i += 5;
            continue;
        }
        return 0;
    }
    return saw;
}

static int read_live(const char *dir, char *buf, size_t cap, size_t *out_n)
{
    char path[768];
    snprintf(path, sizeof path, "%s/live", dir);
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    if (out_n)
        *out_n = n;
    return 1;
}

static int file_has_stub_dummy(const char *dir)
{
    char buf[256];
    size_t n = 0;
    if (!read_live(dir, buf, sizeof buf, &n))
        return 0;
    return is_stub_dummy_only(buf, n);
}

static int file_has_msg2p_json(const char *dir)
{
    char buf[4096];
    size_t n = 0;
    if (!read_live(dir, buf, sizeof buf, &n))
        return 0;
    if (n <= 6)
        return 0;
    if (is_stub_dummy_only(buf, n))
        return 0;
    /* nvmsgconv dummy-payload JSON carries objectId (value "dummy" from msg2p). */
    return strstr(buf, "objectId") != NULL;
}

static void run_pipe(const char *cfg, const char *outdir, int broker_dummy)
{
    char *desc = g_strdup_printf(
        "videotestsrc num-buffers=4 pattern=ball ! "
        "video/x-raw,format=RGBA,width=%d,height=%d,framerate=30/1 ! "
        "nvvideoconvert ! video/x-raw,format=NV12 ! "
        "nvstreammux name=mux batch-size=1 width=%d height=%d batched-push-timeout=40000 ! "
        "nvvideoconvert ! video/x-raw,format=RGBA ! "
        "nvinfer name=sgie process-mode=2 config-file-path=%s ! "
        "nvdsosd ! "
        "nvmsgconv dummy-payload=true ! "
        "nvmsgbroker dummy=%s conn-str=file:%s topic=live",
        FRAME_W, FRAME_H, FRAME_W, FRAME_H, cfg, broker_dummy ? "true" : "false", outdir);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse pipeline");
    if (!pipe) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    GstElement *sgie = gst_bin_get_by_name(GST_BIN(pipe), "sgie");
    CHECK(sgie != NULL, "nvinfer in bin");
    if (sgie) {
        GstPad *sink = gst_element_get_static_pad(sgie, "sink");
        CHECK(sink != NULL, "nvinfer sink");
        if (sink)
            gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, inject_bbox, NULL, NULL);
        if (sink)
            gst_object_unref(sink);
        gst_object_unref(sgie);
    }
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    if (sr != GST_STATE_CHANGE_FAILURE) {
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 120 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        CHECK(msg != NULL, "bus message");
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "ERROR: %s %s\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, "pipeline ERROR");
        }
        else {
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
        }
        if (msg)
            gst_message_unref(msg);
        gst_object_unref(bus);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    if (broker_dummy)
        CHECK(file_has_stub_dummy(outdir), "file adapter wrote dummy stub");
    else
        CHECK(file_has_msg2p_json(outdir), "file adapter wrote msg2p JSON (not stub dummy)");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    const char *mode = argc > 1 ? argv[1] : "dummy";
    try_load("gstnvvideoconvert");
    try_load("gstnvmultistream");
    try_load("gstnvinfer");
    try_load("gstnvdsosd");
    try_load("gstnvmsgconv");
    try_load("gstnvmsgbroker");

    char tmpl[] = "/tmp/pipeline-live-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir)
        return 1;
    char cfg[256];
    snprintf(cfg, sizeof cfg, "%s/nvinfer.txt", dir);

    if (strcmp(mode, "resnet") == 0) {
        char onnx[512];
        if (!find_onnx(onnx, sizeof onnx) || !have_migraphx()) {
            printf("SKIP no resnet50 ONNX or libmigraphx_c\n");
            return 0;
        }
        write_resnet_cfg(cfg, onnx);
        printf("pipeline_live resnet: %s\n", onnx);
        run_pipe(cfg, dir, 0);
        if (g_fail) {
            fprintf(stderr, "%d FAIL\n", g_fail);
            return 1;
        }
        printf("pipeline_live resnet: ok\n");
        return 0;
    }

    write_dummy_cfg(cfg);
    char stubdir[768];
    char jsondir[768];
    snprintf(stubdir, sizeof stubdir, "%s/stub", dir);
    snprintf(jsondir, sizeof jsondir, "%s/json", dir);
    CHECK(mkdir(stubdir, 0700) == 0, "mkdir stub outdir");
    CHECK(mkdir(jsondir, 0700) == 0, "mkdir json outdir");
    /* Keep dummy=true working, then dummy=false must publish conv JSON. */
    run_pipe(cfg, stubdir, 1);
    run_pipe(cfg, jsondir, 0);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("pipeline_live dummy: ok\n");
    return 0;
}
