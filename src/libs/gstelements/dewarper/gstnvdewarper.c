/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdewarper — clean-room GstBaseTransform matching DS 9.1 property names.
 * HIP bilinear remap when the input NvBufSurface is CUDA_DEVICE; CPU
 * bilinear otherwise. Frozen nvdsmeta.h has no NVDS_DEWARPER user-meta
 * type; surface info is attached as Gst NvDsMeta NVDS_DEWARPER_GST_META
 * (gstnvdsmeta.h) carrying NvDewarperSurfaceMeta.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdewarper.h"
#include "dewarper_cfg.h"
#include "dewarper_hip.h"
#include "dewarper_remap.h"

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_dewarper_meta.h"

#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_GPU_ID 0
#define DEFAULT_SOURCE_ID 0
#define DEFAULT_NUM_OUTPUT_BUFFERS 4
#define DEFAULT_NUM_BATCH_BUFFERS 4
#define DEFAULT_NVBUF_MEMORY_TYPE 0
#define DEFAULT_INTERPOLATION 6
#define DEWARPER_LIB_VERSION "0.1.0"

#define FORMATS "RGBA"

struct _GstNvDewarper {
    GstBaseTransform parent;
    gboolean silent;
    guint gpu_id;
    guint source_id;
    guint num_output_buffers;
    guint num_batch_buffers;
    gint nvbuf_memory_type;
    gint interpolation_method;
    gchar *config_file;
    gboolean config_error;
    DewarpConfig cfg;
    GstVideoInfo in_info;
    GstVideoInfo out_info;
};

enum {
    PROP_0,
    PROP_SILENT,
    PROP_GPU_DEVICE_ID,
    PROP_SOURCE_ID,
    PROP_NUM_OUTPUT_BUFFERS,
    PROP_NUM_BATCH_BUFFERS,
    PROP_DEWARP_CONFIG_FILE,
    PROP_DEWARP_LIB_VERSION,
    PROP_NVBUF_MEMORY_TYPE,
    PROP_INTERPOLATION_METHOD
};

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

G_DEFINE_TYPE(GstNvDewarper, gst_nvdewarper, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvdewarper_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvdewarper_debug);

static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void nvbuf_qdata_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static NvBufSurface *peek_surface(GstBuffer *buf)
{
    NvBufSurface *s;
    if (!buf)
        return NULL;
    s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    if (s)
        return s;
    if (gst_buffer_n_memory(buf) != 1)
        return NULL;
    {
        GstMemory *mem = gst_buffer_peek_memory(buf, 0);
        gsize sz = mem ? gst_memory_get_sizes(mem, NULL, NULL) : 0;
        GstMapInfo map = GST_MAP_INFO_INIT;
        if (sz != sizeof(NvBufSurface))
            return NULL;
        if (!gst_buffer_map(buf, &map, GST_MAP_READ))
            return NULL;
        s = (map.size == sizeof(NvBufSurface)) ? (NvBufSurface *)map.data : NULL;
        gst_buffer_unmap(buf, &map);
    }
    return s;
}

static void attach_surface(GstBuffer *buf, NvBufSurface *surf)
{
    if (!buf)
        return;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark(), surf,
                              surf ? nvbuf_qdata_free : NULL);
}

