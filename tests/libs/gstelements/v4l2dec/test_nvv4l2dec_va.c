/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * VA live decode for nvv4l2decoder, written from the packet
 * contract BEFORE the VA-surface implementation:
 *
 *   SKIP without vah264dec or H.264 VLD on /dev/dri/renderD128.
 *   Else: dummy annex-B clip → PLAYING → EOS, ≥1 raw buffer, inner factory
 *   vah264dec (not dummy / not host-only), src is VAMemory or DMABuf.
 *   Adds RTSP-style H.264 caps with codec data but no dimensions.
 *
 * CPU CI has no VA — this binary must SKIP (CTest ^SKIP), not FAIL.
 * Property/caps tests stay in test_nvv4l2dec.c and must not require VA.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvv4l2dec.h"

#define FRAME_W 256
#define FRAME_H 256
#define NUM_BUFFERS 12

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    guint buffers;
    gboolean va_or_dmabuf;
    gboolean p010;
} ProbeCtx;

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean have_factory_ranked(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    guint rank;
    if (!f)
        return FALSE;
    rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
    gst_object_unref(f);
    return rank > GST_RANK_NONE;
}

static gboolean factory_pad_accepts_caps(const char *factory, const char *pad_name,
                                         const char *caps_string)
{
    GstElement *element = gst_element_factory_make(factory, NULL);
    GstPad *pad = element ? gst_element_get_static_pad(element, pad_name) : NULL;
    GstCaps *template = pad ? gst_pad_get_pad_template_caps(pad) : NULL;
    GstCaps *wanted = gst_caps_from_string(caps_string);
    gboolean accepts = template && wanted && gst_caps_can_intersect(template, wanted);
    if (template)
        gst_caps_unref(template);
    if (wanted)
        gst_caps_unref(wanted);
    if (pad)
        gst_object_unref(pad);
    if (element)
        gst_object_unref(element);
    return accepts;
}

/* 1 = H.264 + entrypoint on renderD128, 0 = missing, -1 = vainfo unavailable. */
static int vainfo_h264_entrypoint(const char *entrypoint)
{
    FILE *f;
    char line[512];
    int found = 0;
    int any = 0;

    f = popen("vainfo --display drm --device /dev/dri/renderD128 2>/dev/null", "r");
    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        any = 1;
        if (strstr(line, "VAProfileH264") && strstr(line, entrypoint))
            found = 1;
    }
    pclose(f);
    if (!any)
        return -1;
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

static gboolean caps_is_nvmm(const GstCaps *caps)
{
    GstCapsFeatures *feat;

    if (!caps || gst_caps_is_empty(caps) || gst_caps_get_size(caps) == 0)
        return FALSE;
    feat = gst_caps_get_features(caps, 0);
    return feat && gst_caps_features_contains(feat, "memory:NVMM");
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

static GstPadProbeReturn src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ProbeCtx *ctx = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (ev && GST_EVENT_TYPE(ev) == GST_EVENT_CAPS) {
            GstCaps *c = NULL;
            gst_event_parse_caps(ev, &c);
            if (caps_is_va_or_dmabuf(c))
                ctx->va_or_dmabuf = TRUE;
            if (c && gst_caps_get_size(c) > 0 &&
                g_strcmp0(gst_structure_get_string(gst_caps_get_structure(c, 0), "format"),
                          "P010_10LE") == 0)
                ctx->p010 = TRUE;
        }
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        ctx->buffers++;
    return GST_PAD_PROBE_OK;
}

