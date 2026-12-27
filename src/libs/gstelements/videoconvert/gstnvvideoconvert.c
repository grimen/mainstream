/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvvideoconvert — clean-room GstBaseTransform matching the DS 9.1
 * gst-nvvideoconvert contract (DESIGN.md §5). Host convert path always;
 * VA VPP/HIP is a later acceleration of the same ops (not required for
 * property/caps parity).
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvvideoconvert.h"
#include "convert.h"
#include "../../surface/nvbufsurface_priv.h"

#include <string.h>
#include <unistd.h>
#include <gst/allocators/gstdmabuf.h>
#if GST_CHECK_VERSION(1, 24, 0)
#include <gst/video/video-info-dma.h>
#endif

struct _GstNvVideoConvert {
    GstBaseTransform parent;
    gint nvbuf_memory_type;
    gchar *src_crop;
    gchar *dest_crop;
    GstNvCrop src_crop_parsed;
    GstNvCrop dest_crop_parsed;
    gint interpolation_method;
    gint compute_hw;
    guint gpu_id;
    guint output_buffers;
    gboolean bl_output;
    gint flip_method;
    gboolean allow_odd_crop;
    gboolean contiguous_buffers;
    gboolean disable_passthrough;
    gint copy_hw;
    GstVideoInfo in_info;
    GstVideoInfo out_info;
    gboolean caps_match;
    gboolean out_device_caps;
    gboolean out_dmabuf_caps;
    gboolean out_nvmm_caps;
    gboolean in_nvmm_caps;
    gboolean in_va_caps;
    gboolean in_dmabuf_caps;
    gboolean in_dmabuf_linear;
    GstNvHipScratch *hip_scratch;
    GstNvConvertVaCache *va_cache;
    /* Serializes this instance's VA import, HIP conversion and import release.
     * Everything it guards (va_cache, hip_scratch) belongs to this instance.
     * The decoder already issues VA calls on the same display from its own
     * thread outside any lock of ours, so a process-wide lock never serialized
     * the display; it only made independent converters wait on each other. */
    GMutex va_hip_lock;
    /* Diagnostic: MAINSTREAM_CONVERT_VA_READY=0, read once when the element is
     * created, keeps generic input synchronization for private VA imports. */
    gboolean va_ready_enabled;
    /* Diagnostic: MAINSTREAM_CONVERT_VA_TARGET=0, read once when the element
     * is created, keeps the private linear copy plus HIP copy for VA input. */
    gboolean va_target_enabled;
    NvBufSurface *output_surfaces[8];
    guint output_surface_count;
    /* Set by a failed device allocation so the transform reports a resource
     * error rather than a stream error. Streaming thread only. */
    gboolean alloc_failed;
};

static guint64 g_va_direct_imports;
static guint64 g_va_host_bridges;

guint64 gst_nv_convert_va_direct_import_count(void)
{
    return __atomic_load_n(&g_va_direct_imports, __ATOMIC_RELAXED);
}

guint64 gst_nv_convert_va_host_bridge_count(void)
{
    return __atomic_load_n(&g_va_host_bridges, __ATOMIC_RELAXED);
}

enum {
    PROP_0,
    PROP_NVBUF_MEMORY_TYPE,
    PROP_SRC_CROP,
    PROP_DEST_CROP,
    PROP_INTERPOLATION_METHOD,
    PROP_COMPUTE_HW,
    PROP_GPU_ID,
    PROP_OUTPUT_BUFFERS,
    PROP_BL_OUTPUT,
    PROP_FLIP_METHOD,
    PROP_ALLOW_ODD_CROP,
    PROP_CONTIGUOUS_BUFFERS,
    PROP_DISABLE_PASSTHROUGH,
    PROP_COPY_HW
};

#define DEFAULT_NVBUF_MEMORY_TYPE 0
#define DEFAULT_INTERPOLATION 6
#define DEFAULT_COMPUTE_HW 0
#define DEFAULT_GPU_ID 0
#define DEFAULT_OUTPUT_BUFFERS 4
#define DEFAULT_FLIP 0
#define DEFAULT_ALLOW_ODD TRUE
#define DEFAULT_CONTIGUOUS FALSE
#define DEFAULT_DISABLE_PASSTHROUGH FALSE
#define DEFAULT_COPY_HW 1

#define FORMATS "NV12, I420, RGBA, BGRx, RGB, BGR, GRAY8, UYVY"

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:VAMemory), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:DMABuf), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:DMABuf), format=(string)DMA_DRM, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:DMABuf), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

G_DEFINE_TYPE(GstNvVideoConvert, gst_nvvideoconvert, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvvideoconvert_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvvideoconvert_debug);

static void gst_nvvideoconvert_update_passthrough(GstNvVideoConvert *self)
{
    GstBaseTransform *base = GST_BASE_TRANSFORM(self);
    gboolean identity = self->caps_match && !self->src_crop_parsed.set &&
                        !self->dest_crop_parsed.set && self->flip_method == 0;
    gst_base_transform_set_passthrough(base, !self->disable_passthrough && identity);
    gst_base_transform_set_in_place(base, identity);
}

