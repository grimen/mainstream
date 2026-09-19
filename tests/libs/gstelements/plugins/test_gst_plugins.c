/* SPDX-License-Identifier: Apache-2.0 */
/* Load MODULE plugins from the build tree and factory-make DS element names. */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    try_load("gstnvvideoconvert");
    try_load("gstnvmultistream");
    try_load("gstnvdsosd");
    try_load("gstnvv4l2enc");
    static const char *names[] = {"nvvideoconvert", "nvstreammux",   "nvstreamdemux", "nvdsosd",
                                  "nvv4l2h264enc",  "nvv4l2h265enc", "nvv4l2h26xenc"};
    for (int i = 0; i < 7; i++) {
        GstElement *e = gst_element_factory_make(names[i], NULL);
        CHECK(e != NULL, names[i]);
        if (e)
            gst_object_unref(e);
    }
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("gst_plugins: all elements loadable\n");
    return 0;
}
