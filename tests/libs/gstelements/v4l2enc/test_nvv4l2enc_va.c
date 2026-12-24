/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * VA live encode for the three nvv4l2h26*enc factories (packet B5).
 *
 *   Default: SKIP without VA encode support, for CPU-only CTest hosts.
 *   MAINSTREAM_REQUIRE_AMD=1: require H.264/H.265 EncSlice, coded output from
 *   all three wrappers, a VA inner encoder on MAINSTREAM_DRM_DEVICE (default
 *   /dev/dri/renderD128), and no host videoconvert in the VA path; memory:NVMM
 *   input from nvvideoconvert (argv[1]: its plugin) encodes on the VA path.
 *
 * x264enc Profile=7 fallback stays in test_nvv4l2enc / nvinfer_e2e
 * (hw-encode=false). This binary must SKIP on CPU CI (CTest ^SKIP).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/app/gstappsink.h>
#include <gst/gst.h>

#include "gstnvv4l2enc.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    guint coded;
    gboolean va_or_dmabuf_sink;
} ProbeCtx;

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static const char *drm_device(void)
{
    const char *path = g_getenv("MAINSTREAM_DRM_DEVICE");
    return path && path[0] ? path : "/dev/dri/renderD128";
}

static gboolean require_amd(void)
{
    return g_strcmp0(g_getenv("MAINSTREAM_REQUIRE_AMD"), "1") == 0;
}

static gboolean vainfo_encslice(const char *profile)
{
    gchar *out = NULL;
    gchar *err = NULL;
    gint status = 0;
    const gchar *argv[] = {"vainfo", "--display", "drm", "--device", drm_device(), NULL};
    gboolean found = FALSE;
    if (!g_spawn_sync(NULL, (gchar **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, &out, &err,
                      &status, NULL)) {
        g_free(out);
        g_free(err);
        return FALSE;
    }
    if (g_spawn_check_wait_status(status, NULL)) {
        gchar **lines = g_strsplit(out, "\n", -1);
        for (guint i = 0; lines[i]; i++) {
            if (strstr(lines[i], profile) && strstr(lines[i], "VAEntrypointEncSlice")) {
                found = TRUE;
                break;
            }
        }
        g_strfreev(lines);
    }
    g_free(out);
    g_free(err);
    return found;
}

static gboolean caps_is_va_or_dmabuf(const GstCaps *caps)
{
    GstCapsFeatures *feat;

    if (!caps || gst_caps_is_empty(caps) || gst_caps_get_size(caps) == 0)
        return FALSE;
    feat = gst_caps_get_features(caps, 0);
    if (!feat)
        return FALSE;
    return gst_caps_features_contains(feat, "memory:DMABuf") ||
           gst_caps_features_contains(feat, "memory:VAMemory");
}

static const char *inner_factory_name(GstElement *bin, const char *child)
{
    GstElement *e;
    GstElementFactory *f;
    const char *n;

    e = gst_bin_get_by_name(GST_BIN(bin), child);
    if (!e)
        return "";
    f = gst_element_get_factory(e);
    gst_object_unref(e);
    n = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : "";
    return n ? n : "";
}

static gboolean bin_has_child(GstElement *bin, const char *name)
{
    GstElement *e = gst_bin_get_by_name(GST_BIN(bin), name);
    if (!e)
        return FALSE;
    gst_object_unref(e);
    return TRUE;
}

static GstPadProbeReturn coded_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ProbeCtx *ctx = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        ctx->coded++;
    return GST_PAD_PROBE_OK;
}

static gboolean va_encode_available(void)
{
    if (access(drm_device(), F_OK) != 0)
        return FALSE;
    if (!have_factory("vah264enc") && !have_factory("vah264lpenc"))
        return FALSE;
    if (!have_factory("vah265enc") && !have_factory("vah265lpenc"))
        return FALSE;
    return vainfo_encslice("VAProfileH264") && vainfo_encslice("VAProfileHEVC");
}