static void gst_nvvideoconvert_set_property(GObject *obj, guint prop_id, const GValue *value,
                                            GParamSpec *pspec)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(obj);
    switch (prop_id) {
        case PROP_NVBUF_MEMORY_TYPE:
            self->nvbuf_memory_type = g_value_get_enum(value);
            break;
        case PROP_SRC_CROP: {
            const gchar *s = g_value_get_string(value);
            GstNvCrop c;
            if (!gst_nv_parse_crop(s, &c)) {
                G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
                break;
            }
            g_free(self->src_crop);
            self->src_crop = g_strdup(s ? s : "");
            self->src_crop_parsed = c;
            break;
        }
        case PROP_DEST_CROP: {
            const gchar *s = g_value_get_string(value);
            GstNvCrop c;
            if (!gst_nv_parse_crop(s, &c)) {
                G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
                break;
            }
            g_free(self->dest_crop);
            self->dest_crop = g_strdup(s ? s : "");
            self->dest_crop_parsed = c;
            break;
        }
        case PROP_INTERPOLATION_METHOD:
            self->interpolation_method = g_value_get_enum(value);
            break;
        case PROP_COMPUTE_HW:
            self->compute_hw = g_value_get_enum(value);
            break;
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_OUTPUT_BUFFERS:
            self->output_buffers = g_value_get_uint(value);
            break;
        case PROP_BL_OUTPUT:
            self->bl_output = g_value_get_boolean(value); /* no-op on dGPU */
            break;
        case PROP_FLIP_METHOD:
            self->flip_method = g_value_get_enum(value);
            break;
        case PROP_ALLOW_ODD_CROP:
            self->allow_odd_crop = g_value_get_boolean(value);
            break;
        case PROP_CONTIGUOUS_BUFFERS:
            self->contiguous_buffers = g_value_get_boolean(value);
            break;
        case PROP_DISABLE_PASSTHROUGH:
            self->disable_passthrough = g_value_get_boolean(value);
            break;
        case PROP_COPY_HW:
            self->copy_hw = g_value_get_enum(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
    if (prop_id == PROP_SRC_CROP || prop_id == PROP_DEST_CROP || prop_id == PROP_FLIP_METHOD ||
        prop_id == PROP_DISABLE_PASSTHROUGH)
        gst_nvvideoconvert_update_passthrough(self);
}

static void gst_nvvideoconvert_get_property(GObject *obj, guint prop_id, GValue *value,
                                            GParamSpec *pspec)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(obj);
    switch (prop_id) {
        case PROP_NVBUF_MEMORY_TYPE:
            g_value_set_enum(value, self->nvbuf_memory_type);
            break;
        case PROP_SRC_CROP:
            g_value_set_string(value, self->src_crop ? self->src_crop : "");
            break;
        case PROP_DEST_CROP:
            g_value_set_string(value, self->dest_crop ? self->dest_crop : "");
            break;
        case PROP_INTERPOLATION_METHOD:
            g_value_set_enum(value, self->interpolation_method);
            break;
        case PROP_COMPUTE_HW:
            g_value_set_enum(value, self->compute_hw);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_OUTPUT_BUFFERS:
            g_value_set_uint(value, self->output_buffers);
            break;
        case PROP_BL_OUTPUT:
            g_value_set_boolean(value, self->bl_output);
            break;
        case PROP_FLIP_METHOD:
            g_value_set_enum(value, self->flip_method);
            break;
        case PROP_ALLOW_ODD_CROP:
            g_value_set_boolean(value, self->allow_odd_crop);
            break;
        case PROP_CONTIGUOUS_BUFFERS:
            g_value_set_boolean(value, self->contiguous_buffers);
            break;
        case PROP_DISABLE_PASSTHROUGH:
            g_value_set_boolean(value, self->disable_passthrough);
            break;
        case PROP_COPY_HW:
            g_value_set_enum(value, self->copy_hw);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvvideoconvert_finalize(GObject *obj)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(obj);
    g_free(self->src_crop);
    g_free(self->dest_crop);
    gst_nv_hip_scratch_free(self->hip_scratch);
    self->hip_scratch = NULL;
    /* The cache holds only this instance's VA objects; no transform of this
     * instance can run during finalize. */
    gst_nv_convert_va_cache_free(self->va_cache);
    self->va_cache = NULL;
    for (guint i = 0; i < self->output_surface_count; i++)
        NvBufSurfaceDestroy(self->output_surfaces[i]);
    self->output_surface_count = 0;
    g_mutex_clear(&self->va_hip_lock);
    G_OBJECT_CLASS(gst_nvvideoconvert_parent_class)->finalize(obj);
}

static gboolean gst_nvvideoconvert_info_from_caps(GstVideoInfo *info, GstCaps *caps)
{
#if GST_CHECK_VERSION(1, 24, 0)
    if (gst_video_is_dma_drm_caps(caps)) {
        GstVideoInfoDmaDrm drm;
        gst_video_info_dma_drm_init(&drm);
        if (!gst_video_info_dma_drm_from_caps(&drm, caps))
            return FALSE;
        GstVideoFormat format = gst_video_dma_drm_fourcc_to_format(drm.drm_fourcc);
        switch (format) {
            case GST_VIDEO_FORMAT_NV12:
            case GST_VIDEO_FORMAT_I420:
            case GST_VIDEO_FORMAT_RGBA:
            case GST_VIDEO_FORMAT_BGRx:
            case GST_VIDEO_FORMAT_RGB:
            case GST_VIDEO_FORMAT_BGR:
            case GST_VIDEO_FORMAT_GRAY8:
            case GST_VIDEO_FORMAT_UYVY:
                break;
            default:
                return FALSE;
        }
        if (!gst_video_info_set_format(info, format, GST_VIDEO_INFO_WIDTH(&drm.vinfo),
                                       GST_VIDEO_INFO_HEIGHT(&drm.vinfo)))
            return FALSE;
        info->fps_n = drm.vinfo.fps_n;
        info->fps_d = drm.vinfo.fps_d;
        return TRUE;
    }
#endif
    return gst_video_info_from_caps(info, caps);
}

static gboolean gst_nvvideoconvert_set_caps(GstBaseTransform *base, GstCaps *incaps,
                                            GstCaps *outcaps)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(base);
    if (!gst_nvvideoconvert_info_from_caps(&self->in_info, incaps))
        return FALSE;
    if (!gst_nvvideoconvert_info_from_caps(&self->out_info, outcaps))
        return FALSE;
    self->caps_match = gst_caps_is_equal(incaps, outcaps);
    const GstCapsFeatures *in_features = gst_caps_get_features(incaps, 0);
    self->in_nvmm_caps = in_features && gst_caps_features_contains(in_features, "memory:NVMM");
    self->in_va_caps = in_features && gst_caps_features_contains(in_features, "memory:VAMemory");
    self->in_dmabuf_caps = in_features && gst_caps_features_contains(in_features, "memory:DMABuf");
    self->in_dmabuf_linear = TRUE;
#if GST_CHECK_VERSION(1, 24, 0)
    if (self->in_dmabuf_caps && gst_video_is_dma_drm_caps(incaps)) {
        GstVideoInfoDmaDrm drm;
        gst_video_info_dma_drm_init(&drm);
        /* The NvBufSurface importer supports linear planes only. */
        self->in_dmabuf_linear =
            gst_video_info_dma_drm_from_caps(&drm, incaps) && drm.drm_modifier == 0;
    }
#endif
    const GstCapsFeatures *features = gst_caps_get_features(outcaps, 0);
    self->out_device_caps = features && (gst_caps_features_contains(features, "memory:NVMM") ||
                                         gst_caps_features_contains(features, "memory:DMABuf"));
    self->out_dmabuf_caps = features && gst_caps_features_contains(features, "memory:DMABuf");
    self->out_nvmm_caps = features && gst_caps_features_contains(features, "memory:NVMM");
    /* Default in-place is TRUE; differing caps or active operations need a
     * distinct output buffer with the negotiated size. */
    gst_nvvideoconvert_update_passthrough(self);
    return TRUE;
}

static gboolean gst_nvvideoconvert_get_unit_size(GstBaseTransform *base, GstCaps *caps, gsize *size)
{
    GstVideoInfo info;
    (void)base;
    if (!caps || !size || !gst_nvvideoconvert_info_from_caps(&info, caps))
        return FALSE;
    *size = GST_VIDEO_INFO_SIZE(&info);
    return TRUE;
}

/* A VA surface can have padded planes, but each input buffer is one frame. */
static gboolean gst_nvvideoconvert_transform_size(GstBaseTransform *base, GstPadDirection direction,
                                                  GstCaps *caps, gsize size, GstCaps *othercaps,
                                                  gsize *othersize)
{
    GstVideoInfo info;
    (void)base;
    (void)direction;
    (void)caps;
    (void)size;
    if (!othercaps || !othersize || !gst_nvvideoconvert_info_from_caps(&info, othercaps))
        return FALSE;
    *othersize = GST_VIDEO_INFO_SIZE(&info);
    return TRUE;
}

static GstCaps *gst_nvvideoconvert_transform_caps(GstBaseTransform *base, GstPadDirection direction,
                                                  GstCaps *caps, GstCaps *filter)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(base);
    GstCaps *tmpl =
        gst_static_pad_template_get_caps(direction == GST_PAD_SRC ? &sink_tmpl : &src_tmpl);
    GstCaps *ret = gst_caps_copy(tmpl);
    gst_caps_unref(tmpl);
    /* Prefer unchanged dimensions (swapped for quarter-turns), then offer
     * the full size range so a downstream capsfilter can request scaling. */
    if (caps && !gst_caps_is_empty(caps) && !gst_caps_is_any(caps)) {
        GstCaps *out = gst_caps_new_empty();
        guint n = gst_caps_get_size(caps);
        for (guint i = 0; i < n; i++) {
            GstStructure *preferred = gst_structure_copy(gst_caps_get_structure(caps, i));
            GstStructure *scalable;
            gst_structure_set_name(preferred, "video/x-raw");
            gst_structure_remove_field(preferred, "format");
            gst_structure_remove_field(preferred, "drm-format");
            if (self->flip_method == 1 || self->flip_method == 3 || self->flip_method == 5 ||
                self->flip_method == 7) {
                gint w = 0, h = 0;
                if (gst_structure_get_int(preferred, "width", &w) &&
                    gst_structure_get_int(preferred, "height", &h))
                    gst_structure_set(preferred, "width", G_TYPE_INT, h, "height", G_TYPE_INT, w,
                                      NULL);
            }
            scalable = gst_structure_copy(preferred);
            gst_structure_remove_fields(scalable, "width", "height", NULL);
            /* Try the unchanged size across every output memory feature before
             * offering scaling across those same features. */
            for (guint pass = 0; pass < 2; pass++) {
                GstStructure *candidate = pass == 0 ? preferred : scalable;
                for (guint j = 0; j < gst_caps_get_size(ret); j++) {
                    /* CUDA-device output (nvbuf-memory-type 2) and explicit
                     * conversions list memory:NVMM before system memory so a
                     * tee that accepts both fixates the device surface.
                     * A video/x-raw capsfilter still selects system memory. */
                    gboolean prefer_nvmm =
                        direction == GST_PAD_SINK &&
                        (self->disable_passthrough || self->nvbuf_memory_type == 2);
                    guint k = prefer_nvmm && j < 2 ? 1 - j : j;
                    GstCaps *one = gst_caps_new_full(gst_structure_copy(candidate), NULL);
                    gst_caps_set_features(one, 0,
                                          gst_caps_features_copy(gst_caps_get_features(ret, k)));
                    GstCaps *inter = gst_caps_intersect(one, ret);
                    gst_caps_unref(one);
                    gst_caps_append(out, inter);
                }
            }
            gst_structure_free(preferred);
            gst_structure_free(scalable);
        }
        gst_caps_unref(ret);
        ret = out;
    }
    if (filter) {
        GstCaps *f;
        /* Keep the NVMM-first order built above. Zig-zag intersection can
         * put a system-memory structure ahead of the device one. */
        if (direction == GST_PAD_SINK && self->nvbuf_memory_type == 2)
            f = gst_caps_intersect_full(ret, filter, GST_CAPS_INTERSECT_FIRST);
        else
            f = gst_caps_intersect(ret, filter);
        gst_caps_unref(ret);
        ret = f;
    }
    return ret;
}

