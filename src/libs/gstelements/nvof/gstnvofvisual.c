/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvofvisual — HSV color-wheel from NvDsOpticalFlowMeta (DS 9.1 names).
 *
 * Under memory:NVMM caps the output buffer's memory is an NvBufSurface
 * descriptor, as DeepStream NVMM buffers are (gst-nvimage gstnvimagedec.cpp
 * sizes its output buffer to sizeof(NvBufSurface)). The DS anomaly and nvof
 * samples link nvstreammux ! nvof ! nvofvisual ! nvmultistreamtiler with no
 * converter, so the input is the mux's descriptor and the output is one RGBA
 * frame per batch slot (Gst-nvofvisual docs: "GStreamer buffer containing
 * RGBA frame(s)").
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvofvisual.h"
#include "gstnvdsmeta.h"
#include "of_meta.h"
#include "of_visual.h"

#include "nvbufsurface.h"
#include "../../surface/nvbufsurface_priv.h"

#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_GPU_ID 0
#define FORMATS "NV12, RGBA"

/* NVMM output surfaces are reused: NvBufSurfaceCreate is a device allocation
 * on AMD, too slow per frame. An output buffer's surface goes back to the
 * cache when the buffer is freed; a surface that is still referenced
 * elsewhere, or that no longer matches the cache's key, is destroyed instead.
 * The cache is shared with the buffers, so it outlives the element. */
#define SURFACE_CACHE_MAX 8

typedef struct {
    gint refs;
    GMutex lock;
    guint generation; /* bumped whenever the free list is flushed */
    NvBufSurfaceMemType mem;
    guint width, height, batch, gpu;
    NvBufSurface *free_list[SURFACE_CACHE_MAX];
    guint n_free;
} SurfaceCache;

typedef struct {
    SurfaceCache *cache;
    NvBufSurface *surf;
    guint generation;
} CachedSurface;

struct _GstNvOfVisual {
    GstBaseTransform parent;
    guint gpu_id;
    GstVideoInfo in_info;
    GstVideoInfo out_info;
    gboolean nvmm;
    SurfaceCache *cache;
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
    GstCapsFeatures *features;
    if (!gst_video_info_from_caps(&self->in_info, incaps))
        return FALSE;
    if (!gst_video_info_from_caps(&self->out_info, outcaps))
        return FALSE;
    /* transform_caps keeps the features, so both sides agree. */
    features = gst_caps_get_features(outcaps, 0);
    self->nvmm = features && gst_caps_features_contains(features, "memory:NVMM");
    /* An NVMM input surface is shared with the other tee branch (dsdirection,
     * nvdsosd in the anomaly app), so the wheel never paints it in place. */
    gst_base_transform_set_in_place(
        base, !self->nvmm && GST_VIDEO_INFO_FORMAT(&self->in_info) == GST_VIDEO_FORMAT_RGBA &&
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

static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void remove_mux_surface_meta(GstBuffer *buf)
{
    GType api = g_type_from_name("GstNvMuxSurfaceMetaAPI");
    GstMeta *meta = api ? gst_buffer_get_meta(buf, api) : NULL;
    if (meta)
        gst_buffer_remove_meta(buf, meta);
}

/* Basetransform copies GstNvMuxSurfaceMeta onto the RGBA output, and that meta
 * puts the upstream NV12 CUDA surface back on qdata "nvbufsurface". The color
 * wheel is the mapped video frame. nvmultistreamtiler trusts the surface and
 * returns GST_FLOW_ERROR when its format is not the negotiated RGBA. */
static void drop_non_rgba_surface(GstBuffer *buf)
{
    NvBufSurface *surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    if (surf && surf->batchSize > 0 && surf->surfaceList &&
        surf->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_RGBA)
        return;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark(), NULL, NULL);
    remove_mux_surface_meta(buf);
}

/* The surface an NVMM buffer carries: qdata, else the descriptor memory. */
static NvBufSurface *peek_surface(GstBuffer *buf)
{
    NvBufSurface *s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    GstMapInfo map = GST_MAP_INFO_INIT;
    if (s || gst_buffer_get_size(buf) != sizeof(NvBufSurface) ||
        !gst_buffer_map(buf, &map, GST_MAP_READ))
        return s;
    s = (NvBufSurface *)map.data;
    gst_buffer_unmap(buf, &map);
    return s;
}

static SurfaceCache *cache_new(void)
{
    SurfaceCache *c = g_new0(SurfaceCache, 1);
    c->refs = 1;
    g_mutex_init(&c->lock);
    return c;
}

static void cache_unref(SurfaceCache *c)
{
    if (!g_atomic_int_dec_and_test(&c->refs))
        return;
    g_mutex_clear(&c->lock);
    g_free(c);
}

/* Destroys the free list and retires every surface handed out before now. */
static void cache_flush(SurfaceCache *c)
{
    NvBufSurface *drop[SURFACE_CACHE_MAX];
    guint i, n;
    g_mutex_lock(&c->lock);
    n = c->n_free;
    memcpy(drop, c->free_list, n * sizeof(drop[0]));
    c->n_free = 0;
    c->generation++;
    g_mutex_unlock(&c->lock);
    for (i = 0; i < n; i++)
        NvBufSurfaceDestroy(drop[i]);
}

/* GstMemory release: keep the surface only when this buffer held its last
 * reference and the cache has not been flushed since it was handed out. */
static void cached_surface_release(gpointer data)
{
    CachedSurface *cs = data;
    SurfaceCache *c = cs->cache;
    NvBufBatch *b = nvbuf_batch_from_pub(cs->surf);
    gboolean kept = FALSE;
    g_mutex_lock(&c->lock);
    if (cs->generation == c->generation && c->n_free < SURFACE_CACHE_MAX && b &&
        g_atomic_int_get((gint *)&b->refs) == 1) {
        c->free_list[c->n_free++] = cs->surf;
        kept = TRUE;
    }
    g_mutex_unlock(&c->lock);
    if (!kept)
        NvBufSurfaceDestroy(cs->surf);
    cache_unref(c);
    g_free(cs);
}

/* A surface for this key: a cached one, else a new allocation. A new key
 * flushes the surfaces of the old one. */
static NvBufSurface *cache_acquire(SurfaceCache *c, const NvBufSurfaceCreateParams *p, guint batch,
                                   guint *generation)
{
    NvBufSurface *surf = NULL;
    gboolean same;
    g_mutex_lock(&c->lock);
    same = c->mem == p->memType && c->width == p->width && c->height == p->height &&
           c->batch == batch && c->gpu == p->gpuId;
    g_mutex_unlock(&c->lock);
    if (!same) {
        cache_flush(c);
        g_mutex_lock(&c->lock);
        c->mem = p->memType;
        c->width = p->width;
        c->height = p->height;
        c->batch = batch;
        c->gpu = p->gpuId;
        g_mutex_unlock(&c->lock);
    }
    g_mutex_lock(&c->lock);
    if (c->n_free > 0)
        surf = c->free_list[--c->n_free];
    *generation = c->generation;
    g_mutex_unlock(&c->lock);
    if (!surf && NvBufSurfaceCreate(&surf, batch, (NvBufSurfaceCreateParams *)p) != 0)
        return NULL;
    return surf;
}

/* NVMM output: a new RGBA surface with one slot per filled input slot, in the
 * input's memory type, wrapped as the buffer's descriptor memory. A device
 * input keeps a device output, so nvmultistreamtiler composes it with HIP. */
static GstFlowReturn gst_nvofvisual_prepare_output_buffer(GstBaseTransform *base, GstBuffer *inbuf,
                                                          GstBuffer **outbuf)
{
    GstNvOfVisual *self = GST_NVOFVISUAL(base);
    NvBufSurface *in_s, *surf = NULL;
    NvBufSurfaceCreateParams p = {0};
    guint n = 1, generation;
    CachedSurface *cs;
    GstBuffer *out;

    if (!self->nvmm)
        return GST_BASE_TRANSFORM_CLASS(gst_nvofvisual_parent_class)
            ->prepare_output_buffer(base, inbuf, outbuf);
    in_s = peek_surface(inbuf);
    if (in_s && in_s->numFilled > 0)
        n = MIN(in_s->numFilled, in_s->batchSize);
    p.gpuId = self->gpu_id;
    p.width = (guint)GST_VIDEO_INFO_WIDTH(&self->out_info);
    p.height = (guint)GST_VIDEO_INFO_HEIGHT(&self->out_info);
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = in_s ? in_s->memType : NVBUF_MEM_SYSTEM;
    surf = cache_acquire(self->cache, &p, n, &generation);
    if (!surf)
        return GST_FLOW_ERROR;
    surf->numFilled = n;
    cs = g_new(CachedSurface, 1);
    cs->cache = self->cache;
    cs->surf = surf;
    cs->generation = generation;
    g_atomic_int_inc(&self->cache->refs);
    out = gst_buffer_new_wrapped_full(0, surf, sizeof(NvBufSurface), 0, sizeof(NvBufSurface), cs,
                                      cached_surface_release);
    /* The default copy_metadata only fails for a buffer that is not writable. */
    (void)GST_BASE_TRANSFORM_GET_CLASS(base)->copy_metadata(base, inbuf, out);
    remove_mux_surface_meta(out);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(out), nvbuf_quark(), surf, NULL);
    *outbuf = out;
    return GST_FLOW_OK;
}

/* The flow for a batch slot: its frame's user meta. The first frame's flow
 * may also ride on the buffer alone (of_meta_attach without batch meta). */
static NvDsOpticalFlowMeta *slot_flow(GstBuffer *buf, guint slot)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    GList *fl, *ul;
    for (fl = batch ? batch->frame_meta_list : NULL; fl; fl = fl->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)fl->data;
        if (!f || f->batch_id != slot)
            continue;
        for (ul = f->frame_user_meta_list; ul; ul = ul->next) {
            NvDsUserMeta *um = (NvDsUserMeta *)ul->data;
            if (um && um->base_meta.meta_type == NVDS_OPTICAL_FLOW_META)
                return (NvDsOpticalFlowMeta *)um->user_meta_data;
        }
    }
    return slot == 0 ? of_meta_from_buffer(buf) : NULL;
}