static GType nvbuf_memory_type_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "Default memory (cuda-device on dGPU)", "nvbuf-mem-default"},
        {1, "Pinned/Host CUDA memory", "nvbuf-mem-cuda-pinned"},
        {2, "Device CUDA memory", "nvbuf-mem-cuda-device"},
        {3, "Unified CUDA memory", "nvbuf-mem-cuda-unified"},
        {4, "Surface array memory (Jetson)", "nvbuf-mem-surface-array"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvDewarperBufMemoryType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType interpolation_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Nearest", "nearest"}, {1, "Bilinear", "bilinear"},
                                        {2, "Algo-1", "algo1"},    {3, "Algo-2", "algo2"},
                                        {4, "Algo-3", "algo3"},    {5, "Algo-4", "algo4"},
                                        {6, "Default", "default"}, {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvDewarperInterpolationMethod", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static gpointer dewarper_meta_copy_func(gpointer data, gpointer user_data)
{
    NvDewarperSurfaceMeta *src = (NvDewarperSurfaceMeta *)data;
    NvDewarperSurfaceMeta *dst;
    (void)user_data;
    if (!src)
        return NULL;
    dst = g_malloc0(sizeof(*dst));
    memcpy(dst, src, sizeof(*dst));
    return dst;
}

static void dewarper_meta_release_func(gpointer data, gpointer user_data)
{
    (void)user_data;
    g_free(data);
}

static gpointer dewarper_gst_to_nvds_meta_transform_func(gpointer data, gpointer user_data)
{
    NvDsUserMeta *user_meta = (NvDsUserMeta *)data;
    (void)user_data;
    if (!user_meta)
        return NULL;
    return dewarper_meta_copy_func(user_meta->user_meta_data, NULL);
}

static void dewarper_gst_nvds_meta_release_func(gpointer data, gpointer user_data)
{
    NvDsUserMeta *user_meta = (NvDsUserMeta *)data;
    (void)user_data;
    if (!user_meta)
        return;
    dewarper_meta_release_func(user_meta->user_meta_data, NULL);
    user_meta->user_meta_data = NULL;
}

static void remove_inherited_dewarp_meta(GstBuffer *buf)
{
    GstMeta *meta;
    gpointer state;

    /* GstBaseTransform copies input GstMeta before transform(). A prior
     * dewarper pass describes its own views, not this output buffer's views. */
    do {
        state = NULL;
        meta = NULL;
        while ((meta = gst_buffer_iterate_meta(buf, &state))) {
            if (meta->info->api == NVDS_META_API_TYPE &&
                ((NvDsMeta *)meta)->meta_type == NVDS_DEWARPER_GST_META)
                break;
        }
    } while (meta && gst_buffer_remove_meta(buf, meta));
}

static void attach_dewarp_meta(GstBuffer *buf, GstNvDewarper *self, guint n_filled,
                               const DewarpSurface *surfaces)
{
    NvDewarperSurfaceMeta *sm;
    NvDsMeta *meta;
    guint i;
    if (!buf)
        return;
    remove_inherited_dewarp_meta(buf);
    sm = g_malloc0(sizeof(*sm));
    sm->source_id = self->source_id;
    sm->num_filled_surfaces = n_filled;
    for (i = 0; i < n_filled && i < MAX_DEWARPED_VIEWS; i++) {
        sm->type[i] = surfaces[i].projection_type;
        sm->index[i] = surfaces[i].surface_index;
    }
    meta = gst_buffer_add_nvds_meta(buf, sm, NULL, dewarper_meta_copy_func,
                                    dewarper_meta_release_func);
    if (!meta) {
        g_free(sm);
        return;
    }
    meta->meta_type = NVDS_DEWARPER_GST_META;
    meta->gst_to_nvds_meta_transform_func = dewarper_gst_to_nvds_meta_transform_func;
    meta->gst_to_nvds_meta_release_func = dewarper_gst_nvds_meta_release_func;
}

static NvBufSurface *create_surface(guint w, guint h, guint batch, NvBufSurfaceMemType mem)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mem;
    if (NvBufSurfaceCreate(&s, batch ? batch : 1, &p) != 0)
        return NULL;
    s->numFilled = batch ? batch : 1;
    return s;
}

static gboolean copy_slot_to_frame(NvBufSurface *s, guint idx, GstVideoFrame *f)
{
    NvBufSurfaceParams *sp;
    guint8 *src, *dst;
    gint y, rows, cols, spitch, dpitch;
    if (!s || !f || idx >= s->batchSize)
        return FALSE;
    NvBufSurfaceSyncForCpu(s, (int)idx, -1);
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_READ) != 0)
        return FALSE;
    sp = &s->surfaceList[idx];
    src = (guint8 *)sp->mappedAddr.addr[0];
    dst = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    if (!src || !dst) {
        NvBufSurfaceUnMap(s, (int)idx, -1);
        return FALSE;
    }
    spitch = (gint)sp->planeParams.pitch[0];
    dpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    rows = (gint)sp->height;
    if (rows > (gint)GST_VIDEO_FRAME_HEIGHT(f))
        rows = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    cols = (gint)sp->width * 4;
    if (cols > dpitch)
        cols = dpitch;
    for (y = 0; y < rows; y++)
        memcpy(dst + y * dpitch, src + y * spitch, (size_t)cols);
    NvBufSurfaceUnMap(s, (int)idx, -1);
    return TRUE;
}