/* Output pool for memory:NVMM. DeepStream's contract for an NVMM buffer is
 * that its memory maps as the NvBufSurface, so a finished output buffer's
 * memory is replaced by that descriptor. The pool's own frame-sized memory,
 * which the host conversion paths stage pixels in, waits on the buffer and is
 * put back when the buffer returns. The buffer is then recycled, not
 * discarded as a buffer with changed memory would be, and it keeps its
 * surface (qdata) for the next frame. */
typedef struct {
    GstBufferPool parent;
} GstNvConvertOutputPool;

typedef struct {
    GstBufferPoolClass parent_class;
} GstNvConvertOutputPoolClass;

G_DEFINE_TYPE(GstNvConvertOutputPool, gst_nv_convert_output_pool, GST_TYPE_BUFFER_POOL);

static GQuark gst_nv_convert_pool_memory_quark(void)
{
    return g_quark_from_static_string("nvvideoconvert-pool-memory");
}

static void gst_nv_convert_output_pool_reset_buffer(GstBufferPool *pool, GstBuffer *buffer)
{
    GstMemory *memory = gst_mini_object_steal_qdata(GST_MINI_OBJECT_CAST(buffer),
                                                    gst_nv_convert_pool_memory_quark());
    if (memory) {
        /* Drops the descriptor memory and, with it, that memory's surface
         * reference; the surface itself stays with the buffer's qdata. */
        gst_buffer_remove_all_memory(buffer);
        gst_buffer_append_memory(buffer, memory);
        GST_BUFFER_FLAG_UNSET(buffer, GST_BUFFER_FLAG_TAG_MEMORY);
    }
    GST_BUFFER_POOL_CLASS(gst_nv_convert_output_pool_parent_class)->reset_buffer(pool, buffer);
}

static void gst_nv_convert_output_pool_class_init(GstNvConvertOutputPoolClass *klass)
{
    GST_BUFFER_POOL_CLASS(klass)->reset_buffer = gst_nv_convert_output_pool_reset_buffer;
}

static void gst_nv_convert_output_pool_init(GstNvConvertOutputPool *pool)
{
    (void)pool;
}

static void gst_nv_convert_surface_unref(gpointer surface)
{
    NvBufSurfaceDestroy((NvBufSurface *)surface);
}

static GQuark gst_nv_convert_descriptor_quark(void)
{
    return g_quark_from_static_string("nvvideoconvert-descriptor");
}

/* The surface a memory describes when it is an NvBufSurface descriptor. */
static NvBufSurface *gst_nv_convert_memory_surface(GstMemory *memory)
{
    GstMapInfo map;
    NvBufSurface *surface = NULL;
    if (gst_memory_get_sizes(memory, NULL, NULL) != sizeof(NvBufSurface) ||
        !gst_memory_map(memory, &map, GST_MAP_READ))
        return NULL;
    surface = (NvBufSurface *)map.data;
    gst_memory_unmap(memory, &map);
    return surface;
}

/* Makes the buffer's memory the descriptor of surface, as DeepStream NVMM
 * buffers are: gst_buffer_map yields the NvBufSurface. The memory holds its
 * own surface reference, so a shallow copy or a borrowed memory keeps the
 * surface alive, and its reference count keeps the surface from being reused
 * while anyone still holds it. */
static gboolean gst_nvvideoconvert_set_descriptor(GstBuffer *outbuf, NvBufSurface *surface)
{
    if (gst_buffer_n_memory(outbuf) == 1 &&
        gst_nv_convert_memory_surface(gst_buffer_peek_memory(outbuf, 0)) == surface)
        return TRUE;
    if (nvbuf_surface_ref_internal(surface) != 0)
        return FALSE;
    GstMemory *descriptor = gst_memory_new_wrapped(
        0, surface, sizeof(*surface), 0, sizeof(*surface), surface, gst_nv_convert_surface_unref);
    if (!descriptor) {
        NvBufSurfaceDestroy(surface);
        return FALSE;
    }
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(descriptor), gst_nv_convert_descriptor_quark(),
                              surface, NULL);
    GQuark quark = gst_nv_convert_pool_memory_quark();
    if (outbuf->pool &&
        G_TYPE_CHECK_INSTANCE_TYPE(outbuf->pool, gst_nv_convert_output_pool_get_type()) &&
        gst_buffer_n_memory(outbuf) == 1 &&
        !gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(outbuf), quark))
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(outbuf), quark,
                                  gst_buffer_get_memory(outbuf, 0),
                                  (GDestroyNotify)gst_memory_unref);
    gst_buffer_remove_all_memory(outbuf);
    gst_buffer_append_memory(outbuf, descriptor);
    return TRUE;
}

/* Device outputs carry their NvBufSurface as buffer qdata, so a recycled output
 * buffer brings its surface back and the transform reuses it instead of
 * allocating a new one per frame. When downstream offers no pool, offer ours.
 * DeepStream's nvvideoconvert allocates a fixed pool of output-buffers
 * (default 4). This pool grows with demand instead: a mux holds up to
 * batch-size + 1 frames per source, and a fixed four-buffer pool would block a
 * same-source batch until the push timeout. A downstream pool is kept. */
static gboolean gst_nvvideoconvert_decide_allocation(GstBaseTransform *base, GstQuery *query)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(base);
    GstBaseTransformClass *parent = GST_BASE_TRANSFORM_CLASS(gst_nvvideoconvert_parent_class);
    if (self->out_device_caps && !self->out_dmabuf_caps) {
        guint count = gst_query_get_n_allocation_pools(query);
        GstBufferPool *pool = NULL;
        if (count)
            gst_query_parse_nth_allocation_pool(query, 0, &pool, NULL, NULL, NULL);
        if (!pool) {
            GstCaps *caps = NULL;
            gst_query_parse_allocation(query, &caps, NULL);
            if (!caps)
                return FALSE;
            guint size = (guint)self->out_info.size;
            pool = gst_object_ref_sink(g_object_new(gst_nv_convert_output_pool_get_type(), NULL));
            GstStructure *config = gst_buffer_pool_get_config(pool);
            gst_buffer_pool_config_set_params(config, caps, size, 0, 0);
            if (!gst_buffer_pool_set_config(pool, config)) {
                gst_object_unref(pool);
                return FALSE;
            }
            if (count)
                gst_query_set_nth_allocation_pool(query, 0, pool, size, 0, 0);
            else
                gst_query_add_allocation_pool(query, pool, size, 0, 0);
        }
        gst_object_unref(pool);
    }
    return parent->decide_allocation(base, query);
}

static NvBufSurfaceColorFormat nv_fmt_from_gst(GstVideoFormat f)
{
    switch (f) {
        case GST_VIDEO_FORMAT_RGBA:
            return NVBUF_COLOR_FORMAT_RGBA;
        case GST_VIDEO_FORMAT_NV12:
            return NVBUF_COLOR_FORMAT_NV12;
        case GST_VIDEO_FORMAT_I420:
            return NVBUF_COLOR_FORMAT_YUV420;
        case GST_VIDEO_FORMAT_BGRx:
            return NVBUF_COLOR_FORMAT_BGRx;
        case GST_VIDEO_FORMAT_RGB:
            return NVBUF_COLOR_FORMAT_RGB;
        case GST_VIDEO_FORMAT_BGR:
            return NVBUF_COLOR_FORMAT_BGR;
        case GST_VIDEO_FORMAT_GRAY8:
            return NVBUF_COLOR_FORMAT_GRAY8;
        case GST_VIDEO_FORMAT_UYVY:
            return NVBUF_COLOR_FORMAT_UYVY;
        default:
            return NVBUF_COLOR_FORMAT_INVALID;
    }
}

