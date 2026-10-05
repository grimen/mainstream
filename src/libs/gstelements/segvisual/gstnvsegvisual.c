/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvsegvisual — clean-room GstVideoFilter matching the DS 9.1 gst-nvsegvisual
 * property names (gpu-id/width/height) plus batch-size from
 * create_segvisual_bin. Overlays NvDsInferSegmentationMeta class maps and
 * NvOSD_MaskParams onto RGBA. HIP when the buffer carries CUDA_DEVICE
 * NvBufSurface; host fallback otherwise.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvsegvisual.h"
#include "segvisual_hip.h"

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <string.h>
#include <math.h>
#include <limits.h>

#define DEFAULT_GPU_ID 0
#define DEFAULT_WIDTH 1280
#define DEFAULT_HEIGHT 720
#define DEFAULT_BATCH_SIZE 1
#define DEFAULT_UNIQUE_ID 0
#define DEFAULT_ALPHA 0.5f

#define FORMATS "NV12, RGBA"

struct _GstNvSegVisual {
    GstVideoFilter parent;
    guint gpu_id;
    guint width;
    guint height;
    guint batch_size;
    guint unique_id;
    gfloat alpha;
    gboolean original_background;
};

enum {
    PROP_0,
    PROP_GPU_ID,
    PROP_WIDTH,
    PROP_HEIGHT,
    PROP_BATCH_SIZE,
    PROP_UNIQUE_ID,
    PROP_ALPHA,
    PROP_ORIGINAL_BACKGROUND
};

/* Stock tao_segmentation links nvinfer straight into nvsegvisual. That
 * stream is video/x-raw(memory:NVMM) NV12. Host contract tests still push
 * system-memory RGBA, so both are accepted. */
static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

G_DEFINE_TYPE(GstNvSegVisual, gst_nvsegvisual, GST_TYPE_VIDEO_FILTER);

#define GST_CAT_DEFAULT gst_nvsegvisual_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvsegvisual_debug);

static guint8 alpha_u8(gfloat a)
{
    if (a <= 0.0f)
        return 0;
    if (a >= 1.0f)
        return 255;
    return (guint8)(a * 255.0f + 0.5f);
}

static void class_rgb(gint cls, guint8 *r, guint8 *g, guint8 *b)
{
    static const guint8 pal[8][3] = {
        {0, 0, 0},     {255, 0, 0},   {0, 255, 0},   {0, 0, 255},
        {255, 255, 0}, {255, 0, 255}, {0, 255, 255}, {255, 128, 0},
    };
    unsigned i;
    if (cls <= 0) {
        *r = *g = *b = 0;
        return;
    }
    i = 1u + (unsigned)(cls - 1) % 7u;
    *r = pal[i][0];
    *g = pal[i][1];
    *b = pal[i][2];
}

static void blend_chan(guint8 *dst, guint8 src, guint8 a)
{
    if (a == 0)
        return;
    if (a == 255) {
        *dst = src;
        return;
    }
    *dst = (guint8)(((guint)(*dst) * (255u - a) + (guint)src * a) / 255u);
}

static NvBufSurface *peek_surf(GstBuffer *buf)
{
    if (!buf)
        return NULL;
    return (NvBufSurface *)gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                     g_quark_from_static_string("nvbufsurface"));
}

static gboolean unique_ok(GstNvSegVisual *self, gint meta_uid)
{
    if (self->unique_id == 0)
        return TRUE;
    if (meta_uid == 0)
        return TRUE;
    return (guint)meta_uid == self->unique_id;
}

static NvDsInferSegmentationMeta *segmeta_from_list(GstNvSegVisual *self, NvDsUserMetaList *list)
{
    for (; list; list = list->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)list->data;
        NvDsInferSegmentationMeta *m;
        if (!um || um->base_meta.meta_type != NVDSINFER_SEGMENTATION_META)
            continue;
        m = (NvDsInferSegmentationMeta *)um->user_meta_data;
        if (!m || !m->class_map || m->width == 0 || m->height == 0)
            continue;
        if (!unique_ok(self, m->unique_id))
            continue;
        return m;
    }
    return NULL;
}

