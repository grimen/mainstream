/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Loads the built gstnvv4l2enc plugin and checks the encoders on a host with no VA
 * encoder and no software H.264/H.265 encoder (x264enc/x265enc removed from the
 * registry): the element still reaches PLAYING, negotiates byte-stream coded caps
 * that carry the input size and rate, and emits one access unit per input frame
 * with the input timestamps (gstnvv4l2enc.c module contract: "dummy Annex-B
 * bytestream that still negotiates coded caps").
 */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/gst.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void remove_feature(const char *name)
{
    GstRegistry *reg = gst_registry_get();
    GstPluginFeature *f = gst_registry_lookup_feature(reg, name);
    if (!f)
        return;
    gst_registry_remove_feature(reg, f);
    gst_object_unref(f);
}

static void test_plugin_registers_three_encoders(const char *path)
{
    GError *err = NULL;
    GstPlugin *plugin = gst_plugin_load_file(path, &err);
    CHECK(plugin != NULL, "plugin loads");
    if (!plugin) {
        fprintf(stderr, "load %s: %s\n", path, err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    CHECK(g_strcmp0(gst_plugin_get_name(plugin), "nvv4l2enc") == 0, "plugin name");
    gst_object_unref(plugin);
    static const char *names[] = {"nvv4l2h264enc", "nvv4l2h265enc", "nvv4l2h26xenc"};
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        GstElementFactory *f = gst_element_factory_find(names[i]);
        CHECK(f != NULL, names[i]);
        if (!f)
            continue;
        const char *klass = gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_KLASS);
        CHECK(klass && strstr(klass, "Encoder") && strstr(klass, "Video"),
              "factory class is a video encoder");
        gst_object_unref(f);
    }
}

typedef struct {
    guint count;
    gboolean pts_ok;
    gboolean dur_ok;
    GstCaps *caps;
} Out;

static void run(const char *desc, const char *enc_name, gboolean change_props_in_ready, Out *o)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    memset(o, 0, sizeof(*o));
    o->pts_ok = o->dur_ok = TRUE;
    CHECK(pipe != NULL && err == NULL, desc);
    g_clear_error(&err);
    if (!pipe)
        return;
    if (change_props_in_ready) {
        CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
        GstElement *enc = gst_bin_get_by_name(GST_BIN(pipe), enc_name);
        g_object_set(enc, "bitrate", 1000000u, "Profile", 2, "iframeinterval", 10u, "force-idr",
                     TRUE, NULL);
        gst_object_unref(enc);
    }
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    for (;;) {
        GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 10 * GST_SECOND);
        if (!s)
            break;
        GstBuffer *b = gst_sample_get_buffer(s);
        GstClockTime want = gst_util_uint64_scale(o->count, GST_SECOND, 25);
        if (GST_BUFFER_PTS(b) != want)
            o->pts_ok = FALSE;
        if (GST_BUFFER_DURATION(b) != gst_util_uint64_scale(1, GST_SECOND, 25))
            o->dur_ok = FALSE;
        if (!o->caps)
            o->caps = gst_caps_copy(gst_sample_get_caps(s));
        o->count++;
        gst_sample_unref(s);
    }
    CHECK(gst_app_sink_is_eos(GST_APP_SINK(sink)), "EOS reaches the sink");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void check_out(Out *o, const char *mime, guint frames, const char *label)
{
    const GstStructure *st = o->caps ? gst_caps_get_structure(o->caps, 0) : NULL;
    gint w = 0, h = 0, fn = 0, fd = 0;
    if (st) {
        gst_structure_get_int(st, "width", &w);
        gst_structure_get_int(st, "height", &h);
        gst_structure_get_fraction(st, "framerate", &fn, &fd);
    }
    gboolean ok = st && gst_structure_has_name(st, mime) &&
                  g_strcmp0(gst_structure_get_string(st, "stream-format"), "byte-stream") == 0 &&
                  g_strcmp0(gst_structure_get_string(st, "alignment"), "au") == 0 && w == 176 &&
                  h == 144 && fn == 25 && fd == 1 && o->count == frames && o->pts_ok && o->dur_ok;
    if (!ok) {
        gchar *c = o->caps ? gst_caps_to_string(o->caps) : g_strdup("(none)");
        fprintf(stderr, "FAIL %s: %u buffers pts_ok=%d dur_ok=%d caps %s\n", label, o->count,
                o->pts_ok, o->dur_ok, c);
        g_free(c);
        g_fail++;
    }
    if (o->caps)
        gst_caps_unref(o->caps);
}

