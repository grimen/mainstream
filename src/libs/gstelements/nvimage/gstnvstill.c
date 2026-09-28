/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvimagedec / nvimageenc — still-image GstBin wraps (DS 9.1 names).
 *
 * JPEG via the same VA/host jpeg pick as nvjpeg*; PNG via pngdec/pngenc.
 * GREEN gst-nvimage is JPEG-only (CUDA nvjpeg); PNG is the portable extra.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvimage_priv.h"

#include <gst/video/video.h>
#include <string.h>

#define STILL_SINK_CAPS                                                                            \
    "image/jpeg; image/png; video/x-mjpeg, width=(int)[ 1, MAX ], height=(int)[ 1, MAX ]"

#define STILL_SRC_CAPS "image/jpeg; image/png"

#define RAW_CAPS                                                                                   \
    "video/x-raw, format=(string){ RGB, RGBA, NV12, I420, BGRx, GRAY8 }, "                         \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw(memory:VAMemory), format=(string){ NV12, I420, YUY2, Y444 }, "                    \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ]; "                                              \
    "video/x-raw(memory:DMABuf), format=(string){ NV12, I420, DMA_DRM }, "                         \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ]"

static GstStaticPadTemplate dec_sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(STILL_SINK_CAPS));

static GstStaticPadTemplate dec_src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(RAW_CAPS));

static GstStaticPadTemplate enc_sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(RAW_CAPS));

static GstStaticPadTemplate enc_src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(STILL_SRC_CAPS));

#define DEFAULT_ENCODED_SIZE (15u * 1024u * 1024u)

typedef enum { GST_NV_STILL_JPEG = 0, GST_NV_STILL_PNG } GstNvStillCodec;

/* ---- nvimagedec ---- */

typedef struct _GstNvImageDec {
    GstBin parent;
    /* Caps-driven child replacement must not overlap GstBin state iteration. */
    GRecMutex lifecycle_lock;
    GstPad *ghost_sink;
    GstPad *ghost_src;
    GstElement *parser;
    GstElement *codec;
    GstElement *vpp;
    GstElement *convert;
    GstElement *outcaps;
    gboolean built;
    GstNvStillCodec kind;
    guint gpu_id;
    gboolean needs_pool;
    gboolean hw_decode;
} GstNvImageDec;

typedef struct _GstNvImageDecClass {
    GstBinClass parent_class;
} GstNvImageDecClass;

#define GST_TYPE_NV_IMAGE_DEC (gst_nv_image_dec_get_type())
#define GST_NV_IMAGE_DEC(obj)                                                                      \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_IMAGE_DEC, GstNvImageDec))

G_DEFINE_TYPE(GstNvImageDec, gst_nv_image_dec, GST_TYPE_BIN);

enum { PROP_IDEC_0, PROP_IDEC_GPU_ID, PROP_IDEC_NEEDS_POOL, PROP_IDEC_HW_DECODE };

static gboolean gst_nv_image_dec_stop_child(GstNvImageDec *self, GstElement *child)
{
    GstState current = GST_STATE_VOID_PENDING;
    GstState pending = GST_STATE_VOID_PENDING;
    GstStateChangeReturn ret;

    if (!child)
        return TRUE;
    ret = gst_element_set_state(child, GST_STATE_NULL);
    if (ret == GST_STATE_CHANGE_FAILURE)
        return FALSE;
    ret = gst_element_get_state(child, &current, &pending, GST_CLOCK_TIME_NONE);
    if (ret == GST_STATE_CHANGE_FAILURE || current != GST_STATE_NULL ||
        pending != GST_STATE_VOID_PENDING) {
        GST_WARNING_OBJECT(self,
                           "could not stop child %s before removing it (state %s, pending %s)",
                           GST_ELEMENT_NAME(child), gst_element_state_get_name(current),
                           gst_element_state_get_name(pending));
        return FALSE;
    }
    return TRUE;
}

static gboolean gst_nv_image_dec_teardown(GstNvImageDec *self)
{
    /* Stop downstream first, and wait for asynchronous transitions before removal. */
    if (!gst_nv_image_dec_stop_child(self, self->outcaps) ||
        !gst_nv_image_dec_stop_child(self, self->convert) ||
        !gst_nv_image_dec_stop_child(self, self->vpp) ||
        !gst_nv_image_dec_stop_child(self, self->codec) ||
        !gst_nv_image_dec_stop_child(self, self->parser))
        return FALSE;
    if (self->ghost_sink)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    if (self->ghost_src)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    gst_nv_image_drop_child(GST_BIN(self), &self->outcaps);
    gst_nv_image_drop_child(GST_BIN(self), &self->convert);
    gst_nv_image_drop_child(GST_BIN(self), &self->vpp);
    gst_nv_image_drop_child(GST_BIN(self), &self->codec);
    gst_nv_image_drop_child(GST_BIN(self), &self->parser);
    self->built = FALSE;
    return TRUE;
}

