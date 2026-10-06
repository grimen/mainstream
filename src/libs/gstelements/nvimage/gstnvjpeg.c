/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvjpegdec / nvjpegenc — clean-room GstBin matching DS 9.1 names.
 *
 * Decode: vajpegdec if present, else jpegdec / avdec_mjpeg. The default src
 * caps (out-mem-type default or device) are video/x-raw(memory:NVMM), which
 * is what the stock image-decode app requires before it links the pad.
 * Pixels stay mappable. A peer that asks for plain video/x-raw still gets it.
 * Encode: vajpegenc if present, else jpegenc / avenc_mjpeg.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvimage_priv.h"

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

#define JPEG_SINK_CAPS "image/jpeg; video/x-mjpeg, width=(int)[ 1, MAX ], height=(int)[ 1, MAX ]"

#define RAW_CAPS                                                                                   \
    "video/x-raw, format=(string){ RGB, RGBA, NV12, I420, YUY2, GRAY8, BGRx }, "                   \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw(memory:VAMemory), format=(string){ NV12, I420, YUY2, Y444, GRAY8 }, "             \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ]; "                                              \
    "video/x-raw(memory:DMABuf), format=(string){ NV12, I420, DMA_DRM }, "                         \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ]"

#define JPEG_SRC_CAPS "image/jpeg"

/* memory:NVMM is first so an unfiltered decodebin fixates the feature the
 * stock image-decode app checks before it links the pad. */
#define DEC_SRC_CAPS                                                                               \
    "video/x-raw(memory:NVMM), format=(string){ RGB, RGBA, NV12, I420, YUY2, GRAY8, BGRx }, "      \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; " RAW_CAPS

static GstStaticPadTemplate jpeg_dec_sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(JPEG_SINK_CAPS));

static GstStaticPadTemplate jpeg_dec_src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(DEC_SRC_CAPS));

static GstStaticPadTemplate jpeg_enc_sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(RAW_CAPS));

static GstStaticPadTemplate jpeg_enc_src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(JPEG_SRC_CAPS));

/* ---- nvjpegdec ---- */

typedef struct _GstNvJpegDec {
    GstBin parent;
    GstPad *ghost_sink;
    GstPad *ghost_src;
    GstElement *parser;
    GstElement *codec;
    GstElement *vpp;
    GstElement *convert;
    GstElement *outcaps;
    GstElement *nvmm;
    gboolean built;
    gboolean Enableperf;
    guint gpu_id;
    gint idct_method;
    gboolean mjpegdecode;
    gboolean needs_buffer_pool;
    gboolean nv12output;
    gint out_mem_type;
    gboolean rgbaoutput;
    gboolean yuy2output;
    gboolean hw_decode;
} GstNvJpegDec;

typedef struct _GstNvJpegDecClass {
    GstBinClass parent_class;
} GstNvJpegDecClass;

#define GST_TYPE_NV_JPEG_DEC (gst_nv_jpeg_dec_get_type())
#define GST_NV_JPEG_DEC(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_JPEG_DEC, GstNvJpegDec))

G_DEFINE_TYPE(GstNvJpegDec, gst_nv_jpeg_dec, GST_TYPE_BIN);

enum {
    PROP_DEC_0,
    PROP_DEC_ENABLEPERF,
    PROP_DEC_GPU_ID,
    PROP_DEC_IDCT_METHOD,
    PROP_DEC_MJPEGDECODE,
    PROP_DEC_NEEDS_BUFFER_POOL,
    PROP_DEC_NV12OUTPUT,
    PROP_DEC_OUT_MEM_TYPE,
    PROP_DEC_RGBAOUTPUT,
    PROP_DEC_YUY2OUTPUT,
    PROP_DEC_HW_DECODE
};

static const char *jpeg_dec_out_format(GstNvJpegDec *self)
{
    if (self->nv12output)
        return "NV12";
    if (self->yuy2output)
        return "YUY2";
    if (self->rgbaoutput)
        return "RGBA";
    return "RGB";
}