static void test_without_any_encoder_backend(void)
{
    static const struct {
        const char *enc;
        const char *filter;
        const char *mime;
        gboolean ready_change;
    } cases[] = {
        {"nvv4l2h264enc", "", "video/x-h264", FALSE},
        {"nvv4l2h265enc", "", "video/x-h265", FALSE},
        {"nvv4l2h26xenc", "! video/x-h265 ", "video/x-h265", FALSE},
        {"nvv4l2h264enc", "", "video/x-h264", TRUE},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        gchar *desc = g_strdup_printf(
            "videotestsrc num-buffers=6 ! video/x-raw,format=NV12,width=176,height=144,"
            "framerate=25/1 ! %s name=enc %s! appsink name=out sync=false",
            cases[i].enc, cases[i].filter);
        Out o;
        run(desc, "enc", cases[i].ready_change, &o);
        check_out(&o, cases[i].mime, 6, desc);
        g_free(desc);
    }
}

/* GST_PLUGIN_DEFINE also exports gst_plugin_nvv4l2enc_register() for applications
 * that link the plugin and register it statically. */
static void test_static_registration(const char *path)
{
    void *dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    void (*reg)(void) = dl ? (void (*)(void))dlsym(dl, "gst_plugin_nvv4l2enc_register") : NULL;
    CHECK(reg != NULL, "gst_plugin_nvv4l2enc_register exported");
    if (!reg)
        return;
    reg();
    GstPlugin *plugin = gst_registry_find_plugin(gst_registry_get(), "nvv4l2enc");
    CHECK(plugin != NULL && gst_plugin_get_filename(plugin) == NULL,
          "static registration: plugin without a file");
    if (plugin)
        gst_object_unref(plugin);
    static const char *names[] = {"nvv4l2h264enc", "nvv4l2h265enc", "nvv4l2h26xenc"};
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        GstElement *e = gst_element_factory_make(names[i], NULL);
        CHECK(e != NULL, names[i]);
        if (e)
            gst_object_unref(e);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc == 3 && strcmp(argv[1], "--static") == 0) {
        test_static_registration(argv[2]);
        if (g_fail) {
            fprintf(stderr, "%d checks failed\n", g_fail);
            return 1;
        }
        printf("nvv4l2enc_fallback --static: all checks passed\n");
        return 0;
    }
    if (argc < 2) {
        fprintf(stderr, "usage: %s [--static] <path to gstnvv4l2enc plugin>\n", argv[0]);
        return 2;
    }
    /* No VA encoders on the test host, and no software encoders either. The
     * VA encode path has its own test (nvv4l2enc_va). */
    GList *features = gst_registry_get_feature_list(gst_registry_get(), GST_TYPE_ELEMENT_FACTORY);
    for (GList *l = features; l; l = l->next) {
        const gchar *name = gst_plugin_feature_get_name(l->data);
        if (g_str_has_prefix(name, "va") && g_str_has_suffix(name, "enc"))
            gst_registry_remove_feature(gst_registry_get(), l->data);
    }
    gst_plugin_feature_list_free(features);
    remove_feature("x264enc");
    remove_feature("x265enc");
    CHECK(gst_element_factory_find("x264enc") == NULL, "x264enc hidden");
    test_plugin_registers_three_encoders(argv[1]);
    test_without_any_encoder_backend();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2enc_fallback: all checks passed\n");
    return 0;
}