static void test_va_encode_coded(const char *factory, const char *caps, const char *codec)
{
    GError *err = NULL;
    GstElement *pipe, *nvenc, *inner;
    GstPad *src, *enc_sink;
    GstBus *bus;
    GstMessage *msg;
    ProbeCtx ctx = {0};
    const char *fname;
    gchar *desc;

    desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                           "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! "
                           "%s name=nvenc hw-encode=true iframeinterval=8 ! "
                           "%s fakesink name=sink sync=false",
                           require_amd() ? 90 : 12, require_amd() ? 1920 : 256,
                           require_amd() ? 1080 : 256, factory, caps);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse VA encode pipeline");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse: %s\n", err->message);
            g_error_free(err);
        }
        return;
    }

    nvenc = gst_bin_get_by_name(GST_BIN(pipe), "nvenc");
    CHECK(nvenc != NULL, "nvv4l2h264enc in bin");
    src = nvenc ? gst_element_get_static_pad(nvenc, "src") : NULL;
    CHECK(src != NULL, "nvenc src pad");
    if (src)
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, coded_probe, &ctx, NULL);

    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "VA encode PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "VA encode bus message");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL VA encode: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "VA encode EOS");
    }
    if (msg)
        gst_message_unref(msg);

    fname = nvenc ? inner_factory_name(nvenc, "enc") : "";
    printf("%s inner factory: %s coded=%u\n", factory, fname, ctx.coded);
    CHECK(g_str_has_prefix(fname, "va") && strstr(fname, codec) && g_str_has_suffix(fname, "enc"),
          "inner factory is the requested VA encoder");
    CHECK(nvenc && !bin_has_child(nvenc, "vc"), "no host videoconvert on VA encode path");
    CHECK(ctx.coded >= 1, "at least one coded buffer");

    inner = nvenc ? gst_bin_get_by_name(GST_BIN(nvenc), "enc") : NULL;
    if (inner) {
        gchar *path = NULL;
        g_object_get(inner, "device-path", &path, NULL);
        printf("%s VA device: %s\n", factory, path ? path : "(none)");
        CHECK(g_strcmp0(path, drm_device()) == 0, "VA encoder uses selected DRM device");
        g_free(path);
    }
    enc_sink = inner ? gst_element_get_static_pad(inner, "sink") : NULL;
    if (enc_sink) {
        GstCaps *c = gst_pad_get_current_caps(enc_sink);
        ctx.va_or_dmabuf_sink = caps_is_va_or_dmabuf(c);
        if (c) {
            gchar *s = gst_caps_to_string(c);
            printf("inner encoder sink caps: %s\n", s ? s : "?");
            g_free(s);
            gst_caps_unref(c);
        }
        gst_object_unref(enc_sink);
    }
    if (inner)
        gst_object_unref(inner);
    if (nvenc && bin_has_child(nvenc, "vapost"))
        CHECK(ctx.va_or_dmabuf_sink, "vapostproc → encoder is VAMemory/DMABuf");

    if (src)
        gst_object_unref(src);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (nvenc)
        gst_object_unref(nvenc);
    gst_object_unref(pipe);
}

/* Stock DeepStream pipelines feed the encoder video/x-raw(memory:NVMM) from nvvideoconvert
 * (Gst-nvvideo4linux2 encoder input). That input encodes on the VA path, one AU per frame. */
static void test_va_encode_nvmm_input(const char *convert_plugin, const char *factory,
                                      const char *codec)
{
    GError *err = NULL;
    GstPlugin *plugin = convert_plugin ? gst_plugin_load_file(convert_plugin, &err) : NULL;
    CHECK(plugin != NULL, "load the nvvideoconvert plugin");
    g_clear_error(&err);
    if (!plugin)
        return;
    gst_object_unref(plugin);
    gchar *desc = g_strdup_printf("videotestsrc num-buffers=12 ! "
                                  "video/x-raw,format=NV12,width=256,height=256,framerate=30/1 ! "
                                  "nvvideoconvert ! video/x-raw(memory:NVMM),format=NV12 ! "
                                  "%s name=nvenc hw-encode=true ! fakesink sync=false",
                                  factory);
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "parse NVMM-input VA encode pipeline");
    g_clear_error(&err);
    if (!pipe)
        return;
    ProbeCtx ctx = {0};
    GstElement *nvenc = gst_bin_get_by_name(GST_BIN(pipe), "nvenc");
    GstPad *src = gst_element_get_static_pad(nvenc, "src");
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, coded_probe, &ctx, NULL);
    GstBus *bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "NVMM-input VA encode PLAYING");
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "NVMM-input VA encode reaches EOS");
    if (msg)
        gst_message_unref(msg);
    const char *fname = inner_factory_name(nvenc, "enc");
    printf("%s NVMM input: inner factory %s coded=%u\n", factory, fname, ctx.coded);
    CHECK(g_str_has_prefix(fname, "va") && strstr(fname, codec), "NVMM input: VA encoder");
    CHECK(ctx.coded == 12, "NVMM input: one coded AU per frame");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(src);
    gst_object_unref(nvenc);
    gst_object_unref(pipe);
}