static gboolean gst_nvvideoconvert_copy_surface_to_raw(NvBufSurface *surface, GstBuffer *outbuf,
                                                       const GstVideoInfo *out_info)
{
    if (!surface || surface->numFilled != 1 || NvBufSurfaceSyncForCpu(surface, 0, -1) != 0 ||
        NvBufSurfaceMap(surface, 0, -1, NVBUF_MAP_READ) != 0)
        return FALSE;
    GstVideoFrame frame;
    gboolean ok = gst_video_frame_map(&frame, out_info, outbuf, GST_MAP_WRITE);
    if (ok) {
        const NvBufSurfaceParams *sp = &surface->surfaceList[0];
        guint planes = (guint)GST_VIDEO_FRAME_N_PLANES(&frame);
        if (planes != sp->planeParams.num_planes)
            ok = FALSE;
        for (guint p = 0; ok && p < planes; p++) {
            const guint8 *src = sp->mappedAddr.addr[p];
            guint8 *dst = GST_VIDEO_FRAME_PLANE_DATA(&frame, p);
            gsize bytes = (gsize)sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
            gint src_stride = (gint)sp->planeParams.pitch[p];
            gint dst_stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, p);
            if (!src || !dst || src_stride < 0 || dst_stride < 0 || bytes > (gsize)src_stride ||
                bytes > (gsize)dst_stride ||
                sp->planeParams.height[p] > (guint)GST_VIDEO_FRAME_COMP_HEIGHT(&frame, p)) {
                ok = FALSE;
                break;
            }
            for (guint row = 0; row < sp->planeParams.height[p]; row++)
                memcpy(dst + (gsize)row * dst_stride, src + (gsize)row * src_stride, bytes);
        }
        gst_video_frame_unmap(&frame);
    }
    NvBufSurfaceUnMap(surface, 0, -1);
    return ok;
}

static gboolean gst_nvvideoconvert_copy_raw_to_surface(GstBuffer *outbuf,
                                                       const GstVideoInfo *out_info,
                                                       NvBufSurface *surface)
{
    GstVideoFrame frame;
    if (!gst_video_frame_map(&frame, out_info, outbuf, GST_MAP_READ))
        return FALSE;
    gboolean ok = NvBufSurfaceMap(surface, 0, -1, NVBUF_MAP_WRITE) == 0;
    if (ok) {
        NvBufSurfaceParams *sp = &surface->surfaceList[0];
        guint planes = (guint)GST_VIDEO_FRAME_N_PLANES(&frame);
        if (planes != sp->planeParams.num_planes)
            ok = FALSE;
        for (guint p = 0; ok && p < planes; p++) {
            const guint8 *src = GST_VIDEO_FRAME_PLANE_DATA(&frame, p);
            guint8 *dst = sp->mappedAddr.addr[p];
            gsize bytes = (gsize)sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
            gint src_stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, p);
            gint dst_stride = (gint)sp->planeParams.pitch[p];
            if (!src || !dst || src_stride < 0 || dst_stride < 0 || bytes > (gsize)src_stride ||
                bytes > (gsize)dst_stride ||
                sp->planeParams.height[p] > (guint)GST_VIDEO_FRAME_COMP_HEIGHT(&frame, p)) {
                ok = FALSE;
                break;
            }
            for (guint row = 0; row < sp->planeParams.height[p]; row++)
                memcpy(dst + (gsize)row * dst_stride, src + (gsize)row * src_stride, bytes);
        }
        if (NvBufSurfaceUnMap(surface, 0, -1) != 0)
            ok = FALSE;
        if (ok && NvBufSurfaceSyncForDevice(surface, 0, -1) != 0)
            ok = FALSE;
    }
    gst_video_frame_unmap(&frame);
    return ok;
}

static GstFlowReturn gst_nvvideoconvert_finish_device_output(GstNvVideoConvert *self,
                                                             GstBuffer *outbuf, NvBufSurface *out_s)
{
    if (self->out_dmabuf_caps) {
        NvBufSurfaceMapParams params;
        /* fd 0 marks a surface without a DMABuf, such as a host NVMM alias. */
        if (out_s->numFilled != 1 || NvBufSurfaceGetMapParams(out_s, 0, &params) != 0 ||
            params.fd == 0 || params.fd > G_MAXINT || params.totalSize == 0 ||
            params.num_planes > GST_VIDEO_MAX_PLANES) {
            NvBufSurfaceDestroy(out_s);
            return GST_FLOW_ERROR;
        }
        gsize offsets[GST_VIDEO_MAX_PLANES] = {0};
        gint strides[GST_VIDEO_MAX_PLANES] = {0};
        for (guint p = 0; p < params.num_planes; p++) {
            if (params.planes[p].pitch > G_MAXINT) {
                NvBufSurfaceDestroy(out_s);
                return GST_FLOW_ERROR;
            }
            offsets[p] = params.planes[p].offset;
            strides[p] = (gint)params.planes[p].pitch;
        }
        int fd = dup((int)params.fd);
        if (fd < 0) {
            NvBufSurfaceDestroy(out_s);
            return GST_FLOW_ERROR;
        }
        GstAllocator *allocator = gst_dmabuf_allocator_new();
        GstMemory *memory = gst_dmabuf_allocator_alloc(allocator, fd, params.totalSize);
        gst_object_unref(allocator);
        if (!memory) {
            close(fd);
            NvBufSurfaceDestroy(out_s);
            return GST_FLOW_ERROR;
        }
        GstVideoMeta *old_meta = gst_buffer_get_video_meta(outbuf);
        if (old_meta)
            gst_buffer_remove_meta(outbuf, (GstMeta *)old_meta);
        gst_buffer_remove_all_memory(outbuf);
        gst_buffer_append_memory(outbuf, memory);
        if (!gst_buffer_add_video_meta_full(
                outbuf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_INFO_FORMAT(&self->out_info),
                GST_VIDEO_INFO_WIDTH(&self->out_info), GST_VIDEO_INFO_HEIGHT(&self->out_info),
                params.num_planes, offsets, strides)) {
            NvBufSurfaceDestroy(out_s);
            return GST_FLOW_ERROR;
        }
        gst_nv_convert_attach_surface_memory(memory, out_s);
    }
    /* A device surface becomes the buffer's memory. The host-backed CPU alias
     * (MAINSTREAM_CPU_NVMM_ALIAS) keeps its pixels in the buffer memory. */
    else if (self->out_nvmm_caps && out_s->memType == NVBUF_MEM_CUDA_DEVICE &&
             !gst_nvvideoconvert_set_descriptor(outbuf, out_s)) {
        NvBufSurfaceDestroy(out_s);
        return GST_FLOW_ERROR;
    }
    gst_nv_convert_attach_surface(outbuf, out_s);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(outbuf),
                              g_quark_from_static_string("nvbufsurface-host-copy"), NULL, NULL);
    return GST_FLOW_OK;
}

static gboolean gst_nvvideoconvert_output_matches(GstNvVideoConvert *self,
                                                  const NvBufSurface *surface, guint batch,
                                                  const NvBufSurface *input)
{
    NvBufSurfaceColorFormat format = nv_fmt_from_gst(GST_VIDEO_INFO_FORMAT(&self->out_info));
    return surface && surface != input && surface->surfaceList && surface->batchSize >= batch &&
           surface->gpuId == self->gpu_id && surface->memType == NVBUF_MEM_CUDA_DEVICE &&
           surface->surfaceList[0].width == (guint)GST_VIDEO_INFO_WIDTH(&self->out_info) &&
           surface->surfaceList[0].height == (guint)GST_VIDEO_INFO_HEIGHT(&self->out_info) &&
           surface->surfaceList[0].colorFormat == format &&
           (!self->out_dmabuf_caps || surface->surfaceList[0].bufferDesc != 0);
}

static gboolean gst_nvvideoconvert_output_is_pooled(GstNvVideoConvert *self,
                                                    const NvBufSurface *surface)
{
    for (guint i = 0; i < self->output_surface_count; i++)
        if (self->output_surfaces[i] == surface)
            return TRUE;
    return FALSE;
}

/* The surface attached to a buffer as qdata, which holds its own reference. */
static NvBufSurface *gst_nvvideoconvert_attached_surface(GstBuffer *buf)
{
    return gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                     g_quark_from_static_string("nvbufsurface"));
}

/* The surface an output buffer already describes. A downstream pool may hand
 * out buffers whose memory is the NvBufSurface descriptor, as DeepStream NVMM
 * buffers are (gst-nvimage/gstnvimagedec.cpp maps its NVMM output buffer as an
 * NvBufSurface). Only memory:NVMM caps make the memory a descriptor: under raw
 * or memory:DMABuf caps a buffer of the same byte size holds pixels, so only an
 * attached surface counts there. The input side applies the same rule. */
