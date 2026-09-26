/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvvideotestsrc — clean-room GstPushSrc matching the DS 9.1 factory /
 * property contract (public plugin doc + #259). Host SMPTE/snow/black
 * (videotestsrc-like); when HIP is present, NV12/RGBA CUDA_DEVICE
 * NvBufSurface on qdata "nvbufsurface". Do not clone NVIDIA CUDA kernels.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvvideotestsrc.h"
#include "patterns.h"
#include "patterns_hip.h"

#include "nvbufsurface.h"

#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#define DEFAULT_PATTERN GST_NV_VIDEO_TEST_SRC_SMPTE
#define DEFAULT_ANIMATION_MODE 0
#define DEFAULT_GPU_ID 0
#define DEFAULT_MEMTYPE NVBUF_MEM_CUDA_DEVICE
#define DEFAULT_IS_LIVE FALSE
#define DEFAULT_FILE_LOOP FALSE
#define DEFAULT_MAX_JITTER 0
#define DEFAULT_HORIZONTAL_SPEED 0

#define FORMATS "NV12, RGBA"

struct _GstNvVideoTestSrc {
    GstPushSrc parent;
    gint pattern;
    gint animation_mode;
    guint gpu_id;
    gint memtype;
    gchar *location;
    gboolean file_loop;
    guint max_jitter;
    gchar *fixed_jitter;
    gint horizontal_speed;
    GstVideoInfo info;
    gboolean nvmm;
    GstClockTime running_time;
    guint filled_frames;
};

enum {
    PROP_0,
    PROP_PATTERN,
    PROP_ANIMATION_MODE,
    PROP_GPU_ID,
    PROP_MEMTYPE,
    PROP_IS_LIVE,
    PROP_LOCATION,
    PROP_FILE_LOOP,
    PROP_MAX_JITTER,
    PROP_FIXED_JITTER,
    PROP_HORIZONTAL_SPEED
};

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

G_DEFINE_TYPE(GstNvVideoTestSrc, gst_nv_video_test_src, GST_TYPE_PUSH_SRC);

#define GST_CAT_DEFAULT gst_nv_video_test_src_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_video_test_src_debug);

static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void nvbuf_qdata_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static GType pattern_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {GST_NV_VIDEO_TEST_SRC_SMPTE, "SMPTE color bars", "smpte"},
        {GST_NV_VIDEO_TEST_SRC_MANDELBROT, "Mandelbrot set", "mandelbrot"},
        {GST_NV_VIDEO_TEST_SRC_GRADIENT, "Gradient", "gradient"},
        {GST_NV_VIDEO_TEST_SRC_SNOW, "Snow", "snow"},
        {GST_NV_VIDEO_TEST_SRC_BLACK, "Black", "black"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvVideoTestSrcPattern", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType animation_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Frame count", "frames"},
                                        {1, "Wall clock time", "wall-time"},
                                        {2, "Running time", "running-time"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvVideoTestSrcAnimationMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType memtype_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{NVBUF_MEM_CUDA_PINNED, "Host/Pinned CUDA memory", "host"},
                                        {NVBUF_MEM_CUDA_DEVICE, "Device CUDA memory", "device"},
                                        {NVBUF_MEM_CUDA_UNIFIED, "Unified CUDA memory", "unified"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvVideoTestSrcMemType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static NvBufSurfaceColorFormat video_to_nvbuf(GstVideoFormat fmt)
{
    switch (fmt) {
        case GST_VIDEO_FORMAT_NV12:
            return NVBUF_COLOR_FORMAT_NV12;
        case GST_VIDEO_FORMAT_RGBA:
            return NVBUF_COLOR_FORMAT_RGBA;
        default:
            return NVBUF_COLOR_FORMAT_INVALID;
    }
}

static NvBufSurface *alloc_surface(GstNvVideoTestSrc *self)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    NvBufSurfaceColorFormat fmt = video_to_nvbuf(GST_VIDEO_INFO_FORMAT(&self->info));
    NvBufSurfaceMemType mt = (NvBufSurfaceMemType)self->memtype;

    if (fmt == NVBUF_COLOR_FORMAT_INVALID)
        return NULL;
    if (mt != NVBUF_MEM_CUDA_PINNED && mt != NVBUF_MEM_CUDA_UNIFIED)
        mt = NVBUF_MEM_CUDA_DEVICE;
    memset(&p, 0, sizeof(p));
    p.gpuId = self->gpu_id;
    p.width = (uint32_t)GST_VIDEO_INFO_WIDTH(&self->info);
    p.height = (uint32_t)GST_VIDEO_INFO_HEIGHT(&self->info);
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mt;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    s->numFilled = 1;
    return s;
}

static guint anim_frame(GstNvVideoTestSrc *self)
{
    if (self->animation_mode == 1)
        return (guint)(g_get_real_time() / 1000);
    if (self->animation_mode == 2)
        return (guint)(self->running_time / GST_MSECOND);
    return self->filled_frames;
}

static gboolean fill_host_buffer(GstNvVideoTestSrc *self, GstBuffer *buf)
{
    GstVideoFrame f;

    if (!gst_video_frame_map(&f, &self->info, buf, GST_MAP_WRITE))
        return FALSE;
    gst_nv_videotestsrc_host_fill(&f, self->pattern, anim_frame(self), self->horizontal_speed);
    gst_video_frame_unmap(&f);
    return TRUE;
}

static gboolean copy_host_to_surf(GstBuffer *buf, GstVideoInfo *info, NvBufSurface *s)
{
    GstVideoFrame f;
    NvBufSurfaceParams *sp;
    guint p, y, rows, bytes;

    if (!gst_video_frame_map(&f, info, buf, GST_MAP_READ))
        return FALSE;
    if (NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_WRITE) != 0) {
        gst_video_frame_unmap(&f);
        return FALSE;
    }
    sp = &s->surfaceList[0];
    for (p = 0; p < sp->planeParams.num_planes && p < (guint)GST_VIDEO_FRAME_N_PLANES(&f); p++) {
        guint8 *src = GST_VIDEO_FRAME_PLANE_DATA(&f, p);
        guint8 *dst = (guint8 *)sp->mappedAddr.addr[p];
        gint src_pitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, p);
        if (!src || !dst)
            continue;
        rows = sp->planeParams.height[p];
        bytes = sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
        if (bytes > (guint)src_pitch)
            bytes = (guint)src_pitch;
        if (bytes > sp->planeParams.pitch[p])
            bytes = sp->planeParams.pitch[p];
        for (y = 0; y < rows; y++)
            memcpy(dst + y * sp->planeParams.pitch[p], src + y * src_pitch, bytes);
    }
    NvBufSurfaceUnMap(s, 0, -1);
    gst_video_frame_unmap(&f);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, 0, -1) == 0;
    return TRUE;
}