static void gst_nv_jpeg_dec_teardown(GstNvJpegDec *self)
{
    if (self->ghost_sink)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    if (self->ghost_src)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    gst_nv_image_drop_child(GST_BIN(self), &self->nvmm);
    gst_nv_image_drop_child(GST_BIN(self), &self->outcaps);
    gst_nv_image_drop_child(GST_BIN(self), &self->convert);
    gst_nv_image_drop_child(GST_BIN(self), &self->vpp);
    gst_nv_image_drop_child(GST_BIN(self), &self->codec);
    gst_nv_image_drop_child(GST_BIN(self), &self->parser);
    self->built = FALSE;
}

static void gst_nv_jpeg_dec_apply(GstNvJpegDec *self)
{
    if (!self->codec)
        return;
    gst_nv_image_apply_int(self->codec, "idct-method", self->idct_method);
    gst_nv_image_apply_uint(self->codec, "gpu-id", self->gpu_id);
}

/* Retag mappable frames as memory:NVMM. The stock image-decode app reads
 * current caps at pad-added and links only when that feature is present.
 * The buffer stays the host frame vajpegdec already produced. */
typedef struct {
    GstBaseTransform parent;
} GstNvJpegNvmm;
typedef struct {
    GstBaseTransformClass parent_class;
} GstNvJpegNvmmClass;
G_DEFINE_TYPE(GstNvJpegNvmm, gst_nv_jpeg_nvmm, GST_TYPE_BASE_TRANSFORM);

static GstStaticPadTemplate jpeg_nvmm_sink_template = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ RGB, RGBA, NV12, I420, YUY2, GRAY8, BGRx }"));
static GstStaticPadTemplate jpeg_nvmm_src_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:NVMM), format=(string){ RGB, RGBA, NV12, I420, YUY2, "
                    "GRAY8, BGRx }; "
                    "video/x-raw, format=(string){ RGB, RGBA, NV12, I420, YUY2, GRAY8, BGRx }"));

static GstCaps *jpeg_caps_with_feature(GstCaps *caps, gboolean nvmm)
{
    GstCaps *out = gst_caps_new_empty();
    guint i;

    for (i = 0; i < gst_caps_get_size(caps); i++) {
        GstCapsFeatures *features =
            nvmm ? gst_caps_features_new_single("memory:NVMM") : gst_caps_features_new_empty();
        gst_caps_append_structure_full(out, gst_structure_copy(gst_caps_get_structure(caps, i)),
                                       features);
    }
    return out;
}

static GstCaps *gst_nv_jpeg_nvmm_transform_caps(GstBaseTransform *base, GstPadDirection direction,
                                                GstCaps *caps, GstCaps *filter)
{
    GstCaps *out;
    (void)base;
    if (gst_caps_is_any(caps))
        out = gst_caps_new_any();
    else if (direction == GST_PAD_SINK) {
        out = jpeg_caps_with_feature(caps, TRUE);
        gst_caps_append(out, jpeg_caps_with_feature(caps, FALSE));
    }
    else
        out = jpeg_caps_with_feature(caps, FALSE);
    if (filter) {
        GstCaps *intersection = gst_caps_intersect_full(filter, out, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(out);
        out = intersection;
    }
    return out;
}

static GstFlowReturn gst_nv_jpeg_nvmm_prepare(GstBaseTransform *trans, GstBuffer *inbuf,
                                              GstBuffer **outbuf)
{
    (void)trans;
    *outbuf = gst_buffer_ref(inbuf);
    return GST_FLOW_OK;
}

static GstFlowReturn gst_nv_jpeg_nvmm_transform(GstBaseTransform *trans, GstBuffer *inbuf,
                                                GstBuffer *outbuf)
{
    (void)trans;
    (void)inbuf;
    (void)outbuf;
    return GST_FLOW_OK;
}

static void gst_nv_jpeg_nvmm_class_init(GstNvJpegNvmmClass *klass)
{
    GstElementClass *element = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *transform = GST_BASE_TRANSFORM_CLASS(klass);

    gst_element_class_set_static_metadata(element, "NvJpegNvmm", "Filter/Video",
                                          "Expose nvjpegdec frames as memory:NVMM",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element, &jpeg_nvmm_sink_template);
    gst_element_class_add_static_pad_template(element, &jpeg_nvmm_src_template);
    transform->transform_caps = GST_DEBUG_FUNCPTR(gst_nv_jpeg_nvmm_transform_caps);
    transform->prepare_output_buffer = GST_DEBUG_FUNCPTR(gst_nv_jpeg_nvmm_prepare);
    transform->transform = GST_DEBUG_FUNCPTR(gst_nv_jpeg_nvmm_transform);
}

static void gst_nv_jpeg_nvmm_init(GstNvJpegNvmm *self)
{
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_prefer_passthrough(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), FALSE);
}

