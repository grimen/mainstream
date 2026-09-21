/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * VA live encode for nvv4l2h264enc (issue #157), written from the packet
 * contract BEFORE the VA-surface implementation:
 *
 *   SKIP without vah264enc/vah264lpenc or H.264 EncSlice on /dev/dri/renderD128.
 *   Else: NV12 → PLAYING → EOS, ≥1 coded H.264 buffer, inner factory vah264*
 *   (not x264-only, not dummy). Host videoconvert must not be the VA path.
 *
 * x264enc Profile=7 fallback stays in test_nvv4l2enc / nvinfer_e2e
 * (hw-encode=false). This binary must SKIP on CPU CI (CTest ^SKIP).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvv4l2enc.h"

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
    int ep;

    if (access("/dev/dri/renderD128", F_OK) != 0)
        return FALSE;
    if (!have_factory("vah264enc") && !have_factory("vah264lpenc"))
        return FALSE;
    ep = vainfo_h264_entrypoint("VAEntrypointEncSlice");
    if (ep == 0)
        return FALSE;
    return TRUE;
}

static void test_va_encode_coded(void)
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
                           "nvv4l2h264enc name=nvenc hw-encode=true iframeinterval=8 ! "
                           "fakesink name=sink sync=false",
                           NUM_BUFFERS, FRAME_W, FRAME_H);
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
    printf("nvv4l2h264enc inner factory: %s coded=%u\n", fname, ctx.coded);
    CHECK(g_str_has_prefix(fname, "vah264"), "inner factory vah264enc/lpenc (not x264/dummy)");
    CHECK(strcmp(fname, "x264enc") != 0, "not x264-only when VA encode exists");
    CHECK(nvenc && !bin_has_child(nvenc, "vc"), "no host videoconvert on VA encode path");
    CHECK(ctx.coded >= 1, "≥1 coded H.264 buffer");

    inner = nvenc ? gst_bin_get_by_name(GST_BIN(nvenc), "enc") : NULL;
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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!va_encode_available()) {
        printf("SKIP no VA encode (vah264enc / H.264 EncSlice on /dev/dri/renderD128)\n");
        return 0;
    }
    CHECK(gst_nv_v4l2_enc_register(NULL), "register nvv4l2h264enc");
    test_va_encode_coded();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2enc_va: all checks passed\n");
    return 0;
}
