/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <gst/gst.h>
#include <gst/video/video.h>
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_dewarper_meta.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

GstElement *__real_gst_element_factory_make(const gchar *, const gchar *);

static int g_frames;

static NvDewarperSurfaceMeta *find_dewarp_meta(GstBuffer *buffer)
{
    gpointer state = NULL;
    GstMeta *meta;
    while ((meta = gst_buffer_iterate_meta(buffer, &state))) {
        NvDsMeta *nvds;
        if (meta->info->api != NVDS_META_API_TYPE)
            continue;
        nvds = (NvDsMeta *)meta;
        if (nvds->meta_type == NVDS_DEWARPER_GST_META)
            return (NvDewarperSurfaceMeta *)nvds->meta_data;
    }
    return NULL;
}

static void dump_frame(GstBuffer *buffer, const GstVideoInfo *info, const char *path)
{
    GstVideoFrame frame;
    FILE *out;
    guint row;
    if (!info || info->width <= 0 || info->height <= 0 || GST_VIDEO_INFO_N_PLANES(info) < 1)
        return;
    if (GST_VIDEO_INFO_COMP_PSTRIDE(info, 0) != 4)
        return;
    if (!gst_video_frame_map(&frame, info, buffer, GST_MAP_READ))
        return;
    out = fopen(path, "wb");
    if (!out) {
        gst_video_frame_unmap(&frame);
        return;
    }
    for (row = 0; row < info->height; row++) {
        const guint8 *src = (const guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&frame, 0) +
                            (gsize)row * GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
        fwrite(src, 1, (size_t)info->width * 4, out);
    }
    fclose(out);
    gst_video_frame_unmap(&frame);
}

static void on_decode_pad(GstElement *element, GstPad *pad, gpointer unused)
{
    GstCaps *caps = gst_pad_get_current_caps(pad);
    gchar *text = caps ? gst_caps_to_string(caps) : g_strdup("none");
    (void)element;
    (void)unused;
    fprintf(stderr, "ISSUE_450_PAD %s\n", text);
    g_free(text);
    if (caps)
        gst_caps_unref(caps);
}

static GstPadProbeReturn observe_dewarp(GstPad *pad, GstPadProbeInfo *info, gpointer unused)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    GstVideoMeta *video;
    GstVideoInfo vinfo;
    GstCaps *caps;
    NvDewarperSurfaceMeta *meta;
    NvBufSurface *surface;
    const char *dump;
    int mem = -1;
    int width = 0;
    int height = 0;
    gboolean have_info = FALSE;
    guint i;
    (void)unused;
    if (!buffer)
        return GST_PAD_PROBE_OK;
    video = gst_buffer_get_video_meta(buffer);
    caps = gst_pad_get_current_caps(pad);
    if (caps && gst_video_info_from_caps(&vinfo, caps))
        have_info = TRUE;
    if (caps)
        gst_caps_unref(caps);
    if (video && video->width > 0 && video->height > 0) {
        width = video->width;
        height = video->height;
    }
    else if (have_info) {
        width = (int)GST_VIDEO_INFO_WIDTH(&vinfo);
        height = (int)GST_VIDEO_INFO_HEIGHT(&vinfo);
    }
    meta = find_dewarp_meta(buffer);
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buffer),
                                        g_quark_from_static_string("nvbufsurface"));
    if (surface)
        mem = (int)surface->memType;
    fprintf(stderr, "ISSUE_450_DEWARP w=%d h=%d surfaces=%u mem=%d source=%u types=", width, height,
            meta ? meta->num_filled_surfaces : 0, mem, meta ? meta->source_id : 0);
    if (meta) {
        for (i = 0; i < meta->num_filled_surfaces && i < MAX_DEWARPED_VIEWS; i++)
            fprintf(stderr, "%s%u", i ? "," : "", meta->type[i]);
    }
    fprintf(stderr, "\n");
    dump = g_getenv("ISSUE_450_DUMP");
    if (g_frames == 0 && dump && dump[0] && have_info)
        dump_frame(buffer, &vinfo, dump);
    g_frames++;
    return GST_PAD_PROBE_OK;
}

__attribute__((constructor)) static void identify_device(void)
{
    hipDeviceProp_t prop;
    int id = 0;
    if (hipGetDevice(&id) != hipSuccess || hipGetDeviceProperties(&prop, id) != hipSuccess) {
        fprintf(stderr, "ISSUE_450_DEVICE: unavailable\n");
        return;
    }
    fprintf(stderr, "ISSUE_450_DEVICE: name=%s integrated=%d id=%d\n", prop.name, prop.integrated,
            id);
}

GstElement *__wrap_gst_element_factory_make(const gchar *factory, const gchar *name)
{
    GstElement *element = __real_gst_element_factory_make(factory, name);
    GstPad *pad;
    if (!element || !factory)
        return element;
    if (strcmp(factory, "uridecodebin") == 0) {
        g_signal_connect(element, "pad-added", G_CALLBACK(on_decode_pad), NULL);
    }
    if (strcmp(factory, "nvdewarper") == 0) {
        pad = gst_element_get_static_pad(element, "src");
        if (pad) {
            gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe_dewarp, NULL, NULL);
            gst_object_unref(pad);
        }
    }
    return element;
}