static NvBufSurface *gst_nvvideoconvert_output_surface(GstNvVideoConvert *self, GstBuffer *outbuf)
{
    return self->out_nvmm_caps ? gst_nv_convert_peek_surface(outbuf)
                               : gst_nvvideoconvert_attached_surface(outbuf);
}

static NvBufSurface *gst_nvvideoconvert_reuse_device_output(GstNvVideoConvert *self,
                                                            GstBuffer *outbuf, guint batch,
                                                            const NvBufSurface *input)
{
    NvBufSurface *surface = gst_nvvideoconvert_output_surface(self, outbuf);
    if (gst_nvvideoconvert_output_matches(self, surface, batch, input)) {
        /* Downstream threads release their references concurrently; the count
         * is only ever accessed atomically (nvbufsurface_priv.h). */
        NvBufBatch *b = nvbuf_batch_from_pub(surface);
        unsigned int refs = b ? __atomic_load_n(&b->refs, __ATOMIC_ACQUIRE) : 0;
        unsigned int owned_refs = 1 + gst_nvvideoconvert_output_is_pooled(self, surface);
        if (self->out_nvmm_caps && gst_buffer_n_memory(outbuf) == 1) {
            GstMemory *memory = gst_buffer_peek_memory(outbuf, 0);
            /* GstMemory is lockable, so its writability alone does not
             * exclude another holder of the descriptor. */
            if (GST_MINI_OBJECT_REFCOUNT_VALUE(memory) == 1 &&
                gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(memory),
                                          gst_nv_convert_descriptor_quark()) == surface &&
                gst_memory_is_writable(memory))
                owned_refs++;
        }
        if (refs == owned_refs) {
            if (nvbuf_surface_ref_internal(surface) != 0)
                return NULL;
            surface->numFilled = batch;
            return surface;
        }
    }
    for (guint i = 0; i < self->output_surface_count; i++) {
        surface = self->output_surfaces[i];
        if (nvbuf_surface_unique_internal(surface) &&
            gst_nvvideoconvert_output_matches(self, surface, batch, input)) {
            if (nvbuf_surface_ref_internal(surface) != 0)
                return NULL;
            surface->numFilled = batch;
            return surface;
        }
    }
    return NULL;
}

static void gst_nvvideoconvert_register_device_output(GstNvVideoConvert *self,
                                                      NvBufSurface *surface)
{
    if (self->output_surface_count >= G_N_ELEMENTS(self->output_surfaces) ||
        gst_nvvideoconvert_output_is_pooled(self, surface))
        return;
    if (nvbuf_surface_ref_internal(surface) == 0)
        self->output_surfaces[self->output_surface_count++] = surface;
}

static GstFlowReturn gst_nvvideoconvert_upload_device_output(GstNvVideoConvert *self,
                                                             GstBuffer *outbuf)
{
    NvBufSurface *out_s = NULL;
    NvBufSurfaceCreateParams p = {0};
    p.gpuId = self->gpu_id;
    p.width = (uint32_t)GST_VIDEO_INFO_WIDTH(&self->out_info);
    p.height = (uint32_t)GST_VIDEO_INFO_HEIGHT(&self->out_info);
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = !self->out_dmabuf_caps;
    p.colorFormat = nv_fmt_from_gst(GST_VIDEO_INFO_FORMAT(&self->out_info));
    if (p.colorFormat == NVBUF_COLOR_FORMAT_INVALID)
        return GST_FLOW_ERROR;
    out_s = gst_nvvideoconvert_reuse_device_output(self, outbuf, 1, NULL);
    gboolean reused = out_s != NULL;
    /* Attaching an already attached surface is a no-op, so the reuse reference
     * is dropped below. A surface found in descriptor memory is attached by
     * finish_device_output, and that attachment keeps the reuse reference. */
    gboolean attached = reused && gst_nvvideoconvert_attached_surface(outbuf) == out_s;
    if (!out_s && NvBufSurfaceCreate(&out_s, 1, &p) != 0) {
        /* CPU CI can explicitly opt into a host-backed NVMM alias. Keep the
         * device allocation as the first choice when AMD hardware exists. */
        self->alloc_failed = TRUE;
        if (self->out_dmabuf_caps || g_strcmp0(g_getenv("MAINSTREAM_CPU_NVMM_ALIAS"), "1") != 0)
            return GST_FLOW_ERROR;
        p.memType = NVBUF_MEM_SYSTEM;
        if (NvBufSurfaceCreate(&out_s, 1, &p) != 0)
            return GST_FLOW_ERROR;
        self->alloc_failed = FALSE;
    }
    if (!gst_nvvideoconvert_copy_raw_to_surface(outbuf, &self->out_info, out_s)) {
        NvBufSurfaceDestroy(out_s);
        return GST_FLOW_ERROR;
    }
    out_s->numFilled = 1;
    GstFlowReturn flow = gst_nvvideoconvert_finish_device_output(self, outbuf, out_s);
    if (!reused && flow == GST_FLOW_OK && out_s->memType == NVBUF_MEM_CUDA_DEVICE)
        gst_nvvideoconvert_register_device_output(self, out_s);
    if (attached && flow == GST_FLOW_OK)
        NvBufSurfaceDestroy(out_s);
    return flow;
}

/* This instance's HIP scratch, allocating it again if creation failed. NULL
 * means none is available yet: the surface helpers then use their shared
 * scratch under its own lock, which is safe but serializes with other users. */
static GstNvHipScratch *gst_nvvideoconvert_private_scratch(GstNvVideoConvert *self)
{
    if (!self->hip_scratch)
        self->hip_scratch = gst_nv_hip_scratch_new();
    return self->hip_scratch;
}

/* Describe one mapped surface slot as a video frame. */
static gboolean gst_nvvideoconvert_frame_from_surface(NvBufSurface *surface, guint idx,
                                                      const GstVideoInfo *caps_info,
                                                      GstVideoFrame *frame)
{
    const NvBufSurfaceParams *sp = &surface->surfaceList[idx];
    GstVideoFormat format = GST_VIDEO_INFO_FORMAT(caps_info);
    memset(frame, 0, sizeof(*frame));
    if (sp->colorFormat != nv_fmt_from_gst(format) ||
        !gst_video_info_set_format(&frame->info, format, sp->width, sp->height) ||
        GST_VIDEO_INFO_N_PLANES(&frame->info) != sp->planeParams.num_planes)
        return FALSE;
    frame->info.colorimetry = caps_info->colorimetry;
    for (guint p = 0; p < sp->planeParams.num_planes; p++) {
        frame->data[p] = sp->mappedAddr.addr[p];
        GST_VIDEO_INFO_PLANE_STRIDE(&frame->info, p) = (gint)sp->planeParams.pitch[p];
        if (!frame->data[p])
            return FALSE;
    }
    return TRUE;
}

/* CPU conversion between two surfaces, for host NVMM aliases on a machine
 * without a HIP device. */
static gboolean gst_nvvideoconvert_convert_surface_host(GstNvVideoConvert *self, NvBufSurface *in_s,
                                                        NvBufSurface *out_s, guint idx)
{
    GstVideoFrame in_f, out_f;
    if (NvBufSurfaceMap(in_s, (int)idx, -1, NVBUF_MAP_READ) != 0)
        return FALSE;
    gboolean ok = FALSE;
    if (NvBufSurfaceMap(out_s, (int)idx, -1, NVBUF_MAP_WRITE) == 0) {
        ok = gst_nvvideoconvert_frame_from_surface(in_s, idx, &self->in_info, &in_f) &&
             gst_nvvideoconvert_frame_from_surface(out_s, idx, &self->out_info, &out_f) &&
             gst_nv_convert_frame(&in_f, &out_f, &self->src_crop_parsed, &self->dest_crop_parsed,
                                  self->interpolation_method, self->flip_method,
                                  self->allow_odd_crop);
        if (NvBufSurfaceUnMap(out_s, (int)idx, -1) != 0)
            ok = FALSE;
    }
    NvBufSurfaceUnMap(in_s, (int)idx, -1);
    return ok;
}

