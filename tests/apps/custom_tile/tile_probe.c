/* Interpose gst_element_factory_make and copy each nvmultistreamtiler
 * src buffer. The unmodified app is not rebuilt to dump frames. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_frames;
static char g_prefix[512];

static void report_frames(void)
{
    fprintf(stderr, "CUSTOM_TILE_BUFFERS n=%d\n", g_frames);
}

static void copy_plane(FILE *out, const GstVideoFrame *frame, guint plane, guint width,
                       guint rows)
{
    guint8 *data = GST_VIDEO_FRAME_PLANE_DATA(frame, plane);
    gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(frame, plane);
    for (guint y = 0; y < rows; y++)
        fwrite(data + (size_t)y * (size_t)stride, 1, width, out);
}

static GstPadProbeReturn on_tiler_src(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    GstCaps *caps;
    GstVideoInfo vinfo;
    GstVideoFrame frame;
    FILE *out;
    const char *fmt;
    guint width, height;
    char path[576];
    int index;
    (void)user_data;
    if (!buf)
        return GST_PAD_PROBE_OK;
    index = g_frames++;
    if (index >= 32 || !g_prefix[0])
        return GST_PAD_PROBE_OK;
    snprintf(path, sizeof path, "%s.%02d.nv12", g_prefix, index);
    caps = gst_pad_get_current_caps(pad);
    if (!caps || !gst_video_info_from_caps(&vinfo, caps) ||
        !gst_video_frame_map(&frame, &vinfo, buf, GST_MAP_READ)) {
        fprintf(stderr, "CUSTOM_TILE_PROBE_FAIL map\n");
        if (caps)
            gst_caps_unref(caps);
        return GST_PAD_PROBE_OK;
    }
    width = GST_VIDEO_FRAME_WIDTH(&frame);
    height = GST_VIDEO_FRAME_HEIGHT(&frame);
    fmt = gst_video_format_to_string(GST_VIDEO_FRAME_FORMAT(&frame));
    out = fopen(path, "wb");
    if (!out) {
        fprintf(stderr, "CUSTOM_TILE_PROBE_FAIL open\n");
        gst_video_frame_unmap(&frame);
        gst_caps_unref(caps);
        return GST_PAD_PROBE_OK;
    }
    if (GST_VIDEO_FRAME_FORMAT(&frame) == GST_VIDEO_FORMAT_NV12) {
        copy_plane(out, &frame, 0, width, height);
        copy_plane(out, &frame, 1, width, height / 2);
    } else if (GST_VIDEO_FRAME_FORMAT(&frame) == GST_VIDEO_FORMAT_RGBA) {
        copy_plane(out, &frame, 0, width * 4, height);
    } else {
        fprintf(stderr, "CUSTOM_TILE_PROBE_FAIL format=%s\n", fmt);
    }
    fclose(out);
    if (index == 0)
        fprintf(stderr, "CUSTOM_TILE_FRAME width=%u height=%u format=%s\n", width, height, fmt);
    gst_video_frame_unmap(&frame);
    gst_caps_unref(caps);
    return GST_PAD_PROBE_OK;
}

GstElement *gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    static GstElement *(*real_make)(const gchar *, const gchar *) = NULL;
    static int reported = 0;
    GstElement *element;
    const char *path;
    if (!real_make) {
        real_make = dlsym(RTLD_NEXT, "gst_element_factory_make");
        if (!reported) {
            atexit(report_frames);
            reported = 1;
        }
    }
    if (!real_make)
        return NULL;
    element = real_make(factoryname, name);
    path = getenv("MAINSTREAM_461_FRAME");
    if (element && path && path[0] && factoryname &&
        strcmp(factoryname, "nvmultistreamtiler") == 0) {
        GstPad *src = gst_element_get_static_pad(element, "src");
        snprintf(g_prefix, sizeof g_prefix, "%s", path);
        if (src) {
            gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, on_tiler_src, NULL, NULL);
            gst_object_unref(src);
        }
    }
    return element;
}
