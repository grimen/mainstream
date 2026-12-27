/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for msappsink plugin registration and EOS new-sample delivery.
 */
#include <dlfcn.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#ifdef MSAPPSINK_FAULT_TEST
static int g_fail_appsrc_reg;
gboolean __real_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type);
gboolean __wrap_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type);
gboolean __wrap_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type)
{
    if (g_fail_appsrc_reg && name && strcmp(name, "appsrc") == 0)
        return FALSE;
    return __real_gst_element_register(plugin, name, rank, type);
}

extern void gst_plugin_msappsink_register(void);

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_fail_appsrc_reg = 1;
    gst_plugin_msappsink_register();
    g_fail_appsrc_reg = 0;
    /* When appsrc registration fails, plugin_init returns FALSE so msappsink does not register. */
    GstPlugin *pl = gst_registry_find_plugin(gst_registry_get(), "msappsink");
    CHECK(pl == NULL, "msappsink plugin does not register when appsrc registration fails");
    if (pl)
        gst_object_unref(pl);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("msappsink fault: ok\n");
    return 0;
}
#else
static GstFlowReturn on_new_sample(GstElement *sink, gpointer user_data)
{
    int *eos_seen = (int *)user_data;
    if (gst_app_sink_is_eos(GST_APP_SINK(sink)))
        (*eos_seen)++;
    else {
        GstSample *s = gst_app_sink_pull_sample(GST_APP_SINK(sink));
        if (s)
            gst_sample_unref(s);
    }
    return GST_FLOW_OK;
}

static void check_eos_callback(void)
{
    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=2 ! appsink name=sink sync=false", &err);
    CHECK(pipe != NULL && err == NULL, "parse msappsink pipeline");
    g_clear_error(&err);
    if (!pipe)
        return;
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    int eos_seen = 0;
    CHECK(sink != NULL, "sink element");
    if (sink) {
        g_object_set(sink, "emit-signals", TRUE, NULL);
        g_signal_connect(sink, "new-sample", G_CALLBACK(on_new_sample), &eos_seen);
        gst_object_unref(sink);
    }
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "pipeline EOS");
    if (msg)
        gst_message_unref(msg);
    /* The EOS message is posted before the sink emits new-sample. Going to NULL
     * waits for the streaming thread, so the count is final after it. */
    gst_element_set_state(pipe, GST_STATE_NULL);
    CHECK(eos_seen == 1, "new-sample emitted once on EOS");
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    const char *reg_path = getenv("GST_REGISTRY");
    if (reg_path && reg_path[0])
        unlink(reg_path);
    gst_init(&argc, &argv);
    if (argc > 1 && strcmp(argv[1], "static") == 0) {
        void *dl = dlopen(MSAPPSINK_PLUGIN, RTLD_NOW | RTLD_LOCAL);
        CHECK(dl != NULL, "dlopen gstmsappsink");
        if (dl) {
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_msappsink_register");
            CHECK(reg != NULL, "gst_plugin_msappsink_register symbol");
            if (reg)
                reg();
        }
        GstPlugin *pl = gst_registry_find_plugin(gst_registry_get(), "msappsink");
        CHECK(pl != NULL, "static msappsink plugin registered");
        if (pl)
            gst_object_unref(pl);
        check_eos_callback();
    }
    else {
        GstPlugin *pl = gst_plugin_load_by_name("msappsink");
        CHECK(pl != NULL, "load gstmsappsink plugin from GST_PLUGIN_PATH");
        if (pl)
            gst_object_unref(pl);
        /* Loading libgstapp and coreelements after msappsink exercises
         * steal_app_feature for appsink, appsrc, reentrancy, and unrelated features. */
        GstPlugin *app_pl = gst_plugin_load_by_name("app");
        if (app_pl)
            gst_object_unref(app_pl);
        GstPlugin *core_pl = gst_plugin_load_by_name("coreelements");
        if (core_pl)
            gst_object_unref(core_pl);
        check_eos_callback();
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("msappsink plugin: ok\n");
    return 0;
}
#endif
