/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvvideotestsrc, written BEFORE
 * implementation from:
 *
 *   - factory nvvideotestsrc; NV12/RGBA; SMPTE / snow / black;
 *     videotestsrc-like host fallback; PLAYING ≥1 buffer.
 *   - public DS 9.1 plugin doc (DS_plugin_gst-nvvideotestsrc.html):
 *     GstPushSrc, rank PRIMARY, klass Source/Video, pad src ALWAYS,
 *     video/x-raw(memory:NVMM) NV12/RGBA, properties pattern /
 *     animation-mode / memtype / gpu-id / is-live / location / file-loop /
 *     max-jitter / fixed-jitter / horizontal-speed. Defaults: pattern=smpte
 *     (0), animation-mode=frames (0), memtype=device (2), gpu-id=0,
 *     is-live=false, file-loop=false, max-jitter=0, horizontal-speed=0.
 *     DS enum keeps 0=smpte, 1=mandelbrot, 2=gradient; packet snow/black
 *     are extra nicks (videotestsrc-like).
 *
 * Host path always runs (no HIP required). Dummy-device / CUDA_DEVICE
 * qdata belongs in the GPU extra (SKIP without HIP).
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvvideotestsrc.h"
#include "patterns.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_ds_props[] = {"pattern",      "animation-mode",  "memtype",   "gpu-id",
                                   "is-live",      "location",        "file-loop", "max-jitter",
                                   "fixed-jitter", "horizontal-speed"};

static GstElement *make_src(void)
{
    GstElement *e = gst_element_factory_make("nvvideotestsrc", NULL);
    CHECK(e != NULL, "nvvideotestsrc factory");
    return e;
}

static gboolean caps_has(const GstCaps *caps, const char *needle)
{
    gchar *s;
    gboolean ok;

    if (!caps)
        return FALSE;
    s = gst_caps_to_string(caps);
    ok = s && strstr(s, needle) != NULL;
    g_free(s);
    return ok;
}

static gboolean pattern_nick(GObjectClass *klass, const char *nick, gint expect)
{
    GParamSpec *ps = g_object_class_find_property(klass, "pattern");
    GEnumClass *ec;
    const GEnumValue *v;

    CHECK(ps != NULL, "pattern property");
    if (!ps)
        return FALSE;
    ec = G_ENUM_CLASS(g_type_class_ref(ps->value_type));
    v = g_enum_get_value_by_nick(ec, nick);
    CHECK(v != NULL, nick);
    if (v)
        CHECK(v->value == expect, nick);
    g_type_class_unref(ec);
    return v != NULL && v->value == expect;
}

static void test_factory_rank_klass(void)
{
    GstElement *e = make_src();
    GstElementFactory *f;
    GstElementClass *klass;
    const gchar *klass_str;
    guint rank;

    if (!e)
        return;
    CHECK(GST_IS_PUSH_SRC(e), "nvvideotestsrc is GstPushSrc");
    CHECK(GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SOURCE), "GST_ELEMENT_FLAG_SOURCE");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "nvvideotestsrc") == 0, "factory name nvvideotestsrc");
        rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
        CHECK(rank == GST_RANK_PRIMARY, "rank PRIMARY");
    }
    klass = GST_ELEMENT_GET_CLASS(e);
    klass_str = gst_element_class_get_metadata(klass, GST_ELEMENT_METADATA_KLASS);
    CHECK(klass_str && strstr(klass_str, "Source") != NULL, "klass Source");
    CHECK(klass_str && strstr(klass_str, "Video") != NULL, "klass Video");
    gst_object_unref(e);
}