/* DS nvv4l2h26*enc output keeps the input timestamps (Gst-nvvideo4linux2
 * encoder: no reordering at the default num-B-Frames=0). With B frames the
 * coded order differs, but every frame keeps its input running time. A
 * flushing seek before PLAYING restarts the stream on the same timeline. */
static void test_va_timeline(const char *factory, guint bframes, gboolean seek)
{
    gchar *desc = g_strdup_printf("videotestsrc num-buffers=8 ! "
                                  "video/x-raw,format=NV12,width=176,height=144,framerate=25/1 ! "
                                  "%s name=nvenc hw-encode=true num-B-Frames=%u iframeinterval=8 ! "
                                  "appsink name=out sync=false",
                                  factory, bframes);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "parse VA timeline pipeline");
    g_clear_error(&err);
    if (!pipe)
        return;
    GstElement *nvenc = gst_bin_get_by_name(GST_BIN(pipe), "nvenc");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    if (seek) {
        CHECK(gst_element_set_state(pipe, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
              "timeline PAUSED");
        CHECK(gst_element_get_state(pipe, NULL, NULL, 10 * GST_SECOND) == GST_STATE_CHANGE_SUCCESS,
              "timeline prerolls");
        CHECK(gst_element_seek_simple(pipe, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH, 0),
              "flushing seek to the start");
    }
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "timeline PLAYING");
    guint count = 0, in_order = 0, seen = 0;
    GstSample *sample;
    while ((sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 10 * GST_SECOND))) {
        GstBuffer *b = gst_sample_get_buffer(sample);
        const GstSegment *seg = gst_sample_get_segment(sample);
        GstClockTime want = gst_util_uint64_scale(count, GST_SECOND, 25);
        GstClockTime rt = gst_segment_to_running_time(seg, GST_FORMAT_TIME, GST_BUFFER_PTS(b));
        guint frame = (guint)gst_util_uint64_scale_round(rt, 25, GST_SECOND);
        CHECK(GST_CLOCK_TIME_IS_VALID(rt) && frame < 8 &&
                  rt == gst_util_uint64_scale(frame, GST_SECOND, 25),
              "every coded frame keeps an input running time");
        if (frame < 8)
            seen |= 1u << frame;
        in_order += GST_BUFFER_PTS(b) == want;
        count++;
        gst_sample_unref(sample);
    }
    /* num-buffers counts the frame flushed by the seek, so a seeking run codes
     * one frame fewer; either way frames 0.. are each coded once. */
    CHECK(count == (seek ? 7u : 8u) && seen == (1u << count) - 1, "each input frame is coded once");
    if (!bframes)
        CHECK(in_order == count, "without B frames the output PTS equals the input PTS");
    GstElement *inner = nvenc ? gst_bin_get_by_name(GST_BIN(nvenc), "enc") : NULL;
    if (inner) {
        guint b = G_MAXUINT;
        g_object_get(inner, "b-frames", &b, NULL);
        CHECK(b == bframes, "num-B-Frames reaches the VA encoder");
        gst_object_unref(inner);
    }
    printf("%s timeline: b=%u seek=%d coded=%u in_order=%u\n", factory, bframes, seek, count,
           in_order);
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (nvenc)
        gst_object_unref(nvenc);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