/* RTSP depayloaders can send AVC codec_data before they know frame dimensions. */
static GstPadProbeReturn strip_dimensions(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    GstCaps *caps = NULL;
    (void)pad;
    (void)user;
    if (!event || GST_EVENT_TYPE(event) != GST_EVENT_CAPS)
        return GST_PAD_PROBE_OK;
    gst_event_parse_caps(event, &caps);
    if (!caps)
        return GST_PAD_PROBE_OK;
    GstCaps *stripped = gst_caps_copy(caps);
    for (guint i = 0; i < gst_caps_get_size(stripped); i++) {
        GstStructure *s = gst_caps_get_structure(stripped, i);
        gst_structure_remove_field(s, "width");
        gst_structure_remove_field(s, "height");
    }
    GST_PAD_PROBE_INFO_DATA(info) = gst_event_new_caps(stripped);
    gst_event_unref(event);
    gst_caps_unref(stripped);
    return GST_PAD_PROBE_OK;
}

static gboolean va_decode_available(void)
{
    int ep;

    if (access("/dev/dri/renderD128", F_OK) != 0)
        return FALSE;
    if (!have_factory_ranked("vah264dec"))
        return FALSE;
    ep = vainfo_h264_entrypoint("VAEntrypointVLD");
    if (ep == 0)
        return FALSE;
    return TRUE;
}

static void test_va_decode_eos(gboolean rtsp_caps_without_dimensions)
{
    GError *err = NULL;
    GstElement *pipe, *nvdec, *srcpad_owner;
    GstPad *src;
    GstBus *bus;
    GstMessage *msg;
    ProbeCtx ctx = {0};
    const char *parse = have_factory("h264parse") ? "h264parse name=parser ! " : "";
    const char *gen = have_factory("vah264enc") ? "vah264enc"
                                                : "x264enc tune=zerolatency "
                                                  "speed-preset=ultrafast "
                                                  "byte-stream=true bframes=0";
    gchar *desc;
    const char *inner;

    if (!have_factory("vah264enc") && !have_factory("x264enc")) {
        printf("SKIP no vah264enc/x264enc to generate an annex-B clip\n");
        return;
    }
    if (rtsp_caps_without_dimensions && !have_factory("h264parse")) {
        printf("SKIP RTSP-style caps need h264parse\n");
        return;
    }

    /* Peer must ask for VAMemory/DMABuf; fakesink ANY lets vah264dec download. */
    desc =
        g_strdup_printf("videotestsrc num-buffers=%d ! "
                        "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! "
                        "%s ! video/x-h264,stream-format=byte-stream,alignment=au ! %s"
                        "nvv4l2decoder name=nvdec ! "
                        "video/x-raw(memory:VAMemory),format=NV12 ! fakesink name=sink sync=false",
                        NUM_BUFFERS, FRAME_W, FRAME_H, gen, parse);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse VA decode pipeline");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse: %s\n", err->message);
            g_error_free(err);
        }
        return;
    }

    nvdec = gst_bin_get_by_name(GST_BIN(pipe), "nvdec");
    if (rtsp_caps_without_dimensions) {
        GstElement *parser = gst_bin_get_by_name(GST_BIN(pipe), "parser");
        GstPad *parser_src = parser ? gst_element_get_static_pad(parser, "src") : NULL;
        CHECK(parser_src != NULL, "H.264 parser source pad for RTSP-style caps");
        if (parser_src) {
            gst_pad_add_probe(parser_src, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, strip_dimensions,
                              NULL, NULL);
            gst_object_unref(parser_src);
        }
        if (parser)
            gst_object_unref(parser);
    }
    CHECK(nvdec != NULL, "nvv4l2decoder in bin");
    srcpad_owner = nvdec;
    src = srcpad_owner ? gst_element_get_static_pad(srcpad_owner, "src") : NULL;
    CHECK(src != NULL, "nvdec src pad");
    if (src)
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                          src_probe, &ctx, NULL);

    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "VA decode PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "VA decode bus message");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL VA decode: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "VA decode EOS");
    }
    if (msg)
        gst_message_unref(msg);

    if (src) {
        GstCaps *cur = gst_pad_get_current_caps(src);
        if (caps_is_va_or_dmabuf(cur))
            ctx.va_or_dmabuf = TRUE;
        if (cur) {
            gchar *s = gst_caps_to_string(cur);
            printf("nvv4l2decoder src caps: %s\n", s ? s : "?");
            g_free(s);
            gst_caps_unref(cur);
        }
        gst_object_unref(src);
    }

    inner = nvdec ? inner_factory_name(nvdec, "dec") : "";
    printf("nvv4l2decoder inner factory: %s buffers=%u va_or_dmabuf=%d\n", inner, ctx.buffers,
           ctx.va_or_dmabuf);
    CHECK(g_str_has_prefix(inner, "vah264dec"), "inner factory vah264dec (not dummy/avdec)");
    CHECK(!g_str_has_prefix(inner, "avdec"), "not host libav when VA exists");
    CHECK(ctx.buffers >= 1, "≥1 decoded buffer");
    CHECK(ctx.va_or_dmabuf, "src is memory:VAMemory or memory:DMABuf (not host-only x-raw)");

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (nvdec)
        gst_object_unref(nvdec);
    gst_object_unref(pipe);
}

