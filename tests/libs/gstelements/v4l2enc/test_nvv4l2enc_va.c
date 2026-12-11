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
    test_va_encode_coded("nvv4l2h264enc", "", "h264");
    test_va_encode_coded("nvv4l2h265enc", "", "h265");
    test_va_encode_coded("nvv4l2h26xenc", "video/x-h265 !", "h265");
    test_va_encode_nvmm_input(argc > 1 ? argv[1] : NULL, "nvv4l2h264enc", "h264");
    test_va_encode_nvmm_input(argc > 1 ? argv[1] : NULL, "nvv4l2h265enc", "h265");
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2enc_va: all checks passed\n");
    return 0;
}
