/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvofvisual — HSV color-wheel from NvDsOpticalFlowMeta (DS 9.1 names).
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvofvisual.h"
#include "of_meta.h"
#include "of_visual.h"

#include "nvbufsurface.h"

#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_GPU_ID 0
#define FORMATS "NV12, RGBA"

struct _GstNvOfVisual {
    GstBaseTransform parent;
    guint gpu_id;
    GstVideoInfo in_info;
    GstVideoInfo out_info;
};

enum { PROP_0, PROP_GPU_DEVICE_ID };

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string)RGBA, "
                                            "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                                            "framerate=(fraction)[ 0/1, MAX ]; "
                                            "video/x-raw(memory:NVMM), format=(string)RGBA, "
                                            "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                                            "framerate=(fraction)[ 0/1, MAX ]"));

G_DEFINE_TYPE(GstNvOfVisual, gst_nvofvisual, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvofvisual_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvofvisual_debug);

static void gst_nvofvisual_set_property(GObject *obj, guint prop_id, const GValue *value,
                                        GParamSpec *pspec)
{
    GstNvOfVisual *self = GST_NVOFVISUAL(obj);
    switch (prop_id) {
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvofvisual_get_property(GObject *obj, guint prop_id, GValue *value,
                                        GParamSpec *pspec)
{
    GstNvOfVisual *self = GST_NVOFVISUAL(obj);
    switch (prop_id) {
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static gboolean gst_nvofvisual_set_caps(GstBaseTransform *base, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvOfVisual *self = GST_NVOFVISUAL(base);
    if (!gst_video_info_from_caps(&self->in_info, incaps))
        return FALSE;
    if (!gst_video_info_from_caps(&self->out_info, outcaps))
        return FALSE;
    gst_base_transform_set_in_place(
        base, GST_VIDEO_INFO_FORMAT(&self->in_info) == GST_VIDEO_FORMAT_RGBA &&
                  GST_VIDEO_INFO_FORMAT(&self->out_info) == GST_VIDEO_FORMAT_RGBA);
    gst_base_transform_set_passthrough(base, FALSE);
    return TRUE;
}

static gboolean gst_nvofvisual_get_unit_size(GstBaseTransform *base, GstCaps *caps, gsize *size)
{
    GstVideoInfo info;
    (void)base;
    if (!caps || !size || !gst_video_info_from_caps(&info, caps))
        return FALSE;
    *size = GST_VIDEO_INFO_SIZE(&info);
    return TRUE;
}

static GstCaps *gst_nvofvisual_transform_caps(GstBaseTransform *base, GstPadDirection direction,
                                              GstCaps *caps, GstCaps *filter)
{
    GstCaps *ret;
    guint i, n;
    (void)base;
    if (!caps)
        return NULL;
    ret = gst_caps_copy(caps);
    n = gst_caps_get_size(ret);
    for (i = 0; i < n; i++) {
        GstStructure *s = gst_caps_get_structure(ret, i);
        gst_structure_set_name(s, "video/x-raw");
        if (direction == GST_PAD_SINK)
            gst_structure_set(s, "format", G_TYPE_STRING, "RGBA", NULL);
        else
            gst_structure_set(s, "format", G_TYPE_STRING, "RGBA", NULL);
    }
    if (filter) {
        GstCaps *f = gst_caps_intersect(ret, filter);
        gst_caps_unref(ret);
        ret = f;
    }
    return ret;
}

/* Basetransform copies GstNvMuxSurfaceMeta onto the RGBA output, and that meta
 * puts the upstream NV12 CUDA surface back on qdata "nvbufsurface". The color
 * wheel is the mapped video frame. nvmultistreamtiler trusts the surface and
 * returns GST_FLOW_ERROR when its format is not the negotiated RGBA. */
static void drop_non_rgba_surface(GstBuffer *buf)
{
    GQuark quark = g_quark_from_static_string("nvbufsurface");
    NvBufSurface *surf;
    GType api;
    GstMeta *meta;

    if (!buf)
        return;
    surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), quark);
    if (surf && surf->batchSize > 0 && surf->surfaceList &&
        surf->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_RGBA)
        return;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), quark, NULL, NULL);
    api = g_type_from_name("GstNvMuxSurfaceMetaAPI");
    if (!api)
        return;
    meta = gst_buffer_get_meta(buf, api);
    if (meta)
        gst_buffer_remove_meta(buf, meta);
}

static GstFlowReturn gst_nvofvisual_transform_ip(GstBaseTransform *base, GstBuffer *buf)
{
    GstNvOfVisual *self = GST_NVOFVISUAL(base);
    GstVideoFrame f;
    NvDsOpticalFlowMeta *of;
    if (!gst_video_frame_map(&f, &self->out_info, buf, GST_MAP_WRITE))
        return GST_FLOW_ERROR;
    of = of_meta_from_buffer(buf);
    of_visual_rgba(of, GST_VIDEO_FRAME_PLANE_DATA(&f, 0), (int)GST_VIDEO_FRAME_WIDTH(&f),
                   (int)GST_VIDEO_FRAME_HEIGHT(&f), (int)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0));
    gst_video_frame_unmap(&f);
    drop_non_rgba_surface(buf);
    return GST_FLOW_OK;
}

static GstFlowReturn gst_nvofvisual_transform(GstBaseTransform *base, GstBuffer *inbuf,
                                              GstBuffer *outbuf)
{
    GstNvOfVisual *self = GST_NVOFVISUAL(base);
    GstVideoFrame f;
    NvDsOpticalFlowMeta *of;
    if (!gst_video_frame_map(&f, &self->out_info, outbuf, GST_MAP_WRITE))
        return GST_FLOW_ERROR;
    of = of_meta_from_buffer(inbuf);
    of_visual_rgba(of, GST_VIDEO_FRAME_PLANE_DATA(&f, 0), (int)GST_VIDEO_FRAME_WIDTH(&f),
                   (int)GST_VIDEO_FRAME_HEIGHT(&f), (int)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0));
    gst_video_frame_unmap(&f);
    drop_non_rgba_surface(outbuf);
    return GST_FLOW_OK;
}

static void gst_nvofvisual_class_init(GstNvOfVisualClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvofvisual_debug, "nvofvisual", 0, "nvofvisual");

    gobject_class->set_property = gst_nvofvisual_set_property;
    gobject_class->get_property = gst_nvofvisual_get_property;

    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint("gpu-id", "gpu-id", "GPU device ID", 0, G_MAXUINT, DEFAULT_GPU_ID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));

    gst_element_class_set_static_metadata(element_class, "nvofvisual", "Filter/Video",
                                          "DeepStream-compatible optical-flow color-wheel",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    trans->set_caps = GST_DEBUG_FUNCPTR(gst_nvofvisual_set_caps);
    trans->transform_caps = GST_DEBUG_FUNCPTR(gst_nvofvisual_transform_caps);
    trans->transform_ip = GST_DEBUG_FUNCPTR(gst_nvofvisual_transform_ip);
    trans->transform = GST_DEBUG_FUNCPTR(gst_nvofvisual_transform);
    trans->get_unit_size = GST_DEBUG_FUNCPTR(gst_nvofvisual_get_unit_size);
    trans->passthrough_on_same_caps = FALSE;
}

static void gst_nvofvisual_init(GstNvOfVisual *self)
{
    self->gpu_id = DEFAULT_GPU_ID;
    gst_video_info_init(&self->in_info);
    gst_video_info_init(&self->out_info);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvofvisual_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvofvisual", GST_RANK_PRIMARY, GST_TYPE_NVOFVISUAL);
}