/* Public DS decoder contract includes H.265, AV1 and JPEG. A parser can recover
 * dimensions from the bitstream after a source advertises only media caps. */
static void test_va_codec_without_input_dimensions(const char *encoder, const char *parser,
                                                   const char *decoder, const char *format,
                                                   const char *coded_caps)
{
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe, *wrapper, *upstream;
    GstPad *upstream_src, *src;
    GstBus *bus;
    GstMessage *msg;
    ProbeCtx ctx = {0};

    if (!have_factory(decoder) || !have_factory(encoder) || !have_factory(parser)) {
        printf("SKIP %s needs %s and %s\n", decoder, encoder, parser);
        return;
    }
    if (g_strcmp0(format, "P010_10LE") == 0 &&
        (!factory_pad_accepts_caps(encoder, "sink", "video/x-raw,format=P010_10LE") ||
         !factory_pad_accepts_caps(decoder, "src",
                                   "video/x-raw(memory:VAMemory),format=P010_10LE"))) {
        printf("SKIP %s P010_10LE not supported by encoder and decoder\n", decoder);
        return;
    }
    desc = g_strdup_printf("videotestsrc num-buffers=4 ! "
                           "video/x-raw,format=%s,width=256,height=256,framerate=30/1 ! "
                           "%s ! %s name=parser ! %snvv4l2decoder name=nvdec ! "
                           "video/x-raw(memory:VAMemory),format=%s ! fakesink sync=false",
                           format, encoder, parser, coded_caps ? coded_caps : "", format);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "parse VA codec pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    wrapper = gst_bin_get_by_name(GST_BIN(pipe), "nvdec");
    upstream = gst_bin_get_by_name(GST_BIN(pipe), "parser");
    upstream_src = upstream ? gst_element_get_static_pad(upstream, "src") : NULL;
    src = wrapper ? gst_element_get_static_pad(wrapper, "src") : NULL;
    CHECK(upstream_src != NULL && src != NULL, "codec probe pads");
    if (upstream_src)
        gst_pad_add_probe(upstream_src, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, strip_dimensions, NULL,
                          NULL);
    if (src)
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                          src_probe, &ctx, NULL);
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "VA codec PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL %s: %s (%s)\n", decoder, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
    }
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "VA codec EOS");
    CHECK(ctx.buffers >= 1, "VA codec produced frames");
    CHECK(ctx.va_or_dmabuf, "VA codec kept hardware memory");
    if (g_strcmp0(format, "P010_10LE") == 0)
        CHECK(ctx.p010, "H.265 10-bit output remains P010");
    CHECK(wrapper && g_strcmp0(inner_factory_name(wrapper, "dec"), decoder) == 0,
          "selected codec-specific VA factory");
    printf("%s %s inner=%s buffers=%u hardware-memory=%d\n", decoder, format,
           wrapper ? inner_factory_name(wrapper, "dec") : "", ctx.buffers, ctx.va_or_dmabuf);
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (src)
        gst_object_unref(src);
    if (upstream_src)
        gst_object_unref(upstream_src);
    if (upstream)
        gst_object_unref(upstream);
    if (wrapper)
        gst_object_unref(wrapper);
    gst_object_unref(pipe);
    g_clear_error(&err);
}

