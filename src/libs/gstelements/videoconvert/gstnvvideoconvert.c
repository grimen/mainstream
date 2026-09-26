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

#include <string.h>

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
    GstNvHipScratch *hip_scratch;
};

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

#define FORMATS "NV12, I420, RGBA, BGRx, RGB, BGR, GRAY8"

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
            gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self),
                                               !self->disable_passthrough);
            break;
        case PROP_COPY_HW:
            self->copy_hw = g_value_get_enum(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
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
    G_OBJECT_CLASS(gst_nvvideoconvert_parent_class)->finalize(obj);
}

static gboolean gst_nvvideoconvert_set_caps(GstBaseTransform *base, GstCaps *incaps,
                                            GstCaps *outcaps)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(base);
    if (!gst_video_info_from_caps(&self->in_info, incaps))
        return FALSE;
    if (!gst_video_info_from_caps(&self->out_info, outcaps))
        return FALSE;
    gboolean same = gst_caps_is_equal(incaps, outcaps) && !self->src_crop_parsed.set &&
                    !self->dest_crop_parsed.set && self->flip_method == 0;
    gst_base_transform_set_passthrough(base, !self->disable_passthrough && same);
    /* Default in-place is TRUE; without get_unit_size, NV12→RGBA reuses the
     * mux buffer (34560) and gst_video_frame_map fails as RGBA (76800). */
    gst_base_transform_set_in_place(base, same);
    return TRUE;
}

static gboolean gst_nvvideoconvert_get_unit_size(GstBaseTransform *base, GstCaps *caps, gsize *size)
{
    GstVideoInfo info;
    (void)base;
    if (!caps || !size || !gst_video_info_from_caps(&info, caps))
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
    if (!othercaps || !othersize || !gst_video_info_from_caps(&info, othercaps))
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
    /* copy width/height/framerate from peer when present; swap on 90/270 */
    if (caps && !gst_caps_is_empty(caps) && !gst_caps_is_any(caps)) {
        GstCaps *out = gst_caps_new_empty();
        guint n = gst_caps_get_size(caps);
        for (guint i = 0; i < n; i++) {
            GstStructure *s = gst_structure_copy(gst_caps_get_structure(caps, i));
            gst_structure_set_name(s, "video/x-raw");
            gst_structure_remove_field(s, "format");
            if (self->flip_method == 1 || self->flip_method == 3) {
                gint w = 0, h = 0;
                if (gst_structure_get_int(s, "width", &w) &&
                    gst_structure_get_int(s, "height", &h)) {
                    gst_structure_set(s, "width", G_TYPE_INT, h, "height", G_TYPE_INT, w, NULL);
                }
            }
            /* Conversion may cross raw/DMABuf/NVMM caps.  Keeping only the
             * input feature here made the upstream appsrc sample's explicit
             * NVMM capsfilter impossible to link to this element. */
            for (guint j = 0; j < gst_caps_get_size(ret); j++) {
                GstCaps *one = gst_caps_new_full(gst_structure_copy(s), NULL);
                gst_caps_set_features(one, 0,
                                      gst_caps_features_copy(gst_caps_get_features(ret, j)));
                GstCaps *inter = gst_caps_intersect(one, ret);
                gst_caps_unref(one);
                gst_caps_append(out, inter);
            }
            gst_structure_free(s);
        }
        gst_caps_unref(ret);
        ret = out;
    }
    if (filter) {
        GstCaps *f = gst_caps_intersect(ret, filter);
        gst_caps_unref(ret);
        ret = f;
    }
    return ret;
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
        default:
            return NVBUF_COLOR_FORMAT_INVALID;
    }
}

static GstFlowReturn gst_nvvideoconvert_transform(GstBaseTransform *base, GstBuffer *inbuf,
                                                  GstBuffer *outbuf)
{
    GstNvVideoConvert *self = GST_NVVIDEOCONVERT(base);
    GstVideoFrame in_f, out_f;
    NvBufSurface *in_s = gst_nv_convert_peek_surface(inbuf);
    /* Use the device path for supported surface conversions. NV12 to packed
     * RGB has no surface HIP kernel; mux buffers may contain a host copy. */
    gboolean host_copy =
        gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(inbuf),
                                  g_quark_from_static_string("nvbufsurface-host-copy")) != NULL;
    if (in_s && in_s->memType == NVBUF_MEM_CUDA_DEVICE &&
        !(host_copy && GST_VIDEO_INFO_FORMAT(&self->in_info) == GST_VIDEO_FORMAT_NV12 &&
          GST_VIDEO_INFO_FORMAT(&self->out_info) == GST_VIDEO_FORMAT_RGB)) {
        NvBufSurface *out_s = NULL;
        NvBufSurfaceCreateParams p = {0};
        if (!in_s->surfaceList || !in_s->numFilled || in_s->numFilled > in_s->batchSize)
            return GST_FLOW_ERROR;
        p.gpuId = self->gpu_id;
        p.width = (uint32_t)GST_VIDEO_INFO_WIDTH(&self->out_info);
        p.height = (uint32_t)GST_VIDEO_INFO_HEIGHT(&self->out_info);
        p.layout = NVBUF_LAYOUT_PITCH;
        p.memType = NVBUF_MEM_CUDA_DEVICE;
        p.colorFormat = nv_fmt_from_gst(GST_VIDEO_INFO_FORMAT(&self->out_info));
        if (p.colorFormat == NVBUF_COLOR_FORMAT_INVALID ||
            NvBufSurfaceCreate(&out_s, in_s->batchSize, &p) != 0)
            return GST_FLOW_ERROR;
        /* A distinct destination also makes flips safe when BaseTransform
         * supplies the same GstBuffer for input and output. Attach only after
         * the final read: replacing qdata releases the input surface. */
        for (guint i = 0; i < in_s->numFilled; i++) {
            gboolean ok = gst_nv_convert_surface_hip_scratch(
                self->hip_scratch, in_s, i, out_s, i, &self->src_crop_parsed,
                &self->dest_crop_parsed, self->interpolation_method, self->flip_method,
                self->allow_odd_crop);
            if (!ok) {
                NvBufSurfaceDestroy(out_s);
                return GST_FLOW_ERROR;
            }
            out_s->numFilled = i + 1;
        }
        gst_nv_convert_attach_surface(outbuf, out_s);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(outbuf),
                                  g_quark_from_static_string("nvbufsurface-host-copy"), NULL, NULL);
        return GST_FLOW_OK;
    }

    if (!gst_video_frame_map(&in_f, &self->in_info, inbuf, GST_MAP_READ))
        return GST_FLOW_ERROR;
    if (!gst_video_frame_map(&out_f, &self->out_info, outbuf, GST_MAP_WRITE)) {
        gst_video_frame_unmap(&in_f);
        return GST_FLOW_ERROR;
    }
    gboolean ok = FALSE;
    if (self->hip_scratch)
        ok = gst_nv_convert_frame_hip_scratch(
            self->hip_scratch, &in_f, &out_f, &self->src_crop_parsed, &self->dest_crop_parsed,
            self->interpolation_method, self->flip_method, self->allow_odd_crop);
    else
        ok = gst_nv_convert_frame_hip(&in_f, &out_f, &self->src_crop_parsed,
                                      &self->dest_crop_parsed, self->interpolation_method,
                                      self->flip_method, self->allow_odd_crop);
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
    return ok ? GST_FLOW_OK : GST_FLOW_ERROR;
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
}

gboolean gst_nvvideoconvert_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvvideoconvert", GST_RANK_PRIMARY,
                                GST_TYPE_NVVIDEOCONVERT);
}