/* Encode sessions one after another in a process, while another VA display is
 * open (#1214): a one-frame session as Savant's encoder check makes, then longer
 * ones. Each reaches EOS with one coded AU per frame, the first one an IRAP
 * picture that h265parse accepts. */
static void test_va_sequential_sessions(void)
{
    static const struct {
        guint frames, width, height;
    } runs[] = {{1, 256, 256}, {30, 1280, 720}, {30, 1280, 720}, {1, 256, 256}, {30, 1280, 720}};
    GstElement *hold = gst_parse_launch("videotestsrc ! video/x-raw,format=NV12 ! vapostproc ! "
                                        "video/x-raw(memory:VAMemory) ! fakesink",
                                        NULL);
    CHECK(hold && gst_element_set_state(hold, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE &&
              gst_element_get_state(hold, NULL, NULL, 10 * GST_SECOND) == GST_STATE_CHANGE_SUCCESS,
          "hold a VA display open");
    for (guint i = 0; i < G_N_ELEMENTS(runs); i++) {
        gchar *desc = g_strdup_printf(
            "videotestsrc num-buffers=%u ! "
            "video/x-raw,format=NV12,width=%u,height=%u,framerate=30/1 ! "
            "nvv4l2h265enc name=nvenc hw-encode=true ! h265parse ! "
            "video/x-h265,stream-format=byte-stream,alignment=au ! appsink name=out sync=false",
            runs[i].frames, runs[i].width, runs[i].height);
        GstElement *pipe = gst_parse_launch(desc, NULL);
        g_free(desc);
        CHECK(pipe != NULL, "parse sequential session");
        if (!pipe)
            break;
        GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
        GstElement *nvenc = gst_bin_get_by_name(GST_BIN(pipe), "nvenc");
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        guint count = 0;
        GstSample *sample;
        while ((sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 15 * GST_SECOND))) {
            GstBuffer *b = gst_sample_get_buffer(sample);
            if (!count)
                CHECK(!GST_BUFFER_FLAG_IS_SET(b, GST_BUFFER_FLAG_DELTA_UNIT),
                      "a session starts with a key frame");
            CHECK(gst_buffer_get_size(b) > 0, "coded AU has data");
            count++;
            gst_sample_unref(sample);
        }
        printf("sequential session %u: inner %s coded=%u of %u\n", i,
               inner_factory_name(nvenc, "enc"), count, runs[i].frames);
        CHECK(count == runs[i].frames && gst_app_sink_is_eos(GST_APP_SINK(sink)),
              "sequential session reaches EOS with every frame");
        CHECK(g_str_has_prefix(inner_factory_name(nvenc, "enc"), "va"), "on the VA encoder");
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(nvenc);
        gst_object_unref(sink);
        gst_object_unref(pipe);
    }
    if (hold) {
        gst_element_set_state(hold, GST_STATE_NULL);
        gst_object_unref(hold);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!va_encode_available()) {
        if (!require_amd()) {
            printf("SKIP no H.264/H.265 VA encode on %s\n", drm_device());
            return 0;
        }
        fprintf(stderr, "FAIL no H.264/H.265 VA encode on %s\n", drm_device());
        return 1;
    }
    CHECK(gst_nv_v4l2_enc_register(NULL), "register nvv4l2h26*enc");
    test_va_sequential_sessions();
    test_va_encode_coded("nvv4l2h264enc", "", "h264");
    test_va_encode_coded("nvv4l2h265enc", "", "h265");
    test_va_encode_coded("nvv4l2h26xenc", "video/x-h265 !", "h265");
    test_va_encode_nvmm_input(argc > 1 ? argv[1] : NULL, "nvv4l2h264enc", "h264");
    test_va_encode_nvmm_input(argc > 1 ? argv[1] : NULL, "nvv4l2h265enc", "h265");
    test_va_timeline("nvv4l2h264enc", 0, FALSE);
    test_va_timeline("nvv4l2h265enc", 0, FALSE);
    test_va_timeline("nvv4l2h264enc", 0, TRUE);
    test_va_timeline("nvv4l2h264enc", 2, FALSE);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2enc_va: all checks passed\n");
    return 0;
}