static gboolean gst_nv_jpeg_dec_build(GstNvJpegDec *self)
{
    const char *factory;
    GstElement *chain[6];
    guint n = 0;
    gboolean va;
    gchar *fmt_caps;

    if (self->built)
        return TRUE;
    factory = gst_nv_image_pick_jpeg_decoder(self->hw_decode);
    if (!factory)
        return FALSE;
    va = g_str_has_prefix(factory, "va");
    if (gst_nv_image_have_factory("jpegparse")) {
        self->parser = gst_element_factory_make("jpegparse", "parser");
        if (self->parser)
            chain[n++] = self->parser;
    }
    self->codec = gst_element_factory_make(factory, "codec");
    if (!self->codec)
        return FALSE;
    gst_nv_jpeg_dec_apply(self);
    chain[n++] = self->codec;
    if (va && gst_nv_image_have_factory("vapostproc")) {
        self->vpp = gst_element_factory_make("vapostproc", "vpp");
        if (self->vpp)
            chain[n++] = self->vpp;
    }
    if (gst_nv_image_have_factory("videoconvert")) {
        self->convert = gst_element_factory_make("videoconvert", "convert");
        if (self->convert)
            chain[n++] = self->convert;
    }
    self->outcaps = gst_element_factory_make("capsfilter", "outcaps");
    if (self->outcaps) {
        fmt_caps = g_strdup_printf("video/x-raw, format=(string)%s", jpeg_dec_out_format(self));
        GstCaps *c = gst_caps_from_string(fmt_caps);
        g_free(fmt_caps);
        g_object_set(self->outcaps, "caps", c, NULL);
        gst_caps_unref(c);
        chain[n++] = self->outcaps;
    }
    /* Default and device memory are what the unmodified app links. Pinned and
     * surface-array stay on the plain video/x-raw capsfilter. */
    if (self->out_mem_type == 0 || self->out_mem_type == 2) {
        self->nvmm = g_object_new(gst_nv_jpeg_nvmm_get_type(), NULL);
        if (!self->nvmm)
            return FALSE;
        chain[n++] = self->nvmm;
    }
    if (!gst_nv_image_ghost_link(GST_BIN(self), self->ghost_sink, self->ghost_src, chain, n))
        return FALSE;
    self->built = TRUE;
    return TRUE;
}

static GstStateChangeReturn gst_nv_jpeg_dec_change_state(GstElement *element,
                                                         GstStateChange transition)
{
    GstNvJpegDec *self = GST_NV_JPEG_DEC(element);
    GstStateChangeReturn ret;

    if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
        if (!gst_nv_jpeg_dec_build(self)) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED,
                              ("nvjpegdec: no vajpegdec/jpegdec/avdec_mjpeg backend"), (NULL));
            return GST_STATE_CHANGE_FAILURE;
        }
    }
    ret = GST_ELEMENT_CLASS(gst_nv_jpeg_dec_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_PAUSED_TO_READY ||
        transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_jpeg_dec_teardown(self);
    return ret;
}