static void test_ds_property_names(void)
{
    GstElement *e = make_src();
    GObjectClass *klass;
    size_t i;

    if (!e)
        return;
    klass = G_OBJECT_GET_CLASS(e);
    for (i = 0; i < G_N_ELEMENTS(k_ds_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_ds_props[i]);
        CHECK(ps != NULL, k_ds_props[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_src();
    gint pattern = -1, anim = -1, mem = -1, speed = 99;
    guint gpu = 99, jitter = 99;
    gboolean live = TRUE, loop = TRUE;
    gchar *location = (gchar *)0x1;
    gchar *fixed = (gchar *)0x1;

    if (!e)
        return;
    g_object_get(e, "pattern", &pattern, "animation-mode", &anim, "memtype", &mem, "gpu-id", &gpu,
                 "is-live", &live, "location", &location, "file-loop", &loop, "max-jitter", &jitter,
                 "fixed-jitter", &fixed, "horizontal-speed", &speed, NULL);
    CHECK(pattern == 0, "pattern default smpte (0)");
    CHECK(anim == 0, "animation-mode default frames (0)");
    CHECK(mem == 2, "memtype default CUDA_DEVICE (2)");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(live == FALSE, "is-live default false");
    CHECK(location == NULL, "location default NULL");
    CHECK(loop == FALSE, "file-loop default false");
    CHECK(jitter == 0, "max-jitter default 0");
    CHECK(speed == 0, "horizontal-speed default 0");
    g_free(location);
    g_free(fixed);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_src();
    gint pattern = 0, anim = 0, mem = 0, speed = 0;
    guint gpu = 0, jitter = 0;
    gboolean live = FALSE, loop = FALSE;
    gchar *location = NULL;
    gchar *fixed = NULL;

    if (!e)
        return;
    g_object_set(e, "pattern", 3, "animation-mode", 2, "memtype", 1, "gpu-id", 1u, "is-live", TRUE,
                 "location", "/tmp/raw.rgba", "file-loop", TRUE, "max-jitter", 40u, "fixed-jitter",
                 "30;40", "horizontal-speed", 2, NULL);
    g_object_get(e, "pattern", &pattern, "animation-mode", &anim, "memtype", &mem, "gpu-id", &gpu,
                 "is-live", &live, "location", &location, "file-loop", &loop, "max-jitter", &jitter,
                 "fixed-jitter", &fixed, "horizontal-speed", &speed, NULL);
    CHECK(pattern == 3, "pattern roundtrip snow");
    CHECK(anim == 2, "animation-mode roundtrip running-time");
    CHECK(mem == 1, "memtype roundtrip host");
    CHECK(gpu == 1, "gpu-id roundtrip");
    CHECK(live == TRUE, "is-live roundtrip");
    CHECK(location && strcmp(location, "/tmp/raw.rgba") == 0, "location roundtrip");
    CHECK(loop == TRUE, "file-loop roundtrip");
    CHECK(jitter == 40, "max-jitter roundtrip");
    CHECK(fixed && strstr(fixed, "30") != NULL, "fixed-jitter roundtrip");
    CHECK(speed == 2, "horizontal-speed roundtrip");
    g_free(location);
    g_free(fixed);
    gst_object_unref(e);
}

static void test_pattern_nicks(void)
{
    GstElement *e = make_src();
    GObjectClass *klass;

    if (!e)
        return;
    klass = G_OBJECT_GET_CLASS(e);
    CHECK(pattern_nick(klass, "smpte", 0), "nick smpte=0");
    CHECK(pattern_nick(klass, "mandelbrot", 1), "nick mandelbrot=1 (DS)");
    CHECK(pattern_nick(klass, "gradient", 2), "nick gradient=2 (DS)");
    CHECK(pattern_nick(klass, "snow", 3), "nick snow=3 (packet)");
    CHECK(pattern_nick(klass, "black", 4), "nick black=4 (packet)");
    gst_object_unref(e);
}

static void test_pad_templates(void)
{
    GstElement *e = make_src();
    GstElementClass *klass;
    GstPadTemplate *src;
    GstCaps *caps;
    GstPad *pad;

    if (!e)
        return;
    klass = GST_ELEMENT_GET_CLASS(e);
    src = gst_element_class_get_pad_template(klass, "src");
    CHECK(src != NULL, "pad template src");
    if (src) {
        CHECK(GST_PAD_TEMPLATE_DIRECTION(src) == GST_PAD_SRC, "src is SRC");
        CHECK(GST_PAD_TEMPLATE_PRESENCE(src) == GST_PAD_ALWAYS, "src ALWAYS");
        caps = gst_pad_template_get_caps(src);
        CHECK(caps_has(caps, "NV12"), "src caps NV12");
        CHECK(caps_has(caps, "RGBA"), "src caps RGBA");
        CHECK(caps_has(caps, "memory:NVMM"), "src caps memory:NVMM");
        CHECK(caps_has(caps, "video/x-raw"), "src caps video/x-raw");
        if (caps)
            gst_caps_unref(caps);
    }
    pad = gst_element_get_static_pad(e, "src");
    CHECK(pad != NULL, "static src pad");
    if (pad)
        gst_object_unref(pad);
    gst_object_unref(e);
}

static GstPadProbeReturn count_and_keep(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer **kept = user;

    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    if (*kept == NULL)
        *kept = gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info));
    return GST_PAD_PROBE_OK;
}

static GstBuffer *play_one(const char *pattern, const char *format, guint *nbuf)
{
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *sinkpad = NULL;
    GstBuffer *kept = NULL;
    GstBus *bus;
    GstMessage *msg;
    GstStateChangeReturn sr;

    *nbuf = 0;
    desc = g_strdup_printf("nvvideotestsrc name=src num-buffers=4 pattern=%s ! "
                           "video/x-raw,format=%s,width=70,height=40,framerate=30/1 ! "
                           "fakesink name=sink sync=false",
                           pattern, format);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse host pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return NULL;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_and_keep, &kept, NULL);

    bus = gst_element_get_bus(pipe);
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "EOS or error");
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "PLAYING error: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, "EOS");
        }
        else {
            CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
        }
        gst_message_unref(msg);
    }
    if (kept)
        *nbuf = 1;
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
    return kept;
}