static gboolean gst_nv_image_dec_build_locked(GstNvImageDec *self, GstNvStillCodec kind)
{
    const char *factory;
    const char *parser_name = NULL;
    GstElement *chain[5];
    guint n = 0;
    gboolean va = FALSE;

    if (self->built && self->kind == kind)
        return TRUE;
    if (self->built && !gst_nv_image_dec_teardown(self))
        return FALSE;

    if (kind == GST_NV_STILL_PNG) {
        factory = gst_nv_image_pick_png_decoder();
        parser_name = gst_nv_image_have_factory("pngparse") ? "pngparse" : NULL;
    }
    else {
        factory = gst_nv_image_pick_jpeg_decoder(self->hw_decode);
        parser_name = gst_nv_image_have_factory("jpegparse") ? "jpegparse" : NULL;
        va = factory && g_str_has_prefix(factory, "va");
    }
    if (!factory)
        return FALSE;
    if (parser_name) {
        self->parser = gst_element_factory_make(parser_name, "parser");
        if (self->parser)
            chain[n++] = self->parser;
    }
    self->codec = gst_element_factory_make(factory, "codec");
    if (!self->codec)
        return FALSE;
    gst_nv_image_apply_uint(self->codec, "gpu-id", self->gpu_id);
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
        GstCaps *c = gst_caps_from_string("video/x-raw, format=(string)RGB");
        g_object_set(self->outcaps, "caps", c, NULL);
        gst_caps_unref(c);
        chain[n++] = self->outcaps;
    }
    if (!gst_nv_image_ghost_link(GST_BIN(self), self->ghost_sink, self->ghost_src, chain, n))
        return FALSE;
    self->kind = kind;
    self->built = TRUE;
    return TRUE;
}

static gboolean gst_nv_image_dec_build(GstNvImageDec *self, GstNvStillCodec kind)
{
    gboolean ok;

    g_rec_mutex_lock(&self->lifecycle_lock);
    ok = gst_nv_image_dec_build_locked(self, kind);
    g_rec_mutex_unlock(&self->lifecycle_lock);
    return ok;
}

static GstNvStillCodec kind_from_caps(GstCaps *caps)
{
    const char *media;

    if (!caps || gst_caps_get_size(caps) == 0)
        return GST_NV_STILL_JPEG;
    media = gst_structure_get_name(gst_caps_get_structure(caps, 0));
    if (gst_nv_image_is_png_media(media))
        return GST_NV_STILL_PNG;
    return GST_NV_STILL_JPEG;
}

static GstNvStillCodec kind_from_bytes(const guint8 *data, gsize n)
{
    if (n >= 4 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4e && data[3] == 0x47)
        return GST_NV_STILL_PNG;
    return GST_NV_STILL_JPEG;
}

static GstPadProbeReturn dec_sink_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvImageDec *self = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
        if (event && GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
            GstCaps *caps = NULL;
            gst_event_parse_caps(event, &caps);
            if (!gst_nv_image_dec_build(self, kind_from_caps(caps))) {
                GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvimagedec: no jpeg/png decoder"),
                                  (NULL));
                return GST_PAD_PROBE_DROP;
            }
        }
        return GST_PAD_PROBE_OK;
    }
    if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) && !self->built) {
        GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
        GstMapInfo map;
        GstNvStillCodec kind = GST_NV_STILL_JPEG;
        if (buf && gst_buffer_map(buf, &map, GST_MAP_READ)) {
            kind = kind_from_bytes(map.data, map.size);
            gst_buffer_unmap(buf, &map);
        }
        if (!gst_nv_image_dec_build(self, kind)) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvimagedec: no jpeg/png decoder"), (NULL));
            return GST_PAD_PROBE_DROP;
        }
    }
    return GST_PAD_PROBE_OK;
}

