/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * External observer of the unchanged IPC super-resolution sample. */
#include <dlfcn.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

static unsigned server_frame;
static unsigned client_frame;
static unsigned sr_frame;

typedef guint64 (*Counter)(void);

static long long counter(const char *symbol)
{
    const char *path = g_getenv("IPC_SUPER_RESOLUTION_UNIXFD_PLUGIN");
    void *module = path ? dlopen(path, RTLD_NOW | RTLD_NOLOAD) : NULL;
    Counter function = module ? (Counter)dlsym(module, symbol) : NULL;
    return function ? (long long)function() : -1;
}

static void dimensions(GstPad *pad, int *width, int *height)
{
    GstCaps *caps = gst_pad_get_current_caps(pad);
    const GstStructure *structure = caps ? gst_caps_get_structure(caps, 0) : NULL;
    *width = 0;
    *height = 0;
    if (structure) {
        gst_structure_get_int(structure, "width", width);
        gst_structure_get_int(structure, "height", height);
    }
    if (caps)
        gst_caps_unref(caps);
}

static GstPadProbeReturn observe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    const char *stage = (const char *)user_data;
    int width, height;
    if (!buffer)
        return GST_PAD_PROBE_OK;
    if (strcmp(stage, "server") == 0) {
        dimensions(pad, &width, &height);
        printf("IPC_SUPER_RESOLUTION_SERVER frame=%u width=%d height=%d\n", server_frame++, width, height);
    }
    else if (strcmp(stage, "client") == 0) {
        gboolean all_dmabuf = gst_buffer_n_memory(buffer) > 0;
        for (guint i = 0; i < gst_buffer_n_memory(buffer); ++i)
            all_dmabuf &= gst_is_dmabuf_memory(gst_buffer_peek_memory(buffer, i));
        printf("IPC_SUPER_RESOLUTION_CLIENT frame=%u dmabuf=%u import_hits=%lld copy_hits=%lld\n",
               client_frame++, all_dmabuf, counter("gst_nv_unixfd_import_hits"),
               counter("gst_nv_unixfd_host_copy_hits"));
    }
    else if (strcmp(stage, "sr") == 0) {
        dimensions(pad, &width, &height);
        printf("IPC_SUPER_RESOLUTION_SR frame=%u width=%d height=%d\n", sr_frame++, width, height);
    }
    fflush(stdout);
    return GST_PAD_PROBE_OK;
}

GstElement *gst_element_factory_make(const gchar *factory, const gchar *name)
{
    static GstElement *(*real_make)(const gchar *, const gchar *);
    GstElement *element;
    GstPad *pad;
    const char *stage = NULL;
    const char *pad_name = "src";
    if (!real_make)
        real_make = dlsym(RTLD_NEXT, "gst_element_factory_make");
    if (!real_make)
        return NULL;
    element = real_make(factory, name);
    if (!element || !factory)
        return element;
    if (strcmp(factory, "nvunixfdsink") == 0) {
        stage = "server";
        pad_name = "sink";
    }
    else if (strcmp(factory, "nvunixfdsrc") == 0) {
        stage = "client";
    }
    /* Observe the custom library's output before the tiler resizes it. */
    else if (strcmp(factory, "nvdsvideotemplate") == 0) {
        stage = "sr";
    }
    if (!stage)
        return element;
    pad = gst_element_get_static_pad(element, pad_name);
    if (!pad)
        return element;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe, (gpointer)stage, NULL);
    gst_object_unref(pad);
    return element;
}