static gboolean map_rgba(GstBuffer *buf, GstVideoFrame *f)
{
    GstVideoInfo info;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 70, 40);
    return gst_video_frame_map(f, &info, buf, GST_MAP_READ);
}

static guint8 px(const GstVideoFrame *f, gint x, gint y, gint c)
{
    guint8 *row =
        (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(f, 0) + y * GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    return row[x * 4 + c];
}

static void test_playing_smpte_rgba(void)
{
    guint n = 0;
    GstBuffer *buf = play_one("smpte", "RGBA", &n);
    GstVideoFrame f;

    CHECK(n >= 1, "PLAYING ≥1 buffer smpte RGBA");
    CHECK(buf != NULL, "kept smpte buffer");
    if (buf && map_rgba(buf, &f)) {
        /* 7 equal bars on width 70 → 10 px each; leftmost 75% white, rightmost blue. */
        CHECK(px(&f, 2, 8, 0) > 140 && px(&f, 2, 8, 1) > 140 && px(&f, 2, 8, 2) > 140,
              "smpte left bar white-ish");
        CHECK(px(&f, 65, 8, 2) > 140 && px(&f, 65, 8, 0) < 80, "smpte right bar blue-ish");
        gst_video_frame_unmap(&f);
    }
    else {
        CHECK(0, "map smpte RGBA");
    }
    if (buf)
        gst_buffer_unref(buf);
}

static void test_playing_snow_rgba(void)
{
    guint n = 0;
    GstBuffer *buf = play_one("snow", "RGBA", &n);
    GstVideoFrame f;

    CHECK(n >= 1, "PLAYING ≥1 buffer snow RGBA");
    CHECK(buf != NULL, "kept snow buffer");
    if (buf && map_rgba(buf, &f)) {
        gint x, y, minv = 255, maxv = 0;
        for (y = 0; y < 40; y++) {
            for (x = 0; x < 70; x++) {
                gint v = px(&f, x, y, 0);
                if (v < minv)
                    minv = v;
                if (v > maxv)
                    maxv = v;
            }
        }
        CHECK(maxv > minv + 8, "snow has variance (not flat)");
        gst_video_frame_unmap(&f);
    }
    else {
        CHECK(0, "map snow RGBA");
    }
    if (buf)
        gst_buffer_unref(buf);
}

static void test_playing_black_nv12(void)
{
    guint n = 0;
    GstBuffer *buf = play_one("black", "NV12", &n);
    GstVideoInfo info;
    GstVideoFrame f;

    CHECK(n >= 1, "PLAYING ≥1 buffer black NV12");
    CHECK(buf != NULL, "kept black buffer");
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 70, 40);
    if (buf && gst_video_frame_map(&f, &info, buf, GST_MAP_READ)) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        /* RGB 0,0,0 → BT.601 limited Y≈16. Allow 0 (full-range) or ~16. */
        CHECK(yp[0] <= 24, "black Y near 0/16");
        gst_video_frame_unmap(&f);
    }
    else {
        CHECK(0, "map black NV12");
    }
    if (buf)
        gst_buffer_unref(buf);
}