static GstFlowReturn gst_nv_video_test_src_create(GstPushSrc *psrc, GstBuffer **buf)
{
    GstNvVideoTestSrc *self = GST_NV_VIDEO_TEST_SRC(psrc);
    GstBuffer *buffer;
    GstClockTime dur = GST_CLOCK_TIME_NONE;
    NvBufSurface *surf = NULL;

    if (self->info.size == 0)
        return GST_FLOW_NOT_NEGOTIATED;
    if (GST_VIDEO_INFO_FPS_N(&self->info) > 0) {
        dur = gst_util_uint64_scale(GST_SECOND, (guint64)GST_VIDEO_INFO_FPS_D(&self->info),
                                    (guint64)GST_VIDEO_INFO_FPS_N(&self->info));
    }
    buffer = gst_buffer_new_allocate(NULL, self->info.size, NULL);
    if (!buffer)
        return GST_FLOW_ERROR;
    gst_buffer_memset(buffer, 0, 0, self->info.size);
    gst_buffer_add_video_meta(buffer, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_INFO_FORMAT(&self->info),
                              GST_VIDEO_INFO_WIDTH(&self->info),
                              GST_VIDEO_INFO_HEIGHT(&self->info));

    if (self->nvmm) {
        gboolean filled = FALSE;

        surf = alloc_surface(self);
        if (surf && surf->memType == NVBUF_MEM_CUDA_DEVICE &&
            gst_nv_videotestsrc_hip_available())
            filled = gst_nv_videotestsrc_hip_fill(surf, 0, self->pattern, anim_frame(self),
                                                  self->horizontal_speed);
        if (surf && !filled && fill_host_buffer(self, buffer))
            filled = copy_host_to_surf(buffer, &self->info, surf);
        if (!filled) {
            if (surf)
                NvBufSurfaceDestroy(surf);
            gst_buffer_unref(buffer);
            GST_ELEMENT_ERROR(self, RESOURCE, FAILED,
                              ("Could not fill the negotiated NVMM surface"),
                              ("pattern=%d, format=%s, memtype=%d", self->pattern,
                               gst_video_format_to_string(GST_VIDEO_INFO_FORMAT(&self->info)),
                               self->memtype));
            return GST_FLOW_ERROR;
        }
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buffer), nvbuf_quark(), surf,
                                  nvbuf_qdata_free);
    }
    else if (!fill_host_buffer(self, buffer)) {
        gst_buffer_unref(buffer);
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Could not fill host video buffer"), (NULL));
        return GST_FLOW_ERROR;
    }

    GST_BUFFER_PTS(buffer) = self->running_time;
    GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
    GST_BUFFER_DURATION(buffer) = dur;
    if (dur != GST_CLOCK_TIME_NONE)
        self->running_time += dur;
    self->filled_frames++;
    *buf = buffer;
    return GST_FLOW_OK;
}