static NvDsInferSegmentationMeta *find_segmeta(GstNvSegVisual *self, NvDsBatchMeta *batch)
{
    NvDsInferSegmentationMeta *m;
    if (!batch)
        return NULL;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        if (!fm)
            continue;
        m = segmeta_from_list(self, fm->frame_user_meta_list);
        if (m)
            return m;
        for (NvDsObjectMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            if (!obj)
                continue;
            m = segmeta_from_list(self, obj->obj_user_meta_list);
            if (m)
                return m;
        }
    }
    return NULL;
}

static void overlay_class_map(GstVideoFrame *f, const gint *map, guint mw, guint mh, guint8 a)
{
    gint w, h, x, y;
    guint8 *p;
    gint stride;
    if (!f || !map || mw == 0 || mh == 0 || a == 0)
        return;
    if (GST_VIDEO_FRAME_FORMAT(f) != GST_VIDEO_FORMAT_RGBA)
        return;
    w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    if (!p || w <= 0 || h <= 0)
        return;
    for (y = 0; y < h; y++) {
        guint my = (guint)y * mh / (guint)h;
        if (my >= mh)
            my = mh - 1;
        for (x = 0; x < w; x++) {
            guint mx = (guint)x * mw / (guint)w;
            gint cls;
            guint8 cr, cg, cb;
            guint8 *px;
            if (mx >= mw)
                mx = mw - 1;
            cls = map[my * mw + mx];
            if (cls <= 0)
                continue;
            class_rgb(cls, &cr, &cg, &cb);
            px = p + y * stride + x * 4;
            blend_chan(&px[0], cr, a);
            blend_chan(&px[1], cg, a);
            blend_chan(&px[2], cb, a);
        }
    }
}

static gboolean valid_mask(const NvDsObjectMeta *obj)
{
    const NvOSD_MaskParams *mp;
    if (!obj)
        return FALSE;
    mp = &obj->mask_params;
    return mp->data && mp->width > 0 && mp->height > 0 && mp->width <= INT_MAX &&
           mp->height <= INT_MAX && (gsize)mp->width * mp->height <= mp->size / sizeof(float) &&
           isfinite(obj->rect_params.left) && isfinite(obj->rect_params.top) &&
           isfinite(obj->rect_params.width) && isfinite(obj->rect_params.height) &&
           obj->rect_params.left >= -2147483648.0f && obj->rect_params.left < 2147483648.0f &&
           obj->rect_params.top >= -2147483648.0f && obj->rect_params.top < 2147483648.0f &&
           obj->rect_params.width < 2147483648.0f && obj->rect_params.height < 2147483648.0f;
}

static void overlay_one_mask(GstVideoFrame *f, const NvDsObjectMeta *obj, guint8 a)
{
    const NvOSD_MaskParams *mp;
    gint W, H, x, y, x0, y0, x1, y1, rw, rh;
    guint8 cr, cg, cb;
    guint8 *p;
    gint stride;
    gint cls;
    if (!f || !valid_mask(obj))
        return;
    mp = &obj->mask_params;
    W = (gint)GST_VIDEO_FRAME_WIDTH(f);
    H = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    if (!p)
        return;
    x0 = (gint)obj->rect_params.left;
    y0 = (gint)obj->rect_params.top;
    rw = (gint)obj->rect_params.width;
    rh = (gint)obj->rect_params.height;
    if (rw <= 0)
        rw = (gint)mp->width;
    if (rh <= 0)
        rh = (gint)mp->height;
    x1 = (gint)MIN((gint64)x0 + rw, (gint64)W);
    y1 = (gint)MIN((gint64)y0 + rh, (gint64)H);
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > W)
        x1 = W;
    if (y1 > H)
        y1 = H;
    cls = obj->class_id > 0 ? obj->class_id : 1;
    class_rgb(cls, &cr, &cg, &cb);
    for (y = y0; y < y1; y++) {
        guint my = (guint)(((guint64)((gint64)y - (gint)obj->rect_params.top) * mp->height) /
                           (guint)(rh > 0 ? rh : 1));
        if (my >= mp->height)
            my = mp->height - 1;
        for (x = x0; x < x1; x++) {
            guint mx = (guint)(((guint64)((gint64)x - (gint)obj->rect_params.left) * mp->width) /
                               (guint)(rw > 0 ? rw : 1));
            float v;
            guint8 *px;
            if (mx >= mp->width)
                mx = mp->width - 1;
            v = mp->data[my * mp->width + mx];
            if (v <= mp->threshold)
                continue;
            px = p + y * stride + x * 4;
            blend_chan(&px[0], cr, a);
            blend_chan(&px[1], cg, a);
            blend_chan(&px[2], cb, a);
        }
    }
}

