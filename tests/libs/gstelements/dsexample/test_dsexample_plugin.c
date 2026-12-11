/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The installed gstdsexample plugin, loaded through the GStreamer registry as
 * deepstream-app and the sample apps do (gst_element_factory_make
 * "dsexample"). Contract: GST_PLUGIN_DEFINE name "dsexample" provides the
 * dsexample factory at PRIMARY rank. The same-frame evidence record names
 * the plugin file it ran from and that file's SHA-256, JSON-escaped.
 *
 * The plugin is copied into a directory whose name has a tab so the escape of control
 * characters in the "plugin" string is exercised.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <glib/gstdio.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#ifndef PLUGIN_FILE
#define PLUGIN_FILE ""
#endif
#ifndef SCRATCH_DIR
#define SCRATCH_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gchar *json_escaped(const char *s)
{
    GString *o = g_string_new(NULL);
    for (; *s; s++) {
        if (*s == '\t')
            g_string_append(o, "\\u0009");
        else if (*s == '"' || *s == '\\') {
            g_string_append_c(o, '\\');
            g_string_append_c(o, *s);
        }
        else
            g_string_append_c(o, *s);
    }
    return g_string_free(o, FALSE);
}

/* GST_PLUGIN_DEFINE also emits gst_plugin_<name>_register() for apps that
 * link the plugin and register it statically. */
static int run_static(void)
{
    void *dl = dlopen(PLUGIN_FILE, RTLD_NOW | RTLD_LOCAL);
    void (*reg)(void) = dl ? (void (*)(void))dlsym(dl, "gst_plugin_dsexample_register") : NULL;
    GstPlugin *plugin;
    GstElementFactory *f;

    CHECK(reg != NULL, "gst_plugin_dsexample_register exported");
    if (!reg)
        return 1;
    reg();
    plugin = gst_registry_find_plugin(gst_registry_get(), "dsexample");
    CHECK(plugin != NULL && gst_plugin_get_filename(plugin) == NULL,
          "static registration: plugin without a file");
    f = gst_element_factory_find("dsexample");
    CHECK(f != NULL, "static registration provides dsexample");
    if (f)
        gst_object_unref(f);
    if (plugin)
        gst_object_unref(plugin);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("dsexample_plugin static: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    gchar *dir = g_build_filename(SCRATCH_DIR, "dsexample\tplugin", NULL);
    gchar *copy = g_build_filename(dir, "gstdsexample.so", NULL);
    gchar *evidence = g_build_filename(SCRATCH_DIR, "dsx-ev-plugin.json", NULL);
    gchar *bytes = NULL, *json = NULL, *sha, *esc, *want;
    gsize n = 0;
    GError *err = NULL;
    GstPlugin *plugin;
    GstElement *pipe, *src;
    GstElementFactory *f;
    GstBus *bus;
    GstMessage *msg;

    gst_init(&argc, &argv);
    if (argc > 1 && strcmp(argv[1], "static") == 0)
        return run_static();
    g_mkdir_with_parents(dir, 0755);
    CHECK(g_file_get_contents(PLUGIN_FILE, &bytes, &n, &err), "read plugin file");
    CHECK(g_file_set_contents(copy, bytes, (gssize)n, &err), "copy plugin file");
    g_clear_error(&err);

    plugin = gst_plugin_load_file(copy, &err);
    CHECK(plugin != NULL, "registry loads gstdsexample");
    if (!plugin) {
        fprintf(stderr, "load: %s\n", err ? err->message : "?");
        return 1;
    }
    CHECK(strcmp(gst_plugin_get_name(plugin), "dsexample") == 0, "plugin name dsexample");
    f = gst_element_factory_find("dsexample");
    CHECK(f != NULL, "dsexample factory registered by the plugin");
    if (f) {
        GstPlugin *owner = gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(f));
        CHECK(owner == plugin, "factory belongs to the loaded plugin");
        CHECK(gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              "rank PRIMARY");
        if (owner)
            gst_object_unref(owner);
        gst_object_unref(f);
    }

    g_unlink(evidence);
    g_setenv("MAINSTREAM_644_EVIDENCE", evidence, TRUE);
    pipe = gst_parse_launch("appsrc name=s format=time "
                            "caps=video/x-raw,format=RGBA,width=4,height=2,framerate=30/1 ! "
                            "dsexample ! fakesink",
                            &err);
    CHECK(pipe != NULL, "pipeline with registry dsexample");
    if (!pipe)
        return 1;
    src = gst_bin_get_by_name(GST_BIN(pipe), "s");
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    {
        GstBuffer *b = gst_buffer_new_allocate(NULL, 4 * 2 * 4, NULL);
        gst_buffer_memset(b, 0, 0x11, 4 * 2 * 4);
        GST_BUFFER_PTS(b) = 0;
        gst_app_src_push_buffer(GST_APP_SRC(src), b);
    }
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "registry dsexample reaches EOS");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    g_unsetenv("MAINSTREAM_644_EVIDENCE");

    CHECK(g_file_get_contents(evidence, &json, NULL, NULL), "evidence written");
    sha = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)bytes, n);
    esc = json_escaped(copy);
    want = g_strdup_printf("\"plugin\":\"%s\",\"plugin_sha256\":\"%s\"", esc, sha);
    CHECK(json && strstr(json, want), "evidence names the plugin file and its SHA-256");
    if (json && !strstr(json, want))
        fprintf(stderr, "want %s\ngot %s\n", want, json);

    g_free(want);
    g_free(esc);
    g_free(sha);
    g_free(json);
    gst_object_unref(bus);
    gst_object_unref(src);
    gst_object_unref(pipe);
    gst_object_unref(plugin);
    g_unlink(copy);
    g_unlink(evidence);
    g_free(bytes);
    g_rmdir(dir);
    g_free(copy);
    g_free(dir);
    g_free(evidence);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("dsexample_plugin: all checks passed\n");
    return 0;
}