static gboolean gst_nv_video_test_src_set_caps(GstBaseSrc *bsrc, GstCaps *caps)
{
    GstNvVideoTestSrc *self = GST_NV_VIDEO_TEST_SRC(bsrc);
    GstCapsFeatures *feat;

    if (!gst_video_info_from_caps(&self->info, caps))
        return FALSE;
    feat = gst_caps_get_features(caps, 0);
    self->nvmm = feat && gst_caps_features_contains(feat, "memory:NVMM");
    gst_base_src_set_blocksize(bsrc, (guint)self->info.size);
    return TRUE;
}

static GstCaps *gst_nv_video_test_src_fixate(GstBaseSrc *bsrc, GstCaps *caps)
{
    GstStructure *s;

    (void)bsrc;
    caps = gst_caps_make_writable(caps);
    s = gst_caps_get_structure(caps, 0);
    gst_structure_fixate_field_nearest_int(s, "width", 1280);
    gst_structure_fixate_field_nearest_int(s, "height", 720);
    gst_structure_fixate_field_nearest_fraction(s, "framerate", 60, 1);
    gst_structure_fixate_field_string(s, "format", "NV12");
    return gst_caps_fixate(caps);
}

static gboolean gst_nv_video_test_src_start(GstBaseSrc *bsrc)
{
    GstNvVideoTestSrc *self = GST_NV_VIDEO_TEST_SRC(bsrc);
    self->running_time = 0;
    self->filled_frames = 0;
    return TRUE;
}

static gboolean gst_nv_video_test_src_stop(GstBaseSrc *bsrc)
{
    (void)bsrc;
    return TRUE;
}

static void gst_nv_video_test_src_get_times(GstBaseSrc *bsrc, GstBuffer *buffer,
                                            GstClockTime *start, GstClockTime *end)
{
    GstClockTime ts = GST_BUFFER_PTS(buffer);

    (void)bsrc;
    *start = GST_CLOCK_TIME_IS_VALID(ts) ? ts : GST_CLOCK_TIME_NONE;
    *end = *start;
    if (GST_CLOCK_TIME_IS_VALID(*start) && GST_BUFFER_DURATION_IS_VALID(buffer))
        *end = *start + GST_BUFFER_DURATION(buffer);
}