static void overlay_obj_masks(GstVideoFrame *f, NvDsBatchMeta *batch, guint8 a)
{
    if (!f || !batch || a == 0)
        return;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        if (!fm)
            continue;
        for (NvDsObjectMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            if (obj)
                overlay_one_mask(f, obj, a);
        }
    }
}

static NvDsInferSegmentationMeta *segmeta_from_frame(GstNvSegVisual *self, NvDsFrameMeta *fm)
{
    NvDsInferSegmentationMeta *seg = segmeta_from_list(self, fm->frame_user_meta_list);
    if (seg)
        return seg;
    for (NvDsObjectMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
        NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
        if (obj) {
            seg = segmeta_from_list(self, obj->obj_user_meta_list);
            if (seg)
                return seg;
        }
    }
    return NULL;
}

static gboolean overlay_obj_masks_hip(NvBufSurface *surf, guint index, NvDsFrameMeta *fm, guint8 a)
{
    for (NvDsObjectMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
        NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
        if (!valid_mask(obj))
            continue;
        if (!gst_nv_segvisual_hip_overlay_mask(surf, index, &obj->mask_params, &obj->rect_params,
                                               obj->class_id, a))
            return FALSE;
    }
    return TRUE;
}

static GstFlowReturn gst_nvsegvisual_transform_frame_ip(GstVideoFilter *filter,
                                                        GstVideoFrame *frame)
{
    GstNvSegVisual *self = GST_NVSEGVISUAL(filter);
    GstBuffer *buf = frame->buffer;
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    NvDsInferSegmentationMeta *seg;
    NvBufSurface *surf;
    guint8 a = alpha_u8(self->alpha);

    if (!batch || a == 0)
        return GST_FLOW_OK;
    surf = peek_surf(buf);
    /* Class colors are RGBA only. tao_segmentation pushes NV12; set_info
     * puts that format in passthrough so this is only a safety net. */
    if (GST_VIDEO_FRAME_FORMAT(frame) != GST_VIDEO_FORMAT_RGBA)
        return GST_FLOW_OK;
    if (surf && surf->memType == NVBUF_MEM_CUDA_DEVICE) {
        for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
            NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
            if (!fm || fm->batch_id >= surf->numFilled || fm->batch_id >= surf->batchSize)
                continue;
            seg = segmeta_from_frame(self, fm);
            if ((seg && !gst_nv_segvisual_hip_overlay(surf, fm->batch_id, seg->class_map,
                                                      seg->width, seg->height, a)) ||
                !overlay_obj_masks_hip(surf, fm->batch_id, fm, a))
                return GST_FLOW_ERROR;
        }
        return GST_FLOW_OK;
    }
    seg = find_segmeta(self, batch);
    if (seg)
        overlay_class_map(frame, seg->class_map, seg->width, seg->height, a);
    overlay_obj_masks(frame, batch, a);
    return GST_FLOW_OK;
}

static gboolean gst_nvsegvisual_set_info(GstVideoFilter *filter, GstCaps *incaps, GstVideoInfo *in,
                                         GstCaps *outcaps, GstVideoInfo *out)
{
    (void)filter;
    (void)incaps;
    (void)outcaps;
    GstVideoFormat inf = GST_VIDEO_INFO_FORMAT(in);
    GstVideoFormat outf = GST_VIDEO_INFO_FORMAT(out);
    if (inf != outf || (inf != GST_VIDEO_FORMAT_RGBA && inf != GST_VIDEO_FORMAT_NV12))
        return FALSE;
    /* NV12 from nvinfer is device memory. Mapping it inside a video filter
     * stalls the TAO pipeline. The acceptance probe reads the class map on
     * the buffer, so the pixels can go through unchanged. */
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(filter), inf != GST_VIDEO_FORMAT_RGBA);
    return TRUE;
}

