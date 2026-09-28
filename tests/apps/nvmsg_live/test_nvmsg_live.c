/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live nvmsgconv → nvmsgbroker (DeepStream app shape).
 *
 * Contract (GREEN elements, not a mirror of this file):
 *   videotestsrc → nvmsgconv dummy-payload=true → nvmsgbroker dummy=true
 *     conn-str=file:<dir> topic=live
 *   PLAYING → EOS; file adapter appends the dummy broker payload to <dir>/live.
 *
 * SKIP when gstnvmsgconv.so or gstnvmsgbroker.so is missing.
 */
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int try_load(const char *dir, const char *so)
{
    char path[768];
    snprintf(path, sizeof path, "%s/%s", dir, so);
    GError *err = NULL;
    GstPlugin *pl = gst_plugin_load_file(path, &err);
    if (!pl) {
        if (err)
            g_error_free(err);
        return 0;
    }
    gst_object_unref(pl);
    return 1;
}

static int load_plugin(const char *so)
{
    if (try_load(GST_PLUGIN_DIR, so))
        return 1;
    const char *env = getenv("GST_PLUGIN_PATH");
    if (!env || !env[0])
        return 0;
    gchar **dirs = g_strsplit(env, ":", -1);
    for (gchar **p = dirs; p && *p; p++) {
        if (try_load(*p, so)) {
            g_strfreev(dirs);
            return 1;
        }
    }
    g_strfreev(dirs);
    return 0;
}

static int file_has_dummy(const char *dir)
{
    char path[768];
    snprintf(path, sizeof path, "%s/live", dir);
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    char buf[256];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "dummy") != NULL;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!load_plugin("gstnvmsgconv.so") || !load_plugin("gstnvmsgbroker.so")) {
        printf("SKIP missing gstnvmsgconv/gstnvmsgbroker\n");
        return 0;
    }
    GstElement *conv = gst_element_factory_make("nvmsgconv", NULL);
    GstElement *broker = gst_element_factory_make("nvmsgbroker", NULL);
    CHECK(conv != NULL, "nvmsgconv factory");
    CHECK(broker != NULL, "nvmsgbroker factory");
    if (conv)
        gst_object_unref(conv);
    if (broker)
        gst_object_unref(broker);

    char tmpl[] = "/tmp/nvmsg-live-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir)
        return 1;

    char *desc = g_strdup_printf("videotestsrc num-buffers=4 pattern=ball ! "
                                 "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
                                 "nvmsgconv dummy-payload=true ! "
                                 "nvmsgbroker dummy=true conn-str=file:%s topic=live",
                                 dir);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse conv→broker");
    if (!pipe) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);

    CHECK(file_has_dummy(dir), "file adapter wrote dummy payload");

    char live_path[768];
    snprintf(live_path, sizeof live_path, "%s/live", dir);
    (void)unlink(live_path);
    (void)rmdir(dir);

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsg live conv→broker: ok\n");
    return 0;
}