/* NVMM caps promise a surface payload. A missing VA/HIP allocation may stop
 * the stream, but must never turn into a successful bare host GstBuffer. */
typedef struct {
    guint buffers;
    guint bare_buffers;
} NvmmProbe;

static GstPadProbeReturn check_nvmm_payload(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    NvmmProbe *probe = user;
    GstBuffer *buf;
    NvBufSurface *surf;

    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                     g_quark_from_static_string("nvbufsurface"));
    probe->buffers++;
    if (!surf || !surf->surfaceList || surf->numFilled != 1 ||
        surf->surfaceList[0].colorFormat != NVBUF_COLOR_FORMAT_RGBA)
        probe->bare_buffers++;
    return GST_PAD_PROBE_OK;
}

static void test_nvmm_never_emits_bare_buffer(void)
{
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *pad;
    GstBus *bus;
    GstMessage *msg;
    NvmmProbe probe = {0};

    pipe = gst_parse_launch("nvvideotestsrc num-buffers=2 pattern=black ! "
                            "video/x-raw(memory:NVMM),format=RGBA,width=70,height=40,"
                            "framerate=30/1 ! fakesink name=sink sync=false",
                            &err);
    CHECK(pipe != NULL && err == NULL, "parse NVMM contract pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    CHECK(pad != NULL, "NVMM sink pad");
    if (pad)
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, check_nvmm_payload, &probe, NULL);
    bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    msg = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "NVMM pipeline terminates");
    CHECK(probe.bare_buffers == 0, "NVMM never emits buffer without NvBufSurface");
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
            CHECK(probe.buffers >= 1, "NVMM EOS follows at least one valid surface");
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (pad)
        gst_object_unref(pad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
    g_clear_error(&err);
}

static void test_remaining_host_patterns(void)
{
    guint n = 0;
    GstBuffer *buf = play_one("gradient", "RGBA", &n);
    GstVideoFrame f;

    CHECK(n >= 1 && buf != NULL, "gradient RGBA emits host buffer");
    if (buf && map_rgba(buf, &f)) {
        CHECK(px(&f, 2, 8, 0) < px(&f, 65, 8, 0), "gradient red channel rises left to right");
        gst_video_frame_unmap(&f);
    }
    else {
        CHECK(0, "map gradient RGBA");
    }
    if (buf)
        gst_buffer_unref(buf);

    buf = play_one("mandelbrot", "RGBA", &n);
    CHECK(n >= 1 && buf != NULL, "mandelbrot RGBA emits host buffer");
    if (buf && map_rgba(buf, &f)) {
        CHECK(px(&f, 2, 2, 0) != px(&f, 35, 20, 0) || px(&f, 2, 2, 1) != px(&f, 35, 20, 1),
              "mandelbrot image is not flat");
        gst_video_frame_unmap(&f);
    }
    else {
        CHECK(0, "map mandelbrot RGBA");
    }
    if (buf)
        gst_buffer_unref(buf);
}