/* The wheel is drawn on the host and written back through the surface map. */
static GstFlowReturn render_surface(GstBuffer *inbuf, NvBufSurface *surf)
{
    guint i;
    for (i = 0; i < surf->numFilled; i++) {
        NvBufSurfaceParams *sp = &surf->surfaceList[i];
        if (NvBufSurfaceMap(surf, (int)i, 0, NVBUF_MAP_WRITE) != 0)
            return GST_FLOW_ERROR;
        of_visual_rgba(slot_flow(inbuf, i), sp->mappedAddr.addr[0], (int)sp->width, (int)sp->height,
                       (int)sp->planeParams.pitch[0]);
        NvBufSurfaceSyncForDevice(surf, (int)i, 0);
        NvBufSurfaceUnMap(surf, (int)i, 0);
    }
    return GST_FLOW_OK;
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
    if (self->nvmm)
        return render_surface(inbuf, peek_surface(outbuf));
    if (!gst_video_frame_map(&f, &self->out_info, outbuf, GST_MAP_WRITE))
        return GST_FLOW_ERROR;
    of = of_meta_from_buffer(inbuf);
    of_visual_rgba(of, GST_VIDEO_FRAME_PLANE_DATA(&f, 0), (int)GST_VIDEO_FRAME_WIDTH(&f),
                   (int)GST_VIDEO_FRAME_HEIGHT(&f), (int)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0));
    gst_video_frame_unmap(&f);
    drop_non_rgba_surface(outbuf);
    return GST_FLOW_OK;
}