static GstFlowReturn gst_nvvideoconvert_transform_device(GstNvVideoConvert *self,
                                                         NvBufSurface *in_s, GstBuffer *outbuf,
                                                         gboolean va_ready)
{
    GstNvHipScratch *scratch = gst_nvvideoconvert_private_scratch(self);
    NvBufSurface *out_s = NULL;
    NvBufSurfaceCreateParams p = {0};
    if (!in_s->surfaceList || !in_s->numFilled || in_s->numFilled > in_s->batchSize)
        return GST_FLOW_ERROR;
    p.gpuId = self->gpu_id;
    p.width = (uint32_t)GST_VIDEO_INFO_WIDTH(&self->out_info);
    p.height = (uint32_t)GST_VIDEO_INFO_HEIGHT(&self->out_info);
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = !self->out_dmabuf_caps;
    p.colorFormat = nv_fmt_from_gst(GST_VIDEO_INFO_FORMAT(&self->out_info));
    if (p.colorFormat == NVBUF_COLOR_FORMAT_INVALID)
        return GST_FLOW_ERROR;
    out_s = gst_nvvideoconvert_reuse_device_output(self, outbuf, in_s->batchSize, in_s);
    gboolean reused = out_s != NULL;
    /* Attaching an already attached surface is a no-op, so the reuse reference
     * is dropped below. A surface found in descriptor memory is attached by
     * finish_device_output, and that attachment keeps the reuse reference. */
    gboolean attached = reused && gst_nvvideoconvert_attached_surface(outbuf) == out_s;
    if (!out_s && NvBufSurfaceCreate(&out_s, in_s->batchSize, &p) != 0) {
        self->alloc_failed = TRUE;
        return GST_FLOW_ERROR;
    }
    /* A distinct destination also makes flips safe when BaseTransform
     * supplies the same GstBuffer for input and output. Attach only after
     * the final read: replacing qdata releases the input surface. */
    for (guint i = 0; i < in_s->numFilled; i++) {
        /* This proof comes only from the current, synchronized private linear
         * VA copy. The input buffer, import borrow and cache lock remain held
         * until the HIP reader has completed. Generic inputs keep input sync. */
        gboolean use_ready = va_ready && self->va_ready_enabled;
        gboolean ok =
            use_ready
                ? gst_nv_convert_va_ready_hip_scratch(
                      scratch, in_s, i, out_s, i, &self->src_crop_parsed, &self->dest_crop_parsed,
                      self->interpolation_method, self->flip_method, self->allow_odd_crop)
                : gst_nv_convert_surface_hip_scratch(
                      scratch, in_s, i, out_s, i, &self->src_crop_parsed, &self->dest_crop_parsed,
                      self->interpolation_method, self->flip_method, self->allow_odd_crop);
        if (!ok && nvbuf_surface_host_alias_internal(in_s) &&
            nvbuf_surface_host_alias_internal(out_s))
            ok = gst_nvvideoconvert_convert_surface_host(self, in_s, out_s, i);
        if (!ok) {
            NvBufSurfaceDestroy(out_s);
            return GST_FLOW_ERROR;
        }
        out_s->numFilled = i + 1;
    }
    /* One raw frame can be downloaded; a batch has no single-frame raw
     * representation, so keep its device surface for batch consumers. */
    if (!self->out_device_caps && out_s->numFilled == 1) {
        gboolean ok = gst_nvvideoconvert_copy_surface_to_raw(out_s, outbuf, &self->out_info);
        NvBufSurfaceDestroy(out_s);
        return ok ? GST_FLOW_OK : GST_FLOW_ERROR;
    }
    GstFlowReturn flow = gst_nvvideoconvert_finish_device_output(self, outbuf, out_s);
    if (!reused && flow == GST_FLOW_OK)
        gst_nvvideoconvert_register_device_output(self, out_s);
    if (attached && flow == GST_FLOW_OK)
        NvBufSurfaceDestroy(out_s);
    return flow;
}

/* Same-size NV12 VA input to an NV12 device output without crop or flip:
 * the VA video processor can write the device output directly. */
static gboolean gst_nvvideoconvert_va_target_eligible(GstNvVideoConvert *self)
{
    return self->va_target_enabled && self->in_va_caps && self->out_device_caps &&
           GST_VIDEO_INFO_FORMAT(&self->in_info) == GST_VIDEO_FORMAT_NV12 &&
           GST_VIDEO_INFO_FORMAT(&self->out_info) == GST_VIDEO_FORMAT_NV12 &&
           GST_VIDEO_INFO_WIDTH(&self->in_info) == GST_VIDEO_INFO_WIDTH(&self->out_info) &&
           GST_VIDEO_INFO_HEIGHT(&self->in_info) == GST_VIDEO_INFO_HEIGHT(&self->out_info) &&
           !self->src_crop_parsed.set && !self->dest_crop_parsed.set && self->flip_method == 0;
}

/* Converts one VA frame by letting VPP write a VA-allocated device output,
 * which replaces the private linear copy and the HIP copy from it. Returns
 * FALSE, with outbuf untouched, when this output cannot take that path; the
 * caller then converts through the import path. *flow is set otherwise. */
static gboolean gst_nvvideoconvert_transform_va_target(GstNvVideoConvert *self, GstBuffer *inbuf,
                                                       GstBuffer *outbuf, GstFlowReturn *flow)
{
    NvBufSurface *out_s = gst_nvvideoconvert_reuse_device_output(self, outbuf, 1, NULL);
    gboolean reused = out_s != NULL;
    gboolean attached = reused && gst_nvvideoconvert_attached_surface(outbuf) == out_s;
    if (!out_s) {
        NvBufSurfaceCreateParams p = {0};
        p.gpuId = self->gpu_id;
        p.width = (uint32_t)GST_VIDEO_INFO_WIDTH(&self->out_info);
        p.height = (uint32_t)GST_VIDEO_INFO_HEIGHT(&self->out_info);
        p.layout = NVBUF_LAYOUT_PITCH;
        p.memType = NVBUF_MEM_CUDA_DEVICE;
        /* A single non-contiguous device surface is VA-allocated and
         * exportable; it is still ordinary NVMM device memory downstream. */
        p.isContiguous = FALSE;
        p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        if (NvBufSurfaceCreate(&out_s, 1, &p) != 0)
            return FALSE;
    }
    if (!gst_nv_convert_va_buffer_to_surface(self->va_cache, inbuf, &self->in_info, out_s, 0)) {
        /* Drop only the reference taken here; an attached or pooled output
         * keeps its own. The VA stage refusing a VA input and a VA-allocated
         * output will refuse the next frame too: stop allocating outputs for
         * it and convert through the import path from now on. */
        NvBufSurfaceDestroy(out_s);
        GST_INFO_OBJECT(self, "VA target conversion unavailable; using the import path");
        self->va_target_enabled = FALSE;
        return FALSE;
    }
    out_s->numFilled = 1;
    *flow = gst_nvvideoconvert_finish_device_output(self, outbuf, out_s);
    if (!reused && *flow == GST_FLOW_OK)
        gst_nvvideoconvert_register_device_output(self, out_s);
    if (attached && *flow == GST_FLOW_OK)
        NvBufSurfaceDestroy(out_s);
    return TRUE;
}

/* Import a linear, single-fd DMABuf when the producer did not attach our
 * NvBufSurface qdata. Plane offsets and pitches come from GstVideoMeta (or
 * negotiated linear GstVideoInfo), never from a mapped host pixel buffer. */
