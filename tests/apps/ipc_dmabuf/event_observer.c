/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#include "nvbufsurface.h"
#include <stdio.h>
#include <string.h>

GstElement *__real_gst_element_factory_make(const gchar *, const gchar *);

static GstPadProbeReturn observe_client(GstPad *pad, GstPadProbeInfo *info, gpointer unused);

static int device_pointer(void *ptr)
{
    hipPointerAttribute_t attr;
    if (!ptr || hipPointerGetAttributes(&attr, ptr) != hipSuccess)
        return 0;
    return attr.type == hipMemoryTypeDevice;
}

static int memory_is_dmabuf(GstBuffer *buffer)
{
    GstMemory *memory;
    if (!buffer || gst_buffer_n_memory(buffer) != 1)
        return 0;
    memory = gst_buffer_peek_memory(buffer, 0);
    return memory && gst_is_dmabuf_memory(memory);
}

static void on_child_added(GstBin *bin, GstElement *child, gpointer tag)
{
    GstElementFactory *factory;
    const char *name;
    (void)bin;
    factory = gst_element_get_factory(child);
    name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
    fprintf(stderr, "IPC_DMABUF_%s_INNER %s\n", (const char *)tag, name);
    if (strcmp(name, "unixfdsink") != 0 && strcmp(name, "unixfdsrc") != 0)
        fprintf(stderr, "IPC_DMABUF_FAIL host-copy inner %s\n", name);
}

static int uri_is_ipc(GstElement *element)
{
    gchar *uri = NULL;
    int ipc;
    g_object_get(element, "uri", &uri, NULL);
    ipc = uri && g_str_has_prefix(uri, "ipc:");
    g_free(uri);
    return ipc;
}

/* nvunixfdsrc is created inside nvurisrcbin, so the app's --wrap of
 * gst_element_factory_make does not see it. Watch the IPC bin instead. */
static void on_ipc_deep_added(GstBin *bin, GstBin *sub, GstElement *child, gpointer unused)
{
    GstElementFactory *factory;
    const char *name;
    (void)sub;
    (void)unused;
    if (!uri_is_ipc(GST_ELEMENT(bin)))
        return;
    factory = gst_element_get_factory(child);
    name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
    if (strcmp(name, "unixfdsrc") != 0 && strcmp(name, "shmsrc") != 0)
        return;
    fprintf(stderr, "IPC_DMABUF_SRC_INNER %s\n", name);
    if (strcmp(name, "unixfdsrc") != 0)
        fprintf(stderr, "IPC_DMABUF_FAIL host-copy inner %s\n", name);
}

static void on_ipc_pad_added(GstElement *element, GstPad *pad, gpointer unused)
{
    (void)unused;
    if (!uri_is_ipc(element))
        return;
    if (g_object_get_data(G_OBJECT(pad), "ipc_dmabuf-client-probe"))
        return;
    g_object_set_data(G_OBJECT(pad), "ipc_dmabuf-client-probe", GINT_TO_POINTER(1));
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe_client, NULL, NULL);
}

static GstPadProbeReturn observe_server(GstPad *pad, GstPadProbeInfo *info, gpointer unused)
{
    GstBuffer *buffer;
    int dmabuf;
    (void)pad;
    (void)unused;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    dmabuf = memory_is_dmabuf(buffer);
    fprintf(stderr, "IPC_DMABUF_SERVER dmabuf=%d\n", dmabuf);
    if (!dmabuf)
        fprintf(stderr, "IPC_DMABUF_FAIL server frame is not a DMA-BUF\n");
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn observe_client(GstPad *pad, GstPadProbeInfo *info, gpointer unused)
{
    GstBuffer *buffer;
    NvBufSurface *surface;
    int dmabuf;
    int device = 0;
    int imported = 0;
    int mem = -1;
    (void)pad;
    (void)unused;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    dmabuf = memory_is_dmabuf(buffer);
    surface = buffer ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buffer),
                                                 g_quark_from_static_string("nvbufsurface"))
                     : NULL;
    if (surface && surface->surfaceList && surface->numFilled > 0) {
        mem = (int)surface->memType;
        imported = surface->isImportedBuf ? 1 : 0;
        device = device_pointer(surface->surfaceList[0].dataPtr);
    }
    fprintf(stderr, "IPC_DMABUF_CLIENT mem=%d imported=%d dmabuf=%d device=%d\n", mem, imported,
            dmabuf, device);
    if (mem != 2 || !imported || !dmabuf || !device)
        fprintf(stderr, "IPC_DMABUF_FAIL client frame is not an imported device DMA-BUF\n");
    return GST_PAD_PROBE_OK;
}

__attribute__((constructor)) static void identify_device(void)
{
    hipDeviceProp_t prop;
    int id = 0;
    if (hipGetDevice(&id) != hipSuccess || hipGetDeviceProperties(&prop, id) != hipSuccess) {
        fprintf(stderr, "IPC_DMABUF_DEVICE: unavailable\n");
        return;
    }
    fprintf(stderr, "IPC_DMABUF_DEVICE: name=%s integrated=%d id=%d\n", prop.name, prop.integrated,
            id);
}

GstElement *__wrap_gst_element_factory_make(const gchar *factory, const gchar *name)
{
    GstElement *element = __real_gst_element_factory_make(factory, name);
    GstPad *pad;
    if (!element || !factory)
        return element;
    /* GStreamer 1.28 dropped the state-changed signal. The export and import
     * probes are installed in element init, before factory_make returns, so a
     * buffer probe added here runs after them. The inner unixfd element is
     * added later, on NULL→READY. */
    if (strcmp(factory, "nvunixfdsink") == 0) {
        g_signal_connect(element, "element-added", G_CALLBACK(on_child_added), (gpointer)"SINK");
        pad = gst_element_get_static_pad(element, "sink");
        if (pad) {
            gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe_server, NULL, NULL);
            gst_object_unref(pad);
        }
    }
    if (strcmp(factory, "nvunixfdsrc") == 0) {
        g_signal_connect(element, "element-added", G_CALLBACK(on_child_added), (gpointer)"SRC");
        pad = gst_element_get_static_pad(element, "src");
        if (pad) {
            gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe_client, NULL, NULL);
            gst_object_unref(pad);
        }
    }
    if (strcmp(factory, "nvurisrcbin") == 0) {
        g_signal_connect(element, "deep-element-added", G_CALLBACK(on_ipc_deep_added), NULL);
        g_signal_connect(element, "pad-added", G_CALLBACK(on_ipc_pad_added), NULL);
    }
    return element;
}