static gboolean gst_nvofvisual_stop(GstBaseTransform *base)
{
    cache_flush(GST_NVOFVISUAL(base)->cache);
    return TRUE;
}

static void gst_nvofvisual_finalize(GObject *obj)
{
    GstNvOfVisual *self = GST_NVOFVISUAL(obj);
    cache_flush(self->cache);
    cache_unref(self->cache);
    G_OBJECT_CLASS(gst_nvofvisual_parent_class)->finalize(obj);
}

static void gst_nvofvisual_class_init(GstNvOfVisualClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvofvisual_debug, "nvofvisual", 0, "nvofvisual");

    gobject_class->set_property = gst_nvofvisual_set_property;
    gobject_class->get_property = gst_nvofvisual_get_property;
    gobject_class->finalize = gst_nvofvisual_finalize;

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
    trans->prepare_output_buffer = GST_DEBUG_FUNCPTR(gst_nvofvisual_prepare_output_buffer);
    trans->stop = GST_DEBUG_FUNCPTR(gst_nvofvisual_stop);
    trans->passthrough_on_same_caps = FALSE;
}

static void gst_nvofvisual_init(GstNvOfVisual *self)
{
    self->gpu_id = DEFAULT_GPU_ID;
    self->cache = cache_new();
    gst_video_info_init(&self->in_info);
    gst_video_info_init(&self->out_info);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvofvisual_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvofvisual", GST_RANK_PRIMARY, GST_TYPE_NVOFVISUAL);
}