static NvBufSurface *gst_nvvideoconvert_import_dmabuf(GstNvVideoConvert *self, GstBuffer *inbuf)
{
    if (!self->in_dmabuf_caps || !self->in_dmabuf_linear || gst_buffer_n_memory(inbuf) != 1)
        return NULL;
    GstMemory *memory = gst_buffer_peek_memory(inbuf, 0);
    if (!memory || !gst_is_dmabuf_memory(memory))
        return NULL;
    gint fd = gst_dmabuf_memory_get_fd(memory);
    if (fd < 0)
        return NULL;
    gsize mem_offset = 0;
    gsize mem_max = 0;
    gsize mem_size = gst_memory_get_sizes(memory, &mem_offset, &mem_max);
    if (!mem_size || mem_offset > G_MAXUINT32 || mem_size > G_MAXUINT32 - mem_offset)
        return NULL;
    const GstVideoMeta *meta = gst_buffer_get_video_meta(inbuf);
    GstVideoFormat format = GST_VIDEO_INFO_FORMAT(&self->in_info);
    guint planes = GST_VIDEO_INFO_N_PLANES(&self->in_info);
    guint width = GST_VIDEO_INFO_WIDTH(&self->in_info);
    guint height = GST_VIDEO_INFO_HEIGHT(&self->in_info);
    if (!planes || planes > NVBUF_MAX_PLANES ||
        (meta && (meta->format != format || meta->width != width || meta->height != height ||
                  meta->n_planes != planes)))
        return NULL;
    NvBufSurfaceMapParams params = {0};
    params.gpuId = self->gpu_id;
    params.fd = (guint64)fd;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.colorFormat = nv_fmt_from_gst(format);
    params.num_planes = planes;
    if (params.colorFormat == NVBUF_COLOR_FORMAT_INVALID)
        return NULL;
    for (guint p = 0; p < planes; p++) {
        gint stride = meta ? meta->stride[p] : GST_VIDEO_INFO_PLANE_STRIDE(&self->in_info, p);
        gsize offset = meta ? meta->offset[p] : GST_VIDEO_INFO_PLANE_OFFSET(&self->in_info, p);
        guint plane_width = GST_VIDEO_INFO_COMP_WIDTH(&self->in_info, p);
        guint plane_height = GST_VIDEO_INFO_COMP_HEIGHT(&self->in_info, p);
        if (stride <= 0 || offset > G_MAXUINT32 - mem_offset ||
            (guint64)stride * plane_height > G_MAXUINT32 - mem_offset - offset ||
            offset + (gsize)stride * plane_height > mem_size)
            return NULL;
        params.planes[p].width = plane_width;
        params.planes[p].height = plane_height;
        params.planes[p].pitch = (guint32)stride;
        params.planes[p].offset = (guint32)(mem_offset + offset);
        params.planes[p].psize = (guint32)((guint64)stride * plane_height);
    }
    NvBufSurface *surface = NULL;
    return NvBufSurfaceImport(&surface, &params) == 0 ? surface : NULL;
}

/* A device copy of a batch held in another memory type, numFilled kept. */
static NvBufSurface *gst_nvvideoconvert_stage_device_batch(GstNvVideoConvert *self,
                                                           NvBufSurface *in_s)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *staged = NULL;
    if (!in_s->surfaceList || in_s->numFilled > in_s->batchSize)
        return NULL;
    p.gpuId = self->gpu_id;
    p.width = in_s->surfaceList[0].width;
    p.height = in_s->surfaceList[0].height;
    p.colorFormat = in_s->surfaceList[0].colorFormat;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = TRUE;
    if (NvBufSurfaceCreate(&staged, in_s->batchSize, &p) != 0) {
        self->alloc_failed = TRUE;
        return NULL;
    }
    if (NvBufSurfaceCopy(in_s, staged) != 0) {
        NvBufSurfaceDestroy(staged);
        return NULL;
    }
    staged->numFilled = in_s->numFilled;
    return staged;
}

static GstFlowReturn gst_nvvideoconvert_convert(GstNvVideoConvert *self, GstBuffer *inbuf,
                                                GstBuffer *outbuf)
{
    GstVideoFrame in_f, out_f;
    NvBufSurface *in_s = gst_nv_convert_peek_surface(inbuf);
    /* Only NVMM caps make the buffer memory an NvBufSurface descriptor. Under
     * other caps a frame of the same byte size is pixel data; a surface
     * attached as qdata still applies. */
    if (in_s && !self->in_nvmm_caps &&
        gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(inbuf),
                                  g_quark_from_static_string("nvbufsurface")) != in_s)
        in_s = NULL;
    NvBufSurface *va_imported = NULL;
    gboolean va_ready = FALSE;
    NvBufSurface *dmabuf_imported = NULL;
    gboolean va_locked = self->in_va_caps && self->out_device_caps;
    if (va_locked)
        g_mutex_lock(&self->va_hip_lock);
    if (!in_s && gst_nvvideoconvert_va_target_eligible(self)) {
        GstFlowReturn flow = GST_FLOW_ERROR;
        if (gst_nvvideoconvert_transform_va_target(self, inbuf, outbuf, &flow)) {
            /* A VA frame delivered to device memory without a host bridge,
             * as the import path below counts it. */
            if (flow == GST_FLOW_OK)
                __atomic_fetch_add(&g_va_direct_imports, 1, __ATOMIC_RELAXED);
            g_mutex_unlock(&self->va_hip_lock);
            return flow;
        }
    }
    if (!in_s && self->in_va_caps && self->out_device_caps) {
        va_imported = gst_nv_convert_import_va_buffer_ready(self->va_cache, inbuf, &self->in_info,
                                                            self->gpu_id, &va_ready);
        if (!va_imported && g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") == 0) {
            g_mutex_unlock(&self->va_hip_lock);
            return GST_FLOW_ERROR;
        }
        if (va_imported)
            in_s = va_imported;
    }
    if (!in_s && self->in_dmabuf_caps && self->out_device_caps) {
        dmabuf_imported = gst_nvvideoconvert_import_dmabuf(self, inbuf);
        if (dmabuf_imported)
            in_s = dmabuf_imported;
    }
    /* Mux buffers may carry a valid host copy alongside their device surface.
     * When downstream requests raw memory, use that copy without requiring a
     * device allocation on CPU-only hosts. */
    gboolean host_copy =
        gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(inbuf),
                                  g_quark_from_static_string("nvbufsurface-host-copy")) != NULL;
    /* A batch in another memory type (nvstreammux with nvbuf-memory-type
     * unified or pinned) has no single-frame raw form either. DeepStream
     * converts every frame of it, so it is staged into one device batch. */
    NvBufSurface *staged = NULL;
    if (in_s && in_s->memType != NVBUF_MEM_CUDA_DEVICE && in_s->numFilled > 1 &&
        self->out_device_caps) {
        staged = gst_nvvideoconvert_stage_device_batch(self, in_s);
        if (!staged) {
            if (va_locked)
                g_mutex_unlock(&self->va_hip_lock);
            return GST_FLOW_ERROR;
        }
        in_s = staged;
    }
    if (in_s && in_s->memType == NVBUF_MEM_CUDA_DEVICE && !(host_copy && !self->out_device_caps)) {
        GstFlowReturn flow = gst_nvvideoconvert_transform_device(self, in_s, outbuf, va_ready);
        if (staged)
            NvBufSurfaceDestroy(staged);
        if (va_imported) {
            NvBufSurfaceDestroy(va_imported);
            if (flow == GST_FLOW_OK)
                __atomic_fetch_add(&g_va_direct_imports, 1, __ATOMIC_RELAXED);
        }
        if (dmabuf_imported)
            NvBufSurfaceDestroy(dmabuf_imported);
        if (va_locked)
            g_mutex_unlock(&self->va_hip_lock);
        return flow;
    }
    if (va_locked) {
        __atomic_fetch_add(&g_va_host_bridges, 1, __ATOMIC_RELAXED);
        if (g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") == 0) {
            g_mutex_unlock(&self->va_hip_lock);
            return GST_FLOW_ERROR;
        }
    }
    if (va_locked)
        g_mutex_unlock(&self->va_hip_lock);

    if (gst_nv_convert_va_buffer_vpp(inbuf, &self->in_info, outbuf, &self->out_info,
                                     &self->src_crop_parsed, &self->dest_crop_parsed,
                                     self->interpolation_method, self->flip_method,
                                     self->allow_odd_crop)) {
        return self->out_device_caps ? gst_nvvideoconvert_upload_device_output(self, outbuf)
                                     : GST_FLOW_OK;
    }

    if (!gst_video_frame_map(&in_f, &self->in_info, inbuf, GST_MAP_READ))
        return GST_FLOW_ERROR;
    if (!gst_video_frame_map(&out_f, &self->out_info, outbuf, GST_MAP_WRITE)) {
        gst_video_frame_unmap(&in_f);
        return GST_FLOW_ERROR;
    }
    gboolean ok = FALSE;
    /* The host frame path stages through scratch buffers without the shared
     * scratch's lock, so it runs on HIP only with a scratch of our own; until
     * one can be allocated the VPP and CPU fallbacks below convert the frame. */
    GstNvHipScratch *scratch = gst_nvvideoconvert_private_scratch(self);
    if (scratch)
        ok = gst_nv_convert_frame_hip_scratch(scratch, &in_f, &out_f, &self->src_crop_parsed,
                                              &self->dest_crop_parsed, self->interpolation_method,
                                              self->flip_method, self->allow_odd_crop,
                                              self->in_nvmm_caps, self->out_nvmm_caps);
    if (!ok)
        ok = gst_nv_convert_frame_vpp(&in_f, &out_f, &self->src_crop_parsed,
                                      &self->dest_crop_parsed, self->interpolation_method,
                                      self->flip_method, self->allow_odd_crop);
    if (!ok)
        ok = gst_nv_convert_frame(&in_f, &out_f, &self->src_crop_parsed, &self->dest_crop_parsed,
                                  self->interpolation_method, self->flip_method,
                                  self->allow_odd_crop);
    gst_video_frame_unmap(&in_f);
    gst_video_frame_unmap(&out_f);
    if (!ok)
        return GST_FLOW_ERROR;
    return self->out_device_caps ? gst_nvvideoconvert_upload_device_output(self, outbuf)
                                 : GST_FLOW_OK;
}