/* The explicit CPU alias promises NVMM caps even on a VA-capable machine. */
static void test_cpu_nvmm_alias(void)
{
    GError *err = NULL;
    GstElement *pipe, *nvdec;
    GstPad *src;
    GstCaps *caps;
    GstBus *bus;
    GstMessage *msg;
    const char *inner;

    if (!have_factory("avdec_h264") || !have_factory("x264enc") ||
        !have_factory("nvvideoconvert")) {
        printf("SKIP CPU NVMM alias needs avdec_h264, x264enc, nvvideoconvert\n");
        return;
    }
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    pipe = gst_parse_launch("videotestsrc num-buffers=4 ! "
                            "video/x-raw,format=I420,width=256,height=256,framerate=30/1 ! "
                            "x264enc tune=zerolatency ! h264parse ! "
                            "nvv4l2decoder name=aliasdec ! fakesink sync=false",
                            &err);
    CHECK(pipe != NULL, "parse CPU NVMM alias pipeline");
    if (!pipe) {
        if (err)
            g_error_free(err);
        g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
        return;
    }
    nvdec = gst_bin_get_by_name(GST_BIN(pipe), "aliasdec");
    src = nvdec ? gst_element_get_static_pad(nvdec, "src") : NULL;
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "CPU NVMM alias PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "CPU NVMM alias EOS");
    if (msg)
        gst_message_unref(msg);
    caps = src ? gst_pad_get_current_caps(src) : NULL;
    CHECK(caps_is_nvmm(caps), "CPU alias advertises memory:NVMM after decode");
    if (caps)
        gst_caps_unref(caps);
    inner = nvdec ? inner_factory_name(nvdec, "dec") : "";
    CHECK(g_str_has_prefix(inner, "avdec") || g_str_has_prefix(inner, "openh264dec"),
          "CPU alias selects software decoder");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (src)
        gst_object_unref(src);
    if (nvdec)
        gst_object_unref(nvdec);
    gst_object_unref(pipe);
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
}

static GstPadProbeReturn advert_videometa_alloc(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    (void)user;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM) {
        GstQuery *q = GST_PAD_PROBE_INFO_QUERY(info);
        if (q && GST_QUERY_TYPE(q) == GST_QUERY_ALLOCATION) {
            gst_query_add_allocation_meta(q, GST_VIDEO_META_API_TYPE, NULL);
            return GST_PAD_PROBE_HANDLED;
        }
    }
    return GST_PAD_PROBE_OK;
}

/* Requesting DMABuf memory attaches NvBufSurface qdata when the decoder exports
 * DMABuf memory, and va-memory=true forces VAMemory output directly. */