static void gst_nv_video_test_src_set_property(GObject *obj, guint prop_id, const GValue *value,
                                               GParamSpec *pspec)
{
    GstNvVideoTestSrc *self = GST_NV_VIDEO_TEST_SRC(obj);

    switch (prop_id) {
        case PROP_PATTERN:
            self->pattern = g_value_get_enum(value);
            break;
        case PROP_ANIMATION_MODE:
            self->animation_mode = g_value_get_enum(value);
            break;
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_MEMTYPE:
            self->memtype = g_value_get_enum(value);
            break;
        case PROP_IS_LIVE:
            gst_base_src_set_live(GST_BASE_SRC(self), g_value_get_boolean(value));
            break;
        case PROP_LOCATION:
            g_free(self->location);
            self->location = g_value_dup_string(value);
            break;
        case PROP_FILE_LOOP:
            self->file_loop = g_value_get_boolean(value);
            break;
        case PROP_MAX_JITTER:
            self->max_jitter = g_value_get_uint(value);
            break;
        case PROP_FIXED_JITTER:
            g_free(self->fixed_jitter);
            self->fixed_jitter = g_value_dup_string(value);
            break;
        case PROP_HORIZONTAL_SPEED:
            self->horizontal_speed = g_value_get_int(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_video_test_src_get_property(GObject *obj, guint prop_id, GValue *value,
                                               GParamSpec *pspec)
{
    GstNvVideoTestSrc *self = GST_NV_VIDEO_TEST_SRC(obj);

    switch (prop_id) {
        case PROP_PATTERN:
            g_value_set_enum(value, self->pattern);
            break;
        case PROP_ANIMATION_MODE:
            g_value_set_enum(value, self->animation_mode);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_MEMTYPE:
            g_value_set_enum(value, self->memtype);
            break;
        case PROP_IS_LIVE:
            g_value_set_boolean(value, gst_base_src_is_live(GST_BASE_SRC(self)));
            break;
        case PROP_LOCATION:
            g_value_set_string(value, self->location);
            break;
        case PROP_FILE_LOOP:
            g_value_set_boolean(value, self->file_loop);
            break;
        case PROP_MAX_JITTER:
            g_value_set_uint(value, self->max_jitter);
            break;
        case PROP_FIXED_JITTER:
            g_value_set_string(value, self->fixed_jitter ? self->fixed_jitter : "");
            break;
        case PROP_HORIZONTAL_SPEED:
            g_value_set_int(value, self->horizontal_speed);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_video_test_src_finalize(GObject *obj)
{
    GstNvVideoTestSrc *self = GST_NV_VIDEO_TEST_SRC(obj);

    g_free(self->location);
    g_free(self->fixed_jitter);
    G_OBJECT_CLASS(gst_nv_video_test_src_parent_class)->finalize(obj);
}

static void gst_nv_video_test_src_class_init(GstNvVideoTestSrcClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseSrcClass *basesrc_class = GST_BASE_SRC_CLASS(klass);
    GstPushSrcClass *pushsrc_class = GST_PUSH_SRC_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_video_test_src_debug, "nvvideotestsrc", 0, "nvvideotestsrc");

    gobject_class->set_property = gst_nv_video_test_src_set_property;
    gobject_class->get_property = gst_nv_video_test_src_get_property;
    gobject_class->finalize = gst_nv_video_test_src_finalize;
    basesrc_class->set_caps = GST_DEBUG_FUNCPTR(gst_nv_video_test_src_set_caps);
    basesrc_class->fixate = GST_DEBUG_FUNCPTR(gst_nv_video_test_src_fixate);
    basesrc_class->start = GST_DEBUG_FUNCPTR(gst_nv_video_test_src_start);
    basesrc_class->stop = GST_DEBUG_FUNCPTR(gst_nv_video_test_src_stop);
    basesrc_class->get_times = GST_DEBUG_FUNCPTR(gst_nv_video_test_src_get_times);
    pushsrc_class->create = GST_DEBUG_FUNCPTR(gst_nv_video_test_src_create);

    gst_element_class_set_static_metadata(element_class, "NvVideoTestSrc", "Source/Video",
                                          "DeepStream-compatible NVMM/host test pattern source",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    g_object_class_install_property(gobject_class, PROP_PATTERN,
                                    g_param_spec_enum("pattern", "Pattern",
                                                      "Type of test pattern to generate",
                                                      pattern_get_type(), DEFAULT_PATTERN,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ANIMATION_MODE,
        g_param_spec_enum("animation-mode", "Animation mode",
                          "For animating patterns, the counter that controls the animation",
                          animation_get_type(), DEFAULT_ANIMATION_MODE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_GPU_ID,
        g_param_spec_uint("gpu-id", "GPU ID", "ID of the GPU where the buffers are allocated", 0,
                          G_MAXINT, DEFAULT_GPU_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_MEMTYPE,
        g_param_spec_enum("memtype", "Memory type",
                          "Type of the memory used for the allocated buffers", memtype_get_type(),
                          DEFAULT_MEMTYPE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_IS_LIVE,
        g_param_spec_boolean("is-live", "Is Live", "Whether to act as a live source",
                             DEFAULT_IS_LIVE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_LOCATION,
        g_param_spec_string("location", "File Location", "Location of the file to read", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_FILE_LOOP,
        g_param_spec_boolean("file-loop", "Enable file looping",
                             "Loop through the input file infinitely", DEFAULT_FILE_LOOP,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_MAX_JITTER,
        g_param_spec_uint("max-jitter", "Max jitter",
                          "Maximum jitter (in milliseconds) applied when is-live=true", 0, G_MAXINT,
                          DEFAULT_MAX_JITTER, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_FIXED_JITTER,
        g_param_spec_string("fixed-jitter", "Fixed jitter list",
                            "Semicolon-delimited jitter values in milliseconds", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_HORIZONTAL_SPEED,
        g_param_spec_int("horizontal-speed", "Horizontal Speed",
                         "Horizontal speed of the SMPTE pattern in pixels per frame", G_MININT,
                         G_MAXINT, DEFAULT_HORIZONTAL_SPEED,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_video_test_src_init(GstNvVideoTestSrc *self)
{
    gst_video_info_init(&self->info);
    self->pattern = DEFAULT_PATTERN;
    self->animation_mode = DEFAULT_ANIMATION_MODE;
    self->gpu_id = DEFAULT_GPU_ID;
    self->memtype = DEFAULT_MEMTYPE;
    self->file_loop = DEFAULT_FILE_LOOP;
    self->max_jitter = DEFAULT_MAX_JITTER;
    self->horizontal_speed = DEFAULT_HORIZONTAL_SPEED;
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
    gst_base_src_set_live(GST_BASE_SRC(self), DEFAULT_IS_LIVE);
}

gboolean gst_nv_video_test_src_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvvideotestsrc", GST_RANK_PRIMARY,
                                GST_TYPE_NV_VIDEO_TEST_SRC);
}