/* GstFlowReturn: an element returning GST_FLOW_ERROR posts the error with
 * GST_ELEMENT_ERROR. Without it a mux or source upstream may stop without a
 * bus message and the application waits for EOS forever. */
static GstFlowReturn gst_nvvideoconvert_transform(GstBaseTransform *base, GstBuffer *inbuf,
                                                  GstBuffer *outbuf)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(base);
    GstFlowReturn flow = gst_nvvideoconvert_convert(self, inbuf, outbuf);
    if (G_UNLIKELY(flow == GST_FLOW_ERROR)) {
        if (self->alloc_failed)
            GST_ELEMENT_ERROR(self, RESOURCE, FAILED,
                              ("Failed to allocate the device output surface"),
                              ("NvBufSurfaceCreate failed for NVBUF_MEM_CUDA_DEVICE"));
        else
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Failed to convert the video frame"),
                              ("transform returned GST_FLOW_ERROR"));
        self->alloc_failed = FALSE;
    }
    return flow;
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
        GType t = g_enum_register_static("GstNvVidConvBufMemoryType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType interpolation_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Nearest", "nearest"},
                                        {1, "Bilinear", "bilinear"},
                                        {2, "Algo-1 (GPU Cubic / VIC 5-tap)", "algo1"},
                                        {3, "Algo-2 (GPU Super / VIC 10-tap)", "algo2"},
                                        {4, "Algo-3 (GPU Lanczos / VIC Smart)", "algo3"},
                                        {5, "Algo-4 (GPU ignored / VIC Nicest)", "algo4"},
                                        {6, "Default (GPU Nearest / VIC Nearest)", "default"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstInterpolationMethod", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType compute_hw_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Default (GPU on dGPU, VIC on Jetson)", "default"},
                                        {1, "GPU", "gpu"},
                                        {2, "VIC (accepted, mapped to GPU)", "vic"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstComputeHW", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType flip_method_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "Identity", "identity"},
        {1, "Rotate counter-clockwise 90", "counterclockwise"},
        {2, "Rotate 180", "rotate-180"},
        {3, "Rotate clockwise 90", "clockwise"},
        {4, "Horizontal flip", "horizontal"},
        {5, "Upper-right / lower-left diagonal", "upper-right-diagonal"},
        {6, "Vertical flip", "vertical"},
        {7, "Upper-left / lower-right diagonal", "upper-left-diagonal"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvDsVideoFlipMethod", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType copy_hw_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {1, "GPU", "gpu"}, {2, "VIC (accepted, mapped to GPU)", "vic"}, {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvCopyHWType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static void gst_nvvideoconvert_class_init(GstNvVideoConvertClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvvideoconvert_debug, "nvvideoconvert", 0, "nvvideoconvert");

    gobject_class->set_property = gst_nvvideoconvert_set_property;
    gobject_class->get_property = gst_nvvideoconvert_get_property;
    gobject_class->finalize = gst_nvvideoconvert_finalize;

    g_object_class_install_property(
        gobject_class, PROP_NVBUF_MEMORY_TYPE,
        g_param_spec_enum("nvbuf-memory-type", "nvbuf-memory-type",
                          "Type of memory to be allocated for output buffers",
                          nvbuf_memory_type_get_type(), DEFAULT_NVBUF_MEMORY_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SRC_CROP,
        g_param_spec_string("src-crop", "src-crop", "left:top:width:height crop on the input", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DEST_CROP,
        g_param_spec_string("dest-crop", "dest-crop", "left:top:width:height region on the output",
                            "", G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INTERPOLATION_METHOD,
        g_param_spec_enum("interpolation-method", "interpolation-method", "Interpolation method",
                          interpolation_get_type(), DEFAULT_INTERPOLATION,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_COMPUTE_HW,
        g_param_spec_enum("compute-hw", "compute-hw",
                          "Compute hardware (VIC accepted, mapped to GPU)", compute_hw_get_type(),
                          DEFAULT_COMPUTE_HW, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU device id", 0,
                                                      G_MAXUINT, DEFAULT_GPU_ID,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_OUTPUT_BUFFERS,
                                    g_param_spec_uint("output-buffers", "output-buffers",
                                                      "Number of output buffers in the pool", 1,
                                                      G_MAXUINT, DEFAULT_OUTPUT_BUFFERS,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_BL_OUTPUT,
        g_param_spec_boolean("bl-output", "bl-output",
                             "Block-linear output (Jetson-only; no-op on dGPU)", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_FLIP_METHOD,
        g_param_spec_enum("flip-method", "flip-method", "Rotation / flip", flip_method_get_type(),
                          DEFAULT_FLIP, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ALLOW_ODD_CROP,
        g_param_spec_boolean("allow-odd-crop", "allow-odd-crop",
                             "Allow odd crop rectangle dimensions", DEFAULT_ALLOW_ODD,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CONTIGUOUS_BUFFERS,
        g_param_spec_boolean("contiguous-buffers", "contiguous-buffers",
                             "Enable contiguous output buffers", DEFAULT_CONTIGUOUS,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DISABLE_PASSTHROUGH,
        g_param_spec_boolean("disable-passthrough", "disable-passthrough",
                             "Disable passthrough when caps match", DEFAULT_DISABLE_PASSTHROUGH,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_COPY_HW,
                                    g_param_spec_enum("copy-hw", "copy-hw",
                                                      "Hardware used for surface copies",
                                                      copy_hw_get_type(), DEFAULT_COPY_HW,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_set_static_metadata(element_class, "NvVideoConvert", "Filter/Converter/Video",
                                          "DeepStream-compatible video convert/scale/crop/flip",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    trans->set_caps = GST_DEBUG_FUNCPTR(gst_nvvideoconvert_set_caps);
    trans->decide_allocation = GST_DEBUG_FUNCPTR(gst_nvvideoconvert_decide_allocation);
    trans->transform_caps = GST_DEBUG_FUNCPTR(gst_nvvideoconvert_transform_caps);
    trans->transform = GST_DEBUG_FUNCPTR(gst_nvvideoconvert_transform);
    trans->get_unit_size = GST_DEBUG_FUNCPTR(gst_nvvideoconvert_get_unit_size);
    trans->transform_size = GST_DEBUG_FUNCPTR(gst_nvvideoconvert_transform_size);
    trans->passthrough_on_same_caps = TRUE;
}

static void gst_nvvideoconvert_init(GstNvVideoConvert *self)
{
    self->nvbuf_memory_type = DEFAULT_NVBUF_MEMORY_TYPE;
    self->src_crop = g_strdup("");
    self->dest_crop = g_strdup("");
    self->interpolation_method = DEFAULT_INTERPOLATION;
    self->compute_hw = DEFAULT_COMPUTE_HW;
    self->gpu_id = DEFAULT_GPU_ID;
    self->output_buffers = DEFAULT_OUTPUT_BUFFERS;
    self->bl_output = FALSE;
    self->flip_method = DEFAULT_FLIP;
    self->allow_odd_crop = DEFAULT_ALLOW_ODD;
    self->contiguous_buffers = DEFAULT_CONTIGUOUS;
    self->disable_passthrough = DEFAULT_DISABLE_PASSTHROUGH;
    self->copy_hw = DEFAULT_COPY_HW;
    gst_video_info_init(&self->in_info);
    gst_video_info_init(&self->out_info);
    self->hip_scratch = gst_nv_hip_scratch_new();
    self->va_cache = gst_nv_convert_va_cache_new();
    g_mutex_init(&self->va_hip_lock);
    self->va_ready_enabled = g_strcmp0(g_getenv("MAINSTREAM_CONVERT_VA_READY"), "0") != 0;
    self->va_target_enabled = g_strcmp0(g_getenv("MAINSTREAM_CONVERT_VA_TARGET"), "0") != 0;
}

gboolean gst_nvvideoconvert_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvvideoconvert", GST_RANK_PRIMARY,
                                GST_TYPE_NVVIDEOCONVERT);
}