static void test_va_dmabuf_and_va_memory_prop(void)
{
    GError *err = NULL;
    const char *gen = have_factory("vah264enc") ? "vah264enc"
                                                : "x264enc tune=zerolatency "
                                                  "speed-preset=ultrafast "
                                                  "byte-stream=true bframes=0";
    if (!have_factory("vah264enc") && !have_factory("x264enc"))
        return;

    /* 1. va-memory=true with MAINSTREAM_VA_RENDER_DEVICE=128 */
    g_setenv("MAINSTREAM_VA_RENDER_DEVICE", "128", TRUE);
    {
        gchar *desc =
            g_strdup_printf("videotestsrc num-buffers=4 ! "
                            "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! "
                            "%s ! video/x-h264,stream-format=byte-stream,alignment=au ! "
                            "nvv4l2decoder name=nvdec va-memory=true ! fakesink sync=false",
                            FRAME_W, FRAME_H, gen);
        GstElement *pipe = gst_parse_launch(desc, &err);
        g_free(desc);
        CHECK(pipe != NULL && err == NULL, "va-memory=true pipeline parse");
        if (pipe) {
            GstElement *nvdec = gst_bin_get_by_name(GST_BIN(pipe), "nvdec");
            GstBus *bus = gst_element_get_bus(pipe);
            CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                  "va-memory=true PLAYING");
            GstMessage *msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND,
                                                         GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "va-memory=true EOS");
            if (msg)
                gst_message_unref(msg);
            if (nvdec) {
                GstPad *src = gst_element_get_static_pad(nvdec, "src");
                GstCaps *cur = src ? gst_pad_get_current_caps(src) : NULL;
                CHECK(caps_is_va_or_dmabuf(cur), "va-memory=true negotiates VAMemory");
                if (cur)
                    gst_caps_unref(cur);
                if (src)
                    gst_object_unref(src);
                gst_object_unref(nvdec);
            }
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(bus);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");

    /* 2. memory:DMABuf peer caps trigger attach_nvbuf_from_dmabuf on decoded frames. */
    {
        ProbeCtx ctx = {0};
        gchar *desc = g_strdup_printf("videotestsrc num-buffers=4 ! "
                                      "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! "
                                      "%s ! video/x-h264,stream-format=byte-stream,alignment=au ! "
                                      "nvv4l2decoder name=nvdec ! video/x-raw(memory:DMABuf) ! "
                                      "fakesink name=dmabuf_sink sync=false",
                                      FRAME_W, FRAME_H, gen);
        GstElement *pipe = gst_parse_launch(desc, &err);
        g_free(desc);
        CHECK(pipe != NULL && err == NULL, "VA DMABuf pipeline parse");
        if (pipe) {
            GstElement *nvdec = gst_bin_get_by_name(GST_BIN(pipe), "nvdec");
            GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "dmabuf_sink");
            GstPad *sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
            GstPad *src = nvdec ? gst_element_get_static_pad(nvdec, "src") : NULL;
            if (sinkpad)
                gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM,
                                  advert_videometa_alloc, NULL, NULL);
            if (src)
                gst_pad_add_probe(src,
                                  GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                                  src_probe, &ctx, NULL);
            GstBus *bus = gst_element_get_bus(pipe);
            CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                  "VA DMABuf PLAYING");
            GstMessage *msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND,
                                                         GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "VA DMABuf EOS");
            CHECK(ctx.buffers >= 1 && ctx.va_or_dmabuf, "VA DMABuf produced DMABuf frames");
            if (msg)
                gst_message_unref(msg);
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(bus);
            if (sinkpad)
                gst_object_unref(sinkpad);
            if (sink)
                gst_object_unref(sink);
            if (src)
                gst_object_unref(src);
            if (nvdec)
                gst_object_unref(nvdec);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!va_decode_available()) {
        printf("SKIP no VA decode (vah264dec / H.264 VLD on /dev/dri/renderD128)\n");
        return 0;
    }
    CHECK(gst_nv_v4l2_dec_register(NULL), "register nvv4l2decoder");
    test_va_decode_eos(FALSE);
    test_va_decode_eos(TRUE);
    test_va_codec_without_input_dimensions("vah265enc", "h265parse", "vah265dec", "NV12", NULL);
    test_va_codec_without_input_dimensions("vah265enc", "h265parse", "vah265dec", "P010_10LE",
                                           NULL);
    test_va_codec_without_input_dimensions("vaav1enc", "av1parse", "vaav1dec", "NV12", NULL);
    test_va_codec_without_input_dimensions("vaav1enc", "av1parse", "vaav1dec", "NV12",
                                           "video/x-av1,stream-format=annexb,alignment=tu ! ");
    test_va_codec_without_input_dimensions("jpegenc", "jpegparse", "vajpegdec", "NV12", NULL);
    test_cpu_nvmm_alias();
    test_va_dmabuf_and_va_memory_prop();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2dec_va: all checks passed\n");
    return 0;
}
