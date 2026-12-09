/* SPDX-License-Identifier: Apache-2.0 */
/* Read-only VA export layout probe; no throughput claim. */
#define GST_USE_UNSTABLE_API
#include <gst/gst.h>
#include <gst/va/gstva.h>
#include <inttypes.h>
#include <unistd.h>
#include <va/va_drmcommon.h>
static GMainLoop *loop;
static unsigned frames, failures;
static gboolean stop(gpointer unused)
{
    (void)unused;
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}
static void frame(GstElement *sink, GstBuffer *buffer, GstPad *pad, gpointer unused)
{
    (void)sink;
    (void)pad;
    (void)unused;
    if (frames >= 4)
        return;
    GstVaDisplay *display = gst_va_buffer_peek_display(buffer);
    VASurfaceID surface = gst_va_buffer_get_surface(buffer);
    VADisplay dpy = display ? gst_va_display_get_va_dpy(display) : NULL;
    if (dpy && frames == 0) {
        VADisplayAttribute copy = {.type = VADisplayAttribCopy};
        VAStatus status = vaGetDisplayAttributes(dpy, &copy, 1);
        g_print("COPY_CAP {\"status\":%d,\"modes\":%d,\"flags\":%u}\n", status, copy.value,
                copy.flags);
    }
    VADRMPRIMESurfaceDescriptor desc = {0};
    if (!dpy || surface == VA_INVALID_ID || vaSyncSurface(dpy, surface) != VA_STATUS_SUCCESS ||
        vaExportSurfaceHandle(dpy, surface, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                              VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS,
                              &desc) != VA_STATUS_SUCCESS) {
        failures++;
        g_idle_add(stop, NULL);
        return;
    }
    g_print("{\"frame\":%u,\"surface\":%u,\"width\":%u,\"height\":%u,\"objects\":[", frames,
            surface, desc.width, desc.height);
    for (unsigned i = 0; i < desc.num_objects; ++i) {
        g_print("%s{\"modifier\":\"0x%016" PRIx64 "\",\"bytes\":%u}", i ? "," : "",
                desc.objects[i].drm_format_modifier, desc.objects[i].size);
        close(desc.objects[i].fd);
    }
    g_print("]}\n");
    if (++frames == 4)
        g_idle_add(stop, NULL);
}
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc != 2)
        return 2;
    gchar *clip = g_strescape(argv[1], NULL);
    gchar *graph = g_strdup_printf("filesrc location=\"%s\" ! qtdemux ! h264parse ! vah264dec ! "
                                   "video/x-raw(memory:VAMemory),format=NV12 ! fakesink name=sink "
                                   "signal-handoffs=true sync=false",
                                   clip);
    GError *error = NULL;
    GstElement *pipeline = gst_parse_launch(graph, &error);
    g_free(graph);
    g_free(clip);
    if (!pipeline || error) {
        g_printerr("%s\n", error ? error->message : "no pipeline");
        return 1;
    }
    loop = g_main_loop_new(NULL, FALSE);
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    g_signal_connect(sink, "handoff", G_CALLBACK(frame), NULL);
    guint timeout = g_timeout_add_seconds(10, stop, NULL);
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    g_main_loop_run(loop);
    g_source_remove(timeout);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(pipeline);
    g_main_loop_unref(loop);
    return failures || frames != 4;
}