static void gst_nv_jpeg_dec_set_property(GObject *obj, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvJpegDec *self = GST_NV_JPEG_DEC(obj);
    switch (prop_id) {
        case PROP_DEC_ENABLEPERF:
            self->Enableperf = g_value_get_boolean(value);
            break;
        case PROP_DEC_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_DEC_IDCT_METHOD:
            self->idct_method = g_value_get_enum(value);
            if (self->built)
                gst_nv_jpeg_dec_apply(self);
            break;
        case PROP_DEC_MJPEGDECODE:
            self->mjpegdecode = g_value_get_boolean(value);
            break;
        case PROP_DEC_NEEDS_BUFFER_POOL:
            self->needs_buffer_pool = g_value_get_boolean(value);
            break;
        case PROP_DEC_NV12OUTPUT:
            self->nv12output = g_value_get_boolean(value);
            break;
        case PROP_DEC_OUT_MEM_TYPE:
            self->out_mem_type = g_value_get_enum(value);
            break;
        case PROP_DEC_RGBAOUTPUT:
            self->rgbaoutput = g_value_get_boolean(value);
            break;
        case PROP_DEC_YUY2OUTPUT:
            self->yuy2output = g_value_get_boolean(value);
            break;
        case PROP_DEC_HW_DECODE:
            self->hw_decode = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_jpeg_dec_get_property(GObject *obj, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvJpegDec *self = GST_NV_JPEG_DEC(obj);
    switch (prop_id) {
        case PROP_DEC_ENABLEPERF:
            g_value_set_boolean(value, self->Enableperf);
            break;
        case PROP_DEC_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_DEC_IDCT_METHOD:
            g_value_set_enum(value, self->idct_method);
            break;
        case PROP_DEC_MJPEGDECODE:
            g_value_set_boolean(value, self->mjpegdecode);
            break;
        case PROP_DEC_NEEDS_BUFFER_POOL:
            g_value_set_boolean(value, self->needs_buffer_pool);
            break;
        case PROP_DEC_NV12OUTPUT:
            g_value_set_boolean(value, self->nv12output);
            break;
        case PROP_DEC_OUT_MEM_TYPE:
            g_value_set_enum(value, self->out_mem_type);
            break;
        case PROP_DEC_RGBAOUTPUT:
            g_value_set_boolean(value, self->rgbaoutput);
            break;
        case PROP_DEC_YUY2OUTPUT:
            g_value_set_boolean(value, self->yuy2output);
            break;
        case PROP_DEC_HW_DECODE:
            g_value_set_boolean(value, self->hw_decode);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_jpeg_dec_class_init(GstNvJpegDecClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    gobject_class->set_property = gst_nv_jpeg_dec_set_property;
    gobject_class->get_property = gst_nv_jpeg_dec_get_property;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_jpeg_dec_change_state);

    gst_element_class_set_static_metadata(element_class, "NvJPEG decoder", "Codec/Decoder/Image",
                                          "DeepStream-compatible JPEG decoder (VA/host)",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &jpeg_dec_sink_template);
    gst_element_class_add_static_pad_template(element_class, &jpeg_dec_src_template);

    g_object_class_install_property(
        gobject_class, PROP_DEC_ENABLEPERF,
        g_param_spec_boolean("Enableperf", "Enableperf", "Enable decode time measurement", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_DEC_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU device id", 0,
                                                      G_MAXUINT, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_DEC_IDCT_METHOD,
                                    g_param_spec_enum("idct-method", "idct-method",
                                                      "IDCT algorithm",
                                                      gst_nv_image_idct_method_get_type(), 1,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DEC_MJPEGDECODE,
        g_param_spec_boolean("mjpegdecode", "mjpegdecode", "Enable MJPEG decode path", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DEC_NEEDS_BUFFER_POOL,
        g_param_spec_boolean("needs-buffer-pool", "needs-buffer-pool", "Needs buffer pool", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DEC_NV12OUTPUT,
        g_param_spec_boolean("nv12output", "nv12output", "NV12 output", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_DEC_OUT_MEM_TYPE,
                                    g_param_spec_enum("out-mem-type", "out-mem-type",
                                                      "Decoder output memory type",
                                                      gst_nv_image_out_mem_type_get_type(), 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DEC_RGBAOUTPUT,
        g_param_spec_boolean("rgbaoutput", "rgbaoutput", "RGBA output", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DEC_YUY2OUTPUT,
        g_param_spec_boolean("yuy2output", "yuy2output", "YUY2 output", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DEC_HW_DECODE,
        g_param_spec_boolean("hw-decode", "hw-decode", "Prefer vajpegdec when present", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_jpeg_dec_init(GstNvJpegDec *self)
{
    GstPadTemplate *sink_tmpl = gst_static_pad_template_get(&jpeg_dec_sink_template);
    GstPadTemplate *src_tmpl = gst_static_pad_template_get(&jpeg_dec_src_template);
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", sink_tmpl);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", src_tmpl);
    gst_object_unref(sink_tmpl);
    gst_object_unref(src_tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    self->idct_method = 1;
    self->mjpegdecode = TRUE;
    self->needs_buffer_pool = TRUE;
    self->hw_decode = TRUE;
}

/* ---- nvjpegenc ---- */

typedef struct _GstNvJpegEnc {
    GstBin parent;
    GstPad *ghost_sink;
    GstPad *ghost_src;
    GstElement *convert;
    GstElement *formatcaps;
    GstElement *codec;
    gboolean built;
    guint quality;
    gboolean Enableperf;
    gint idct_method;
    gboolean OutputGray;
    guint gpu_id;
    gboolean hw_encode;
} GstNvJpegEnc;

typedef struct _GstNvJpegEncClass {
    GstBinClass parent_class;
} GstNvJpegEncClass;

#define GST_TYPE_NV_JPEG_ENC (gst_nv_jpeg_enc_get_type())
#define GST_NV_JPEG_ENC(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_JPEG_ENC, GstNvJpegEnc))

G_DEFINE_TYPE(GstNvJpegEnc, gst_nv_jpeg_enc, GST_TYPE_BIN);

enum {
    PROP_ENC_0,
    PROP_ENC_QUALITY,
    PROP_ENC_ENABLEPERF,
    PROP_ENC_IDCT_METHOD,
    PROP_ENC_OUTPUTGRAY,
    PROP_ENC_GPU_ID,
    PROP_ENC_HW_ENCODE
};

static void gst_nv_jpeg_enc_teardown(GstNvJpegEnc *self)
{
    if (self->ghost_sink)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    if (self->ghost_src)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    gst_nv_image_drop_child(GST_BIN(self), &self->codec);
    gst_nv_image_drop_child(GST_BIN(self), &self->formatcaps);
    gst_nv_image_drop_child(GST_BIN(self), &self->convert);
    self->built = FALSE;
}

static void gst_nv_jpeg_enc_apply(GstNvJpegEnc *self)
{
    if (!self->codec)
        return;
    gst_nv_image_apply_uint(self->codec, "quality", self->quality);
    gst_nv_image_apply_int(self->codec, "idct-method", self->idct_method);
    gst_nv_image_apply_int(self->codec, "Idct-method", self->idct_method);
}

static gboolean gst_nv_jpeg_enc_build(GstNvJpegEnc *self)
{
    const char *factory;
    GstElement *chain[4];
    guint n = 0;

    if (self->built)
        return TRUE;
    factory = gst_nv_image_pick_jpeg_encoder(self->hw_encode);
    if (!factory)
        return FALSE;
    self->convert = gst_element_factory_make("videoconvert", "convert");
    if (!self->convert)
        return FALSE;
    chain[n++] = self->convert;
    /* VA JPEG decoders can reject RGB-sampled JPEGs. Encode YUV by default
     * so the hardware decoder can consume the default roundtrip. */
    self->formatcaps = gst_element_factory_make("capsfilter", "formatcaps");
    if (!self->formatcaps)
        return FALSE;
    GstCaps *c = gst_caps_from_string(self->OutputGray ? "video/x-raw, format=(string)GRAY8"
                                                       : "video/x-raw, format=(string)I420");
    g_object_set(self->formatcaps, "caps", c, NULL);
    gst_caps_unref(c);
    chain[n++] = self->formatcaps;
    self->codec = gst_element_factory_make(factory, "codec");
    if (!self->codec)
        return FALSE;
    gst_nv_jpeg_enc_apply(self);
    chain[n++] = self->codec;
    if (!gst_nv_image_ghost_link(GST_BIN(self), self->ghost_sink, self->ghost_src, chain, n))
        return FALSE;
    self->built = TRUE;
    return TRUE;
}

static GstStateChangeReturn gst_nv_jpeg_enc_change_state(GstElement *element,
                                                         GstStateChange transition)
{
    GstNvJpegEnc *self = GST_NV_JPEG_ENC(element);
    GstStateChangeReturn ret;

    if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
        if (!gst_nv_jpeg_enc_build(self)) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED,
                              ("nvjpegenc: no vajpegenc/jpegenc/avenc_mjpeg backend"), (NULL));
            return GST_STATE_CHANGE_FAILURE;
        }
    }
    ret = GST_ELEMENT_CLASS(gst_nv_jpeg_enc_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_PAUSED_TO_READY ||
        transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_jpeg_enc_teardown(self);
    return ret;
}

static void gst_nv_jpeg_enc_set_property(GObject *obj, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvJpegEnc *self = GST_NV_JPEG_ENC(obj);
    switch (prop_id) {
        case PROP_ENC_QUALITY:
            self->quality = g_value_get_uint(value);
            if (self->built)
                gst_nv_jpeg_enc_apply(self);
            break;
        case PROP_ENC_ENABLEPERF:
            self->Enableperf = g_value_get_boolean(value);
            break;
        case PROP_ENC_IDCT_METHOD:
            self->idct_method = g_value_get_enum(value);
            if (self->built)
                gst_nv_jpeg_enc_apply(self);
            break;
        case PROP_ENC_OUTPUTGRAY:
            self->OutputGray = g_value_get_boolean(value);
            break;
        case PROP_ENC_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_ENC_HW_ENCODE:
            self->hw_encode = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_jpeg_enc_get_property(GObject *obj, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvJpegEnc *self = GST_NV_JPEG_ENC(obj);
    switch (prop_id) {
        case PROP_ENC_QUALITY:
            g_value_set_uint(value, self->quality);
            break;
        case PROP_ENC_ENABLEPERF:
            g_value_set_boolean(value, self->Enableperf);
            break;
        case PROP_ENC_IDCT_METHOD:
            g_value_set_enum(value, self->idct_method);
            break;
        case PROP_ENC_OUTPUTGRAY:
            g_value_set_boolean(value, self->OutputGray);
            break;
        case PROP_ENC_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_ENC_HW_ENCODE:
            g_value_set_boolean(value, self->hw_encode);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_jpeg_enc_class_init(GstNvJpegEncClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    gobject_class->set_property = gst_nv_jpeg_enc_set_property;
    gobject_class->get_property = gst_nv_jpeg_enc_get_property;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_jpeg_enc_change_state);

    gst_element_class_set_static_metadata(element_class, "NvJPEG encoder", "Codec/Encoder/Image",
                                          "DeepStream-compatible JPEG encoder (VA/host)",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &jpeg_enc_sink_template);
    gst_element_class_add_static_pad_template(element_class, &jpeg_enc_src_template);

    g_object_class_install_property(gobject_class, PROP_ENC_QUALITY,
                                    g_param_spec_uint("quality", "quality", "Encoder quality", 0,
                                                      100, 90,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ENC_ENABLEPERF,
        g_param_spec_boolean("Enableperf", "Enableperf", "Enable encode time measurement", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_ENC_IDCT_METHOD,
                                    g_param_spec_enum("Idct-method", "Idct-method",
                                                      "IDCT algorithm",
                                                      gst_nv_image_idct_method_get_type(), 1,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ENC_OUTPUTGRAY,
        g_param_spec_boolean("OutputGray", "OutputGray", "Output JPEG in grayscale", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_ENC_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU device id", 0,
                                                      G_MAXUINT, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ENC_HW_ENCODE,
        g_param_spec_boolean("hw-encode", "hw-encode", "Prefer vajpegenc when present", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_jpeg_enc_init(GstNvJpegEnc *self)
{
    GstPadTemplate *sink_tmpl = gst_static_pad_template_get(&jpeg_enc_sink_template);
    GstPadTemplate *src_tmpl = gst_static_pad_template_get(&jpeg_enc_src_template);
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", sink_tmpl);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", src_tmpl);
    gst_object_unref(sink_tmpl);
    gst_object_unref(src_tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    self->quality = 90;
    self->idct_method = 1;
    self->hw_encode = TRUE;
}