static GstStateChangeReturn gst_nv_image_dec_change_state(GstElement *element,
                                                          GstStateChange transition)
{
    GstNvImageDec *self = GST_NV_IMAGE_DEC(element);
    GstStateChangeReturn ret;

    g_rec_mutex_lock(&self->lifecycle_lock);
    ret = GST_ELEMENT_CLASS(gst_nv_image_dec_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL && !gst_nv_image_dec_teardown(self))
        GST_WARNING_OBJECT(self, "decoder children were not fully stopped during teardown");
    g_rec_mutex_unlock(&self->lifecycle_lock);
    return ret;
}

static void gst_nv_image_dec_finalize(GObject *obj)
{
    GstNvImageDec *self = GST_NV_IMAGE_DEC(obj);

    g_rec_mutex_clear(&self->lifecycle_lock);
    G_OBJECT_CLASS(gst_nv_image_dec_parent_class)->finalize(obj);
}

static void gst_nv_image_dec_set_property(GObject *obj, guint prop_id, const GValue *value,
                                          GParamSpec *pspec)
{
    GstNvImageDec *self = GST_NV_IMAGE_DEC(obj);
    switch (prop_id) {
        case PROP_IDEC_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_IDEC_NEEDS_POOL:
            self->needs_pool = g_value_get_boolean(value);
            break;
        case PROP_IDEC_HW_DECODE:
            self->hw_decode = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_image_dec_get_property(GObject *obj, guint prop_id, GValue *value,
                                          GParamSpec *pspec)
{
    GstNvImageDec *self = GST_NV_IMAGE_DEC(obj);
    switch (prop_id) {
        case PROP_IDEC_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_IDEC_NEEDS_POOL:
            g_value_set_boolean(value, self->needs_pool);
            break;
        case PROP_IDEC_HW_DECODE:
            g_value_set_boolean(value, self->hw_decode);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_image_dec_class_init(GstNvImageDecClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    gobject_class->set_property = gst_nv_image_dec_set_property;
    gobject_class->get_property = gst_nv_image_dec_get_property;
    gobject_class->finalize = gst_nv_image_dec_finalize;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_image_dec_change_state);

    gst_element_class_set_static_metadata(element_class, "NvImage decoder", "Codec/Decoder/Image",
                                          "DeepStream-compatible JPEG/PNG still decoder",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &dec_sink_template);
    gst_element_class_add_static_pad_template(element_class, &dec_src_template);

    g_object_class_install_property(gobject_class, PROP_IDEC_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU device id", 0,
                                                      G_MAXUINT, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_IDEC_NEEDS_POOL,
        g_param_spec_boolean("needs-pool", "needs-pool", "Allocates buffer pool", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_IDEC_HW_DECODE,
        g_param_spec_boolean("hw-decode", "hw-decode", "Prefer vajpegdec for JPEG", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_image_dec_init(GstNvImageDec *self)
{
    GstPadTemplate *sink_tmpl = gst_static_pad_template_get(&dec_sink_template);
    GstPadTemplate *src_tmpl = gst_static_pad_template_get(&dec_src_template);
    g_rec_mutex_init(&self->lifecycle_lock);
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", sink_tmpl);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", src_tmpl);
    gst_object_unref(sink_tmpl);
    gst_object_unref(src_tmpl);
    gst_pad_add_probe(self->ghost_sink,
                      GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_BUFFER,
                      dec_sink_probe, self, NULL);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    self->needs_pool = TRUE;
    self->hw_decode = TRUE;
}

/* ---- nvimageenc ---- */

typedef struct _GstNvImageEnc {
    GstBin parent;
    GstPad *ghost_sink;
    GstPad *ghost_src;
    GstElement *convert;
    GstElement *codec;
    gboolean built;
    GstNvStillCodec kind;
    guint gpu_id;
    guint quality;
    guint encoded_size;
    gboolean hw_encode;
    gchar *codec_name;
} GstNvImageEnc;

typedef struct _GstNvImageEncClass {
    GstBinClass parent_class;
} GstNvImageEncClass;

#define GST_TYPE_NV_IMAGE_ENC (gst_nv_image_enc_get_type())
#define GST_NV_IMAGE_ENC(obj)                                                                      \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_IMAGE_ENC, GstNvImageEnc))

G_DEFINE_TYPE(GstNvImageEnc, gst_nv_image_enc, GST_TYPE_BIN);

enum {
    PROP_IENC_0,
    PROP_IENC_GPU_ID,
    PROP_IENC_QUALITY,
    PROP_IENC_ENCODED_SIZE,
    PROP_IENC_HW_ENCODE,
    PROP_IENC_CODEC
};

static GstNvStillCodec kind_from_codec_name(const char *name)
{
    if (name &&
        (g_ascii_strcasecmp(name, "png") == 0 || g_ascii_strcasecmp(name, "image/png") == 0))
        return GST_NV_STILL_PNG;
    return GST_NV_STILL_JPEG;
}

static gboolean codec_name_is_supported(const char *name)
{
    return name &&
           (g_ascii_strcasecmp(name, "jpeg") == 0 || g_ascii_strcasecmp(name, "image/jpeg") == 0 ||
            g_ascii_strcasecmp(name, "png") == 0 || g_ascii_strcasecmp(name, "image/png") == 0);
}

static GstNvStillCodec enc_kind_from_peer(GstNvImageEnc *self)
{
    GstCaps *peer;
    GstNvStillCodec kind = kind_from_codec_name(self->codec_name);

    if (kind == GST_NV_STILL_PNG)
        return kind;
    if (!self->ghost_src)
        return kind;
    peer = gst_pad_peer_query_caps(self->ghost_src, NULL);
    if (peer && !gst_caps_is_any(peer) && gst_caps_get_size(peer) > 0) {
        const char *media = gst_structure_get_name(gst_caps_get_structure(peer, 0));
        if (gst_nv_image_is_png_media(media))
            kind = GST_NV_STILL_PNG;
    }
    if (peer)
        gst_caps_unref(peer);
    return kind;
}

static void gst_nv_image_enc_teardown(GstNvImageEnc *self)
{
    if (self->ghost_sink)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    if (self->ghost_src)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    gst_nv_image_drop_child(GST_BIN(self), &self->codec);
    gst_nv_image_drop_child(GST_BIN(self), &self->convert);
    self->built = FALSE;
}

static void gst_nv_image_enc_apply(GstNvImageEnc *self)
{
    if (!self->codec)
        return;
    gst_nv_image_apply_uint(self->codec, "quality", self->quality);
    gst_nv_image_apply_uint(self->codec, "gpu-id", self->gpu_id);
    if (self->kind == GST_NV_STILL_PNG) {
        guint level = (self->quality >= 100) ? 0 : (9 - (self->quality * 9) / 100);
        gst_nv_image_apply_uint(self->codec, "compression-level", level);
    }
}

static gboolean gst_nv_image_enc_build(GstNvImageEnc *self)
{
    const char *factory;
    GstElement *chain[3];
    guint n = 0;
    GstNvStillCodec kind;

    kind = enc_kind_from_peer(self);
    if (self->built && self->kind == kind)
        return TRUE;
    if (self->built)
        gst_nv_image_enc_teardown(self);

    if (kind == GST_NV_STILL_PNG)
        factory = gst_nv_image_pick_png_encoder();
    else
        factory = gst_nv_image_pick_jpeg_encoder(self->hw_encode);
    if (!factory)
        return FALSE;
    if (gst_nv_image_have_factory("videoconvert")) {
        self->convert = gst_element_factory_make("videoconvert", "convert");
        if (self->convert)
            chain[n++] = self->convert;
    }
    self->codec = gst_element_factory_make(factory, "codec");
    if (!self->codec)
        return FALSE;
    self->kind = kind;
    gst_nv_image_enc_apply(self);
    chain[n++] = self->codec;
    if (!gst_nv_image_ghost_link(GST_BIN(self), self->ghost_sink, self->ghost_src, chain, n))
        return FALSE;
    self->built = TRUE;
    return TRUE;
}

static GstStateChangeReturn gst_nv_image_enc_change_state(GstElement *element,
                                                          GstStateChange transition)
{
    GstNvImageEnc *self = GST_NV_IMAGE_ENC(element);
    GstStateChangeReturn ret;

    if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
        if (!codec_name_is_supported(self->codec_name)) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvimageenc: unsupported still codec"),
                              ("codec=%s", self->codec_name ? self->codec_name : "(null)"));
            return GST_STATE_CHANGE_FAILURE;
        }
        if (!gst_nv_image_enc_build(self)) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvimageenc: no jpeg/png encoder backend"),
                              (NULL));
            return GST_STATE_CHANGE_FAILURE;
        }
    }
    ret = GST_ELEMENT_CLASS(gst_nv_image_enc_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_image_enc_teardown(self);
    return ret;
}

static void gst_nv_image_enc_set_property(GObject *obj, guint prop_id, const GValue *value,
                                          GParamSpec *pspec)
{
    GstNvImageEnc *self = GST_NV_IMAGE_ENC(obj);
    switch (prop_id) {
        case PROP_IENC_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_IENC_QUALITY:
            self->quality = g_value_get_uint(value);
            if (self->built)
                gst_nv_image_enc_apply(self);
            break;
        case PROP_IENC_ENCODED_SIZE:
            self->encoded_size = g_value_get_uint(value);
            break;
        case PROP_IENC_HW_ENCODE:
            self->hw_encode = g_value_get_boolean(value);
            break;
        case PROP_IENC_CODEC:
            g_free(self->codec_name);
            self->codec_name = g_value_dup_string(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_image_enc_get_property(GObject *obj, guint prop_id, GValue *value,
                                          GParamSpec *pspec)
{
    GstNvImageEnc *self = GST_NV_IMAGE_ENC(obj);
    switch (prop_id) {
        case PROP_IENC_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_IENC_QUALITY:
            g_value_set_uint(value, self->quality);
            break;
        case PROP_IENC_ENCODED_SIZE:
            g_value_set_uint(value, self->encoded_size);
            break;
        case PROP_IENC_HW_ENCODE:
            g_value_set_boolean(value, self->hw_encode);
            break;
        case PROP_IENC_CODEC:
            g_value_set_string(value, self->codec_name);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_image_enc_finalize(GObject *obj)
{
    GstNvImageEnc *self = GST_NV_IMAGE_ENC(obj);
    g_free(self->codec_name);
    G_OBJECT_CLASS(gst_nv_image_enc_parent_class)->finalize(obj);
}

static void gst_nv_image_enc_class_init(GstNvImageEncClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    gobject_class->set_property = gst_nv_image_enc_set_property;
    gobject_class->get_property = gst_nv_image_enc_get_property;
    gobject_class->finalize = gst_nv_image_enc_finalize;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_image_enc_change_state);

    gst_element_class_set_static_metadata(element_class, "NvImage encoder", "Codec/Encoder/Image",
                                          "DeepStream-compatible JPEG/PNG still encoder",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &enc_sink_template);
    gst_element_class_add_static_pad_template(element_class, &enc_src_template);

    g_object_class_install_property(gobject_class, PROP_IENC_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU device id", 0,
                                                      G_MAXUINT, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_IENC_QUALITY,
                                    g_param_spec_uint("quality", "quality", "Encoder quality", 0,
                                                      100, 90,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_IENC_ENCODED_SIZE,
                                    g_param_spec_uint("encoded-size", "encoded-size",
                                                      "Encoded output buffer size", 0, G_MAXUINT,
                                                      DEFAULT_ENCODED_SIZE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_IENC_HW_ENCODE,
        g_param_spec_boolean("hw-encode", "hw-encode", "Prefer vajpegenc for JPEG", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_IENC_CODEC,
        g_param_spec_string("codec", "codec", "Still codec: jpeg or png", "jpeg",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static GstPadProbeReturn gst_nv_image_enc_size_probe(GstPad *pad, GstPadProbeInfo *info,
                                                     gpointer user)
{
    GstNvImageEnc *self = user;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    gsize size;
    (void)pad;
    if (!buffer)
        return GST_PAD_PROBE_OK;
    size = gst_buffer_get_size(buffer);
    if (size <= self->encoded_size)
        return GST_PAD_PROBE_OK;
    GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Encoded image exceeds encoded-size limit"),
                      ("required=%" G_GSIZE_FORMAT ", limit=%u", size, self->encoded_size));
    return GST_PAD_PROBE_DROP;
}

static void gst_nv_image_enc_init(GstNvImageEnc *self)
{
    GstPadTemplate *sink_tmpl = gst_static_pad_template_get(&enc_sink_template);
    GstPadTemplate *src_tmpl = gst_static_pad_template_get(&enc_src_template);
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", sink_tmpl);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", src_tmpl);
    gst_object_unref(sink_tmpl);
    gst_object_unref(src_tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_pad_add_probe(self->ghost_src, GST_PAD_PROBE_TYPE_BUFFER, gst_nv_image_enc_size_probe, self,
                      NULL);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    self->quality = 90;
    self->encoded_size = DEFAULT_ENCODED_SIZE;
    self->hw_encode = TRUE;
    self->codec_name = g_strdup("jpeg");
}