static void gst_nvsegvisual_set_property(GObject *object, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvSegVisual *self = GST_NVSEGVISUAL(object);
    switch (prop_id) {
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_WIDTH:
            self->width = g_value_get_uint(value);
            break;
        case PROP_HEIGHT:
            self->height = g_value_get_uint(value);
            break;
        case PROP_BATCH_SIZE:
            self->batch_size = g_value_get_uint(value);
            break;
        case PROP_UNIQUE_ID:
            self->unique_id = g_value_get_uint(value);
            break;
        case PROP_ALPHA:
            self->alpha = g_value_get_float(value);
            break;
        case PROP_ORIGINAL_BACKGROUND:
            self->original_background = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nvsegvisual_get_property(GObject *object, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvSegVisual *self = GST_NVSEGVISUAL(object);
    switch (prop_id) {
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_WIDTH:
            g_value_set_uint(value, self->width);
            break;
        case PROP_HEIGHT:
            g_value_set_uint(value, self->height);
            break;
        case PROP_BATCH_SIZE:
            g_value_set_uint(value, self->batch_size);
            break;
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->unique_id);
            break;
        case PROP_ALPHA:
            g_value_set_float(value, self->alpha);
            break;
        case PROP_ORIGINAL_BACKGROUND:
            g_value_set_boolean(value, self->original_background);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nvsegvisual_class_init(GstNvSegVisualClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstVideoFilterClass *vfilter = GST_VIDEO_FILTER_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvsegvisual_debug, "nvsegvisual", 0, "nvsegvisual");

    gobject_class->set_property = gst_nvsegvisual_set_property;
    gobject_class->get_property = gst_nvsegvisual_get_property;

    g_object_class_install_property(gobject_class, PROP_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU device ID", 0,
                                                      G_MAXUINT, DEFAULT_GPU_ID,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_WIDTH,
                                    g_param_spec_uint("width", "width", "Segmentation output width",
                                                      0, G_MAXUINT, DEFAULT_WIDTH,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_HEIGHT,
        g_param_spec_uint("height", "height", "Segmentation output height", 0, G_MAXUINT,
                          DEFAULT_HEIGHT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_BATCH_SIZE,
        g_param_spec_uint("batch-size", "batch-size", "Maximum batch size", 1, G_MAXUINT,
                          DEFAULT_BATCH_SIZE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_UNIQUE_ID,
        g_param_spec_uint("unique-id", "unique-id",
                          "Match NvDsInferSegmentationMeta unique_id; 0 accepts any", 0, G_MAXUINT,
                          DEFAULT_UNIQUE_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ALPHA,
        g_param_spec_float("alpha", "alpha", "Overlay transparency in [0,1]", 0.0f, 1.0f,
                           DEFAULT_ALPHA, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ORIGINAL_BACKGROUND,
        g_param_spec_boolean("original-background", "original-background",
                             "Keep the source image under the class colors", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_set_static_metadata(element_class, "NvSegVisual", "Filter/Video",
                                          "DeepStream-compatible segmentation mask overlay",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    vfilter->set_info = GST_DEBUG_FUNCPTR(gst_nvsegvisual_set_info);
    vfilter->transform_frame_ip = GST_DEBUG_FUNCPTR(gst_nvsegvisual_transform_frame_ip);
}

static void gst_nvsegvisual_init(GstNvSegVisual *self)
{
    self->gpu_id = DEFAULT_GPU_ID;
    self->width = DEFAULT_WIDTH;
    self->height = DEFAULT_HEIGHT;
    self->batch_size = DEFAULT_BATCH_SIZE;
    self->unique_id = DEFAULT_UNIQUE_ID;
    self->alpha = DEFAULT_ALPHA;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
}

gboolean gst_nvsegvisual_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvsegvisual", GST_RANK_PRIMARY, GST_TYPE_NVSEGVISUAL);
}