static gboolean copy_frame_to_slot(GstVideoFrame *f, NvBufSurface *s, guint idx)
{
    NvBufSurfaceParams *sp;
    guint8 *src, *dst;
    gint y, rows, cols, spitch, dpitch;
    if (!s || !f || idx >= s->batchSize)
        return FALSE;
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return FALSE;
    sp = &s->surfaceList[idx];
    dst = (guint8 *)sp->mappedAddr.addr[0];
    src = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    if (!src || !dst) {
        NvBufSurfaceUnMap(s, (int)idx, -1);
        return FALSE;
    }
    dpitch = (gint)sp->planeParams.pitch[0];
    spitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    rows = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    if (rows > (gint)sp->height)
        rows = (gint)sp->height;
    cols = (gint)GST_VIDEO_FRAME_WIDTH(f) * 4;
    if (cols > dpitch)
        cols = dpitch;
    for (y = 0; y < rows; y++)
        memcpy(dst + y * dpitch, src + y * spitch, (size_t)cols);
    NvBufSurfaceUnMap(s, (int)idx, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        NvBufSurfaceSyncForDevice(s, (int)idx, -1);
    return TRUE;
}

static DewarpSurface default_identity_surface(int w, int h)
{
    DewarpSurface s;
    memset(&s, 0, sizeof(s));
    s.projection_type = NVDS_META_SURFACE_PERSPECTIVE_PERSPECTIVE;
    s.width = (guint)(w > 0 ? w : 1);
    s.height = (guint)(h > 0 ? h : 1);
    s.valid = TRUE;
    g_strlcpy(s.rot_axes, "YXZ", sizeof(s.rot_axes));
    return s;
}

static guint collect_surfaces(GstNvDewarper *self, int in_w, int in_h, DewarpSurface *out)
{
    guint n = self->cfg.n_surfaces;
    guint cap = self->num_batch_buffers ? self->num_batch_buffers : 1;
    guint i;
    if (cap > DEWARP_MAX_SURFACES)
        cap = DEWARP_MAX_SURFACES;
    if (n == 0) {
        out[0] = default_identity_surface(in_w, in_h);
        return 1;
    }
    if (n > cap)
        n = cap;
    for (i = 0; i < n; i++)
        out[i] = self->cfg.surfaces[i];
    return n;
}

static gboolean host_remap_one(const guint8 *src, int sw, int sh, int spitch, guint8 *dst, int dw,
                               int dh, int dpitch, const DewarpSurface *surf)
{
    DewarpJob job;
    int tw = surf->width ? (int)surf->width : dw;
    int th = surf->height ? (int)surf->height : dh;
    guint8 *tmp = NULL;
    gboolean ok;
    if (!gst_nv_dewarper_fill_job(surf, sw, sh, tw, th, &job))
        return FALSE;
    job.src_pitch = spitch;
    job.dst_pitch = (tw == dw && th == dh) ? dpitch : tw * 4;
    if (tw == dw && th == dh) {
        job.dst_pitch = dpitch;
        return gst_nv_dewarper_remap_plane(src, dst, &job);
    }
    tmp = g_malloc((gsize)job.dst_pitch * (gsize)th);
    if (!tmp)
        return FALSE;
    ok = gst_nv_dewarper_remap_plane(src, tmp, &job);
    if (ok)
        ok = gst_nv_dewarper_scale_plane(tmp, tw, th, job.dst_pitch, dst, dw, dh, dpitch,
                                         job.address_mode);
    g_free(tmp);
    return ok;
}

static gboolean hip_remap_one(NvBufSurface *src, guint src_idx, NvBufSurface *dst, guint dst_idx,
                              const DewarpSurface *surf)
{
    DewarpJob job;
    int sw = (int)src->surfaceList[src_idx].width;
    int sh = (int)src->surfaceList[src_idx].height;
    int dw = (int)dst->surfaceList[dst_idx].width;
    int dh = (int)dst->surfaceList[dst_idx].height;
    int tw = surf->width ? (int)surf->width : dw;
    int th = surf->height ? (int)surf->height : dh;
    if (!gst_nv_dewarper_fill_job(surf, sw, sh, tw, th, &job))
        return FALSE;
    if (tw == dw && th == dh)
        return gst_nv_dewarper_hip_remap(src, src_idx, dst, dst_idx, &job);
    {
        NvBufSurface *tmp = create_surface((guint)tw, (guint)th, 1, NVBUF_MEM_CUDA_DEVICE);
        gboolean ok;
        if (!tmp || tmp->memType != NVBUF_MEM_CUDA_DEVICE) {
            if (tmp)
                NvBufSurfaceDestroy(tmp);
            return FALSE;
        }
        ok = gst_nv_dewarper_hip_remap(src, src_idx, tmp, 0, &job);
        if (ok)
            ok = gst_nv_dewarper_hip_scale(tmp, 0, dst, dst_idx);
        NvBufSurfaceDestroy(tmp);
        return ok;
    }
}

static void gst_nvdewarper_set_property(GObject *obj, guint prop_id, const GValue *value,
                                        GParamSpec *pspec)
{
    GstNvDewarper *self = GST_NVDEWARPER(obj);
    switch (prop_id) {
        case PROP_SILENT:
            self->silent = g_value_get_boolean(value);
            break;
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_SOURCE_ID:
            self->source_id = g_value_get_uint(value);
            break;
        case PROP_NUM_OUTPUT_BUFFERS:
            self->num_output_buffers = g_value_get_uint(value);
            break;
        case PROP_NUM_BATCH_BUFFERS: {
            guint v = g_value_get_uint(value);
            if (v > DEWARP_MAX_SURFACES)
                v = DEWARP_MAX_SURFACES;
            self->num_batch_buffers = v;
            self->cfg.num_batch_buffers = v;
            break;
        }
        case PROP_NVBUF_MEMORY_TYPE:
            self->nvbuf_memory_type = g_value_get_enum(value);
            break;
        case PROP_INTERPOLATION_METHOD:
            self->interpolation_method = g_value_get_enum(value);
            break;
        case PROP_DEWARP_CONFIG_FILE: {
            const gchar *p = g_value_get_string(value);
            DewarpConfig parsed;
            g_free(self->config_file);
            self->config_file = g_strdup(p);
            self->config_error = FALSE;
            if (!self->config_file || !self->config_file[0]) {
                gst_nv_dewarper_cfg_init(&self->cfg);
                break;
            }
            if (!gst_nv_dewarper_cfg_parse(self->config_file, &parsed)) {
                /* Do not keep a previous config or fall through to perspective. */
                self->config_error = TRUE;
                gst_nv_dewarper_cfg_init(&self->cfg);
                GST_ERROR_OBJECT(self, "rejected dewarper config %s", self->config_file);
                break;
            }
            self->cfg = parsed;
            self->num_batch_buffers = self->cfg.num_batch_buffers;
            if (GST_IS_BASE_TRANSFORM(obj))
                gst_base_transform_reconfigure_src(GST_BASE_TRANSFORM(obj));
            break;
        }
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvdewarper_get_property(GObject *obj, guint prop_id, GValue *value,
                                        GParamSpec *pspec)
{
    GstNvDewarper *self = GST_NVDEWARPER(obj);
    switch (prop_id) {
        case PROP_SILENT:
            g_value_set_boolean(value, self->silent);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_SOURCE_ID:
            g_value_set_uint(value, self->source_id);
            break;
        case PROP_NUM_OUTPUT_BUFFERS:
            g_value_set_uint(value, self->num_output_buffers);
            break;
        case PROP_NUM_BATCH_BUFFERS:
            g_value_set_uint(value, self->num_batch_buffers);
            break;
        case PROP_DEWARP_CONFIG_FILE:
            g_value_set_string(value, self->config_file);
            break;
        case PROP_DEWARP_LIB_VERSION:
            g_value_set_static_string(value, DEWARPER_LIB_VERSION);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            g_value_set_enum(value, self->nvbuf_memory_type);
            break;
        case PROP_INTERPOLATION_METHOD:
            g_value_set_enum(value, self->interpolation_method);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvdewarper_finalize(GObject *obj)
{
    GstNvDewarper *self = GST_NVDEWARPER(obj);
    g_free(self->config_file);
    self->config_file = NULL;
    G_OBJECT_CLASS(gst_nvdewarper_parent_class)->finalize(obj);
}

static gboolean gst_nvdewarper_set_caps(GstBaseTransform *base, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvDewarper *self = GST_NVDEWARPER(base);
    if (!gst_video_info_from_caps(&self->in_info, incaps))
        return FALSE;
    if (!gst_video_info_from_caps(&self->out_info, outcaps))
        return FALSE;
    gst_base_transform_set_in_place(base, FALSE);
    gst_base_transform_set_passthrough(base, FALSE);
    return TRUE;
}

static gboolean gst_nvdewarper_get_unit_size(GstBaseTransform *base, GstCaps *caps, gsize *size)
{
    GstVideoInfo info;
    (void)base;
    if (!caps || !size || !gst_video_info_from_caps(&info, caps))
        return FALSE;
    *size = GST_VIDEO_INFO_SIZE(&info);
    return TRUE;
}

static GstCaps *gst_nvdewarper_transform_caps(GstBaseTransform *base, GstPadDirection direction,
                                              GstCaps *caps, GstCaps *filter)
{
    GstNvDewarper *self = GST_NVDEWARPER(base);
    GstCaps *ret;
    guint i, n;
    gint ow = (gint)self->cfg.output_width;
    gint oh = (gint)self->cfg.output_height;
    if (!caps)
        return NULL;
    if (ow < 1)
        ow = 960;
    if (oh < 1)
        oh = 752;
    ret = gst_caps_copy(caps);
    n = gst_caps_get_size(ret);
    for (i = 0; i < n; i++) {
        GstStructure *s = gst_caps_get_structure(ret, i);
        gst_structure_set_name(s, "video/x-raw");
        gst_structure_set(s, "format", G_TYPE_STRING, "RGBA", NULL);
        if (direction == GST_PAD_SINK)
            gst_structure_set(s, "width", G_TYPE_INT, ow, "height", G_TYPE_INT, oh, NULL);
        else
            gst_structure_set(s, "width", GST_TYPE_INT_RANGE, 1, G_MAXINT, "height",
                              GST_TYPE_INT_RANGE, 1, G_MAXINT, NULL);
    }
    if (filter) {
        GstCaps *f = gst_caps_intersect(ret, filter);
        gst_caps_unref(ret);
        ret = f;
    }
    return ret;
}

static GstFlowReturn gst_nvdewarper_transform(GstBaseTransform *base, GstBuffer *inbuf,
                                              GstBuffer *outbuf)
{
    GstNvDewarper *self = GST_NVDEWARPER(base);
    GstVideoFrame in_f, out_f;
    gboolean in_mapped = FALSE, out_mapped = FALSE;
    NvBufSurface *in_s = peek_surface(inbuf);
    NvBufSurface *out_s = NULL;
    DewarpSurface surfaces[DEWARP_MAX_SURFACES];
    guint n, i, filled = 1;
    gint in_w, in_h, out_w, out_h;
    gboolean hip_ok = FALSE;

    if (self->config_error) {
        GST_ERROR_OBJECT(self, "nvdewarper rejected invalid configuration");
        return GST_FLOW_ERROR;
    }

    if (!gst_video_frame_map(&out_f, &self->out_info, outbuf, GST_MAP_WRITE))
        return GST_FLOW_ERROR;
    out_mapped = TRUE;
    in_w = (gint)GST_VIDEO_INFO_WIDTH(&self->in_info);
    in_h = (gint)GST_VIDEO_INFO_HEIGHT(&self->in_info);
    out_w = (gint)GST_VIDEO_FRAME_WIDTH(&out_f);
    out_h = (gint)GST_VIDEO_FRAME_HEIGHT(&out_f);
    n = collect_surfaces(self, in_w, in_h, surfaces);

    if (in_s && in_s->memType == NVBUF_MEM_CUDA_DEVICE && gst_nv_dewarper_hip_available() &&
        gst_nv_dewarper_hip_bind(self->gpu_id)) {
        NvBufSurfaceMemType mt = NVBUF_MEM_CUDA_DEVICE;
        out_s = create_surface((guint)out_w, (guint)out_h, n, mt);
        if (out_s && out_s->memType == NVBUF_MEM_CUDA_DEVICE) {
            hip_ok = TRUE;
            for (i = 0; i < n; i++) {
                if (!hip_remap_one(in_s, 0, out_s, i, &surfaces[i])) {
                    hip_ok = FALSE;
                    break;
                }
            }
            if (hip_ok)
                hip_ok = copy_slot_to_frame(out_s, 0, &out_f);
            if (hip_ok)
                filled = n;
        }
        if (!hip_ok && out_s) {
            NvBufSurfaceDestroy(out_s);
            out_s = NULL;
        }
    }

    if (!hip_ok) {
        const guint8 *srcp = NULL;
        int spitch = 0, sw = in_w, sh = in_h;
        guint8 *dstp = GST_VIDEO_FRAME_PLANE_DATA(&out_f, 0);
        int dpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&out_f, 0);
        if (in_s && in_s->surfaceList) {
            if (NvBufSurfaceMap(in_s, 0, -1, NVBUF_MAP_READ) != 0) {
                gst_video_frame_unmap(&out_f);
                return GST_FLOW_ERROR;
            }
            srcp = (guint8 *)in_s->surfaceList[0].mappedAddr.addr[0];
            spitch = (int)in_s->surfaceList[0].planeParams.pitch[0];
            sw = (int)in_s->surfaceList[0].width;
            sh = (int)in_s->surfaceList[0].height;
        }
        else {
            if (!gst_video_frame_map(&in_f, &self->in_info, inbuf, GST_MAP_READ)) {
                gst_video_frame_unmap(&out_f);
                return GST_FLOW_ERROR;
            }
            in_mapped = TRUE;
            srcp = GST_VIDEO_FRAME_PLANE_DATA(&in_f, 0);
            spitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&in_f, 0);
            sw = (int)GST_VIDEO_FRAME_WIDTH(&in_f);
            sh = (int)GST_VIDEO_FRAME_HEIGHT(&in_f);
        }
        if (!srcp || !dstp) {
            if (in_s)
                NvBufSurfaceUnMap(in_s, 0, -1);
            if (in_mapped)
                gst_video_frame_unmap(&in_f);
            gst_video_frame_unmap(&out_f);
            return GST_FLOW_ERROR;
        }
        if (!host_remap_one(srcp, sw, sh, spitch, dstp, out_w, out_h, dpitch, &surfaces[0])) {
            if (in_s)
                NvBufSurfaceUnMap(in_s, 0, -1);
            if (in_mapped)
                gst_video_frame_unmap(&in_f);
            gst_video_frame_unmap(&out_f);
            return GST_FLOW_ERROR;
        }
        out_s = create_surface((guint)out_w, (guint)out_h, n, NVBUF_MEM_SYSTEM);
        if (out_s && !copy_frame_to_slot(&out_f, out_s, 0)) {
            NvBufSurfaceDestroy(out_s);
            out_s = NULL;
        }
        if (out_s) {
            for (i = 1; i < n; i++) {
                NvBufSurfaceParams *sp;
                guint8 *slot;
                gboolean ok;
                if (NvBufSurfaceMap(out_s, (int)i, -1, NVBUF_MAP_WRITE) != 0)
                    break;
                sp = &out_s->surfaceList[i];
                slot = (guint8 *)sp->mappedAddr.addr[0];
                ok = slot &&
                     host_remap_one(srcp, sw, sh, spitch, slot, (int)sp->width, (int)sp->height,
                                    (int)sp->planeParams.pitch[0], &surfaces[i]);
                NvBufSurfaceUnMap(out_s, (int)i, -1);
                if (!ok)
                    break;
                filled++;
            }
            /* The attached batch and metadata describe completed output slots only. */
            out_s->numFilled = filled;
        }
        if (in_s)
            NvBufSurfaceUnMap(in_s, 0, -1);
        if (in_mapped)
            gst_video_frame_unmap(&in_f);
    }

    if (out_mapped)
        gst_video_frame_unmap(&out_f);
    if (out_s)
        attach_surface(outbuf, out_s);
    attach_dewarp_meta(outbuf, self, filled, surfaces);
    return GST_FLOW_OK;
}

static void gst_nvdewarper_class_init(GstNvDewarperClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvdewarper_debug, "nvdewarper", 0, "nvdewarper");

    gobject_class->set_property = gst_nvdewarper_set_property;
    gobject_class->get_property = gst_nvdewarper_get_property;
    gobject_class->finalize = gst_nvdewarper_finalize;

    g_object_class_install_property(
        gobject_class, PROP_SILENT,
        g_param_spec_boolean("silent", "Silent", "Produce verbose output ?", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint("gpu-id", "gpu-id", "GPU device ID", 0, G_MAXUINT, DEFAULT_GPU_ID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_SOURCE_ID,
        g_param_spec_uint("source-id", "source-id", "Source / camera ID", 0, G_MAXUINT,
                          DEFAULT_SOURCE_ID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_NUM_OUTPUT_BUFFERS,
        g_param_spec_uint("num-output-buffers", "num-output-buffers", "Number of output buffers", 0,
                          G_MAXUINT, DEFAULT_NUM_OUTPUT_BUFFERS,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_NUM_BATCH_BUFFERS,
        g_param_spec_uint("num-batch-buffers", "num-batch-buffers",
                          "Number of dewarped surfaces per output buffer", 0, DEWARP_MAX_SURFACES,
                          DEFAULT_NUM_BATCH_BUFFERS,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_DEWARP_CONFIG_FILE,
        g_param_spec_string("config-file", "config-file", "Dewarper configuration file", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DEWARP_LIB_VERSION,
        g_param_spec_string("dewarper-lib-version", "dewarper-lib-version",
                            "Dewarper library version", DEWARPER_LIB_VERSION,
                            G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_NVBUF_MEMORY_TYPE,
        g_param_spec_enum("nvbuf-memory-type", "nvbuf-memory-type",
                          "Type of NvBufSurface allocated", nvbuf_memory_type_get_type(),
                          DEFAULT_NVBUF_MEMORY_TYPE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INTERPOLATION_METHOD,
        g_param_spec_enum("interpolation-method", "interpolation-method", "Interpolation method",
                          interpolation_get_type(), DEFAULT_INTERPOLATION,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_set_static_metadata(element_class, "nvdewarper", "Filter/Video",
                                          "DeepStream-compatible fisheye/perspective dewarper",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    trans->set_caps = GST_DEBUG_FUNCPTR(gst_nvdewarper_set_caps);
    trans->transform_caps = GST_DEBUG_FUNCPTR(gst_nvdewarper_transform_caps);
    trans->transform = GST_DEBUG_FUNCPTR(gst_nvdewarper_transform);
    trans->get_unit_size = GST_DEBUG_FUNCPTR(gst_nvdewarper_get_unit_size);
    trans->passthrough_on_same_caps = FALSE;
}

static void gst_nvdewarper_init(GstNvDewarper *self)
{
    self->silent = FALSE;
    self->gpu_id = DEFAULT_GPU_ID;
    self->source_id = DEFAULT_SOURCE_ID;
    self->num_output_buffers = DEFAULT_NUM_OUTPUT_BUFFERS;
    self->num_batch_buffers = DEFAULT_NUM_BATCH_BUFFERS;
    self->nvbuf_memory_type = DEFAULT_NVBUF_MEMORY_TYPE;
    self->interpolation_method = DEFAULT_INTERPOLATION;
    self->config_file = NULL;
    self->config_error = FALSE;
    gst_nv_dewarper_cfg_init(&self->cfg);
    gst_video_info_init(&self->in_info);
    gst_video_info_init(&self->out_info);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvdewarper_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdewarper", GST_RANK_NONE, GST_TYPE_NVDEWARPER);
}