static void test_smpte_speed_wrap(void)
{
    GstVideoInfo info;
    GstBuffer *buf;
    GstVideoFrame f;
    const guint frame = 2;
    const gint speed = G_MAXINT;
    const gint width = 70;
    const gint shifted = (gint)(((gint64)frame * speed) % width);
    const gint expected_bar = (2 + shifted) * 7 / width;
    static const guint8 bars[7][3] = {{192, 192, 192}, {192, 192, 0}, {0, 192, 192}, {0, 192, 0},
                                      {192, 0, 192},   {192, 0, 0},   {0, 0, 192}};

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 70, 40);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    CHECK(buf != NULL, "allocate speed-wrap frame");
    if (!buf)
        return;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        gst_nv_videotestsrc_host_fill(&f, GST_NV_VIDEO_TEST_SRC_SMPTE, frame, speed);
        CHECK(px(&f, 2, 8, 0) == bars[expected_bar][0] &&
                  px(&f, 2, 8, 1) == bars[expected_bar][1] &&
                  px(&f, 2, 8, 2) == bars[expected_bar][2],
              "SMPTE speed wraps using full frame count without integer overflow");
        gst_video_frame_unmap(&f);
    }
    else {
        CHECK(0, "map speed-wrap frame");
    }
    gst_buffer_unref(buf);
}

static void test_animation_modes_and_memtypes(void)
{
    static const char *cases[] = {
        "nvvideotestsrc num-buffers=2 pattern=smpte animation-mode=1 horizontal-speed=2 ! "
        "video/x-raw,format=RGBA,width=64,height=32,framerate=30/1 ! fakesink sync=false",
        "nvvideotestsrc num-buffers=2 pattern=smpte animation-mode=2 horizontal-speed=2 ! "
        "video/x-raw,format=NV12,width=64,height=32,framerate=30/1 ! fakesink sync=false",
        "nvvideotestsrc num-buffers=2 pattern=smpte memtype=1 ! "
        "video/x-raw(memory:NVMM),format=NV12,width=64,height=32,framerate=30/1 ! fakesink "
        "sync=false",
        "nvvideotestsrc num-buffers=2 pattern=gradient memtype=2 ! "
        "video/x-raw(memory:NVMM),format=RGBA,width=64,height=32,framerate=30/1 ! fakesink "
        "sync=false",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        GError *err = NULL;
        GstElement *pipe = gst_parse_launch(cases[i], &err);
        CHECK(pipe != NULL && err == NULL, "parse animation/memtype pipeline");
        if (pipe) {
            GstBus *bus = gst_element_get_bus(pipe);
            gst_element_set_state(pipe, GST_STATE_PLAYING);
            GstMessage *msg = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND,
                                                         GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
            CHECK(msg != NULL, "animation/memtype pipeline terminates");
            /* Host-memory pipelines (i < 2) must always reach EOS; NVMM pipelines reach EOS
             * when VA/HIP/pinned surfaces are available or fail cleanly otherwise. */
            if (i < 2)
                CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "animation mode EOS");
            if (msg)
                gst_message_unref(msg);
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(bus);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_video_test_src_register(NULL), "register nvvideotestsrc");
    test_factory_rank_klass();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_pattern_nicks();
    test_pad_templates();
    test_playing_smpte_rgba();
    test_playing_snow_rgba();
    test_playing_black_nv12();
    test_nvmm_never_emits_bare_buffer();
    test_remaining_host_patterns();
    test_smpte_speed_wrap();
    test_animation_modes_and_memtypes();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvvideotestsrc contract ok\n");
    return 0;
}
