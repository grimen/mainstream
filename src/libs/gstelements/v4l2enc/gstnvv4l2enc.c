/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvv4l2h264enc / nvv4l2h265enc / nvv4l2h26xenc — clean-room GstBin
 * matching the DS 9.1 gst-nvvideo4linux2 encoder contract.
 *
 * Backends: vapostproc ! vah264enc/vah265enc (hw-encode=true, VAMemory
 * NV12 — not host videoconvert), else nvvideoconvert ! videoconvert !
 * x264enc/x265enc, else dummy Annex-B bytestream that still negotiates
 * coded caps.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvv4l2enc.h"

#include <gst/video/video.h>
#include <gst/video/video-event.h>
#include <math.h>
#include <string.h>

#define RAW_CAPS                                                                                   \
    "video/x-raw, format=(string){ NV12, I420, RGBA, BGRx }, "                                     \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw(memory:DMABuf), format=(string){ NV12, I420, RGBA, BGRx, DMA_DRM }, "             \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw(memory:VAMemory), format=(string){ NV12, I420, RGBA, BGRx }, "                    \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw(memory:NVMM), format=(string){ NV12, I420, RGBA, BGRx }, "                        \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]"

#define H264_CAPS "video/x-h264, stream-format=(string)byte-stream, alignment=(string)au"
#define H265_CAPS "video/x-h265, stream-format=(string)byte-stream, alignment=(string)au"

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(RAW_CAPS));

static GstStaticPadTemplate src_h264_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(H264_CAPS));

static GstStaticPadTemplate src_h265_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(H265_CAPS));

static GstStaticPadTemplate src_h26x_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(H264_CAPS "; " H265_CAPS));

static GstStaticPadTemplate dummy_src_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(H264_CAPS "; " H265_CAPS));

typedef enum {
    GST_NV_V4L2_ENC_CODEC_H264 = 0,
    GST_NV_V4L2_ENC_CODEC_H265,
    GST_NV_V4L2_ENC_CODEC_H26X
} GstNvV4l2EncCodec;

/* ---- dummy bytestream encoder (internal; no factory) ---- */

typedef struct _GstNvV4l2DummyEnc {
    GstElement parent;
    GstPad *sinkpad;
    GstPad *srcpad;
    GstNvV4l2EncCodec codec;
    GstVideoInfo info;
} GstNvV4l2DummyEnc;

typedef struct _GstNvV4l2DummyEncClass {
    GstElementClass parent_class;
} GstNvV4l2DummyEncClass;

#define GST_TYPE_NV_V4L2_DUMMY_ENC (gst_nv_v4l2_dummy_enc_get_type())
#define GST_NV_V4L2_DUMMY_ENC(obj)                                                                 \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_V4L2_DUMMY_ENC, GstNvV4l2DummyEnc))

G_DEFINE_TYPE(GstNvV4l2DummyEnc, gst_nv_v4l2_dummy_enc, GST_TYPE_ELEMENT);

/* Structural Annex-B AUs (not goldens). Enough to carry caps + buffers. */
static const guint8 k_h264_au[] = {
    0x00, 0x00, 0x00, 0x01, 0x09, 0xf0, 0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xda, 0x05,
    0x82, 0x17, 0x84, 0x42, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00, 0x03, 0x00, 0x79, 0x08, 0x00,
    0x00, 0x00, 0x01, 0x68, 0xce, 0x31, 0x12, 0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x80, 0x20, 0x00,
};

static const guint8 k_h265_au[] = {
    0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03,
    0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x5d, 0xac, 0x09, 0x00, 0x00, 0x00,
    0x01, 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00,
    0x00, 0x03, 0x00, 0x5d, 0xa0, 0x02, 0x80, 0x80, 0x2d, 0x16, 0x59, 0x59, 0xa4, 0x93, 0x2b,
    0xc0, 0x5d, 0xc0, 0x68, 0x7c, 0xae, 0x01, 0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xc1, 0x72,
    0xb4, 0x62, 0x40, 0x00, 0x00, 0x00, 0x01, 0x26, 0x01, 0xaf, 0x08, 0x00,
};

static GstCaps *dummy_coded_caps(GstNvV4l2DummyEnc *self)
{
    const char *mime =
        (self->codec == GST_NV_V4L2_ENC_CODEC_H265) ? "video/x-h265" : "video/x-h264";
    gint w = GST_VIDEO_INFO_WIDTH(&self->info);
    gint h = GST_VIDEO_INFO_HEIGHT(&self->info);
    gint fps_n = GST_VIDEO_INFO_FPS_N(&self->info);
    gint fps_d = GST_VIDEO_INFO_FPS_D(&self->info);
    if (w <= 0)
        w = 16;
    if (h <= 0)
        h = 16;
    if (fps_n <= 0 || fps_d <= 0) {
        fps_n = 30;
        fps_d = 1;
    }
    return gst_caps_new_simple(mime, "stream-format", G_TYPE_STRING, "byte-stream", "alignment",
                               G_TYPE_STRING, "au", "width", G_TYPE_INT, w, "height", G_TYPE_INT, h,
                               "framerate", GST_TYPE_FRACTION, fps_n, fps_d, NULL);
}

static gboolean dummy_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GstNvV4l2DummyEnc *self = GST_NV_V4L2_DUMMY_ENC(parent);
    if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
        GstCaps *caps = NULL;
        gst_event_parse_caps(event, &caps);
        if (!caps || !gst_video_info_from_caps(&self->info, caps))
            gst_video_info_set_format(&self->info, GST_VIDEO_FORMAT_I420, 16, 16);
        GstCaps *out = dummy_coded_caps(self);
        gboolean ok = gst_pad_set_caps(self->srcpad, out);
        gst_caps_unref(out);
        gst_event_unref(event);
        return ok;
    }
    return gst_pad_event_default(pad, parent, event);
}

static GstFlowReturn dummy_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GstNvV4l2DummyEnc *self = GST_NV_V4L2_DUMMY_ENC(parent);
    const guint8 *au = k_h264_au;
    gsize au_size = sizeof(k_h264_au);
    (void)pad;
    if (self->codec == GST_NV_V4L2_ENC_CODEC_H265) {
        au = k_h265_au;
        au_size = sizeof(k_h265_au);
    }
    if (!gst_pad_has_current_caps(self->srcpad)) {
        GstCaps *out = dummy_coded_caps(self);
        gst_pad_set_caps(self->srcpad, out);
        gst_caps_unref(out);
    }
    GstBuffer *out = gst_buffer_new_memdup(au, au_size);
    GST_BUFFER_PTS(out) = GST_BUFFER_PTS(buf);
    GST_BUFFER_DTS(out) = GST_BUFFER_DTS(buf);
    GST_BUFFER_DURATION(out) = GST_BUFFER_DURATION(buf);
    gst_buffer_unref(buf);
    return gst_pad_push(self->srcpad, out);
}

static void gst_nv_v4l2_dummy_enc_class_init(GstNvV4l2DummyEncClass *klass)
{
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    gst_element_class_set_static_metadata(
        element_class, "nvv4l2 dummy encoder", "Codec/Encoder/Video",
        "Internal dummy H.264/H.265 bytestream", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &dummy_src_template);
}

static void gst_nv_v4l2_dummy_enc_init(GstNvV4l2DummyEnc *self)
{
    gst_video_info_init(&self->info);
    self->codec = GST_NV_V4L2_ENC_CODEC_H264;
    self->sinkpad = gst_pad_new_from_static_template(&sink_template, "sink");
    gst_pad_set_chain_function(self->sinkpad, GST_DEBUG_FUNCPTR(dummy_chain));
    gst_pad_set_event_function(self->sinkpad, GST_DEBUG_FUNCPTR(dummy_sink_event));
    GST_PAD_SET_PROXY_ALLOCATION(self->sinkpad);
    gst_element_add_pad(GST_ELEMENT(self), self->sinkpad);
    self->srcpad = gst_pad_new_from_static_template(&dummy_src_template, "src");
    gst_element_add_pad(GST_ELEMENT(self), self->srcpad);
}

/* ---- public encoder bin ---- */

typedef struct _GstNvV4l2Enc GstNvV4l2Enc;
typedef struct _GstNvV4l2EncClass GstNvV4l2EncClass;

struct _GstNvV4l2EncClass {
    GstBinClass parent_class;
    GstNvV4l2EncCodec codec;
};

struct _GstNvV4l2Enc {
    GstBin parent;
    GstNvV4l2EncCodec codec;
    GstNvV4l2EncCodec effective;
    GstPad *ghost_sink;
    GstPad *ghost_src;
    GstElement *nvc;
    GstElement *vc;
    GstElement *vapost;
    GstElement *encoder;
    GstElement *outcaps;
    gboolean built;
    gboolean dummy;

    guint aq;
    gboolean bit_packetization;
    guint bitrate;
    gint capture_io_mode;
    gchar *constqp;
    gboolean copy_meta;
    gboolean copy_timestamp;
    gint control_rate;
    gint cq;
    gboolean disable_cabac;
    gboolean enable_lossless;
    gboolean enable_mv_buffer_meta;
    gboolean enable_twopass_cbr;
    gboolean extended_colorformat;
    gboolean force_idr;
    gboolean force_intra;
    guint gpu_id;
    guint idrinterval;
    guint iframeinterval;
    gchar *initqp;
    gboolean insert_aud;
    gboolean insert_sps_pps;
    gboolean insert_vui;
    gchar *intra_refresh;
    guint maxbitrate;
    gboolean maxperf_enable;
    gboolean measure_encoder_latency;
    guint num_b_frames;
    guint num_ref_frames;
    gint output_io_mode;
    guint peak_bitrate;
    guint poc_type;
    guint preset_id;
    gint preset_level;
    gint profile;
    gchar *qp_range;
    guint quant_b_frames;
    guint quant_i_frames;
    guint quant_p_frames;
    gboolean ratecontrol_enable;
    guint64 slice_header_spacing;
    guint slice_intra_refresh_interval;
    gboolean temporalaq;
    gint tuning_info_id;
    guint vbvbufsize;
    guint vbvinit;
    guint vbv_size;
    gboolean hw_encode;
    guint noop_logged;
    /* VA encoder timeline: the input segment and the offset the encoder adds. */
    GstSegment va_in_segment;
    gboolean va_have_in_segment;
    GstClockTime va_shift;
    gulong va_sink_probe;
    gulong va_src_probe;
    gboolean va_coded; /* this session has put out a frame */
};

#define GST_TYPE_NV_V4L2_ENC (gst_nv_v4l2_enc_get_type())
#define GST_NV_V4L2_ENC(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_V4L2_ENC, GstNvV4l2Enc))
#define GST_NV_V4L2_ENC_CLASS(klass)                                                               \
    (G_TYPE_CHECK_CLASS_CAST((klass), GST_TYPE_NV_V4L2_ENC, GstNvV4l2EncClass))
#define GST_NV_V4L2_ENC_GET_CLASS(obj)                                                             \
    (G_TYPE_INSTANCE_GET_CLASS((obj), GST_TYPE_NV_V4L2_ENC, GstNvV4l2EncClass))

G_DEFINE_ABSTRACT_TYPE(GstNvV4l2Enc, gst_nv_v4l2_enc, GST_TYPE_BIN);

typedef struct _GstNvV4l2H264Enc {
    GstNvV4l2Enc parent;
} GstNvV4l2H264Enc;
typedef struct _GstNvV4l2H264EncClass {
    GstNvV4l2EncClass parent_class;
} GstNvV4l2H264EncClass;
typedef struct _GstNvV4l2H265Enc {
    GstNvV4l2Enc parent;
} GstNvV4l2H265Enc;
typedef struct _GstNvV4l2H265EncClass {
    GstNvV4l2EncClass parent_class;
} GstNvV4l2H265EncClass;
typedef struct _GstNvV4l2H26xEnc {
    GstNvV4l2Enc parent;
} GstNvV4l2H26xEnc;
typedef struct _GstNvV4l2H26xEncClass {
    GstNvV4l2EncClass parent_class;
} GstNvV4l2H26xEncClass;

G_DEFINE_TYPE(GstNvV4l2H264Enc, gst_nv_v4l2_h264_enc, GST_TYPE_NV_V4L2_ENC);
G_DEFINE_TYPE(GstNvV4l2H265Enc, gst_nv_v4l2_h265_enc, GST_TYPE_NV_V4L2_ENC);
G_DEFINE_TYPE(GstNvV4l2H26xEnc, gst_nv_v4l2_h26x_enc, GST_TYPE_NV_V4L2_ENC);

#define GST_CAT_DEFAULT gst_nv_v4l2_enc_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_v4l2_enc_debug);

enum {
    PROP_0,
    PROP_AQ,
    PROP_BIT_PACKETIZATION,
    PROP_BITRATE,
    PROP_CAPTURE_IO_MODE,
    PROP_CONSTQP,
    PROP_COPY_META,
    PROP_COPY_TIMESTAMP,
    PROP_CONTROL_RATE,
    PROP_CQ,
    PROP_DISABLE_CABAC,
    PROP_ENABLE_LOSSLESS,
    PROP_ENABLE_MV_BUFFER_META,
    PROP_ENABLE_TWOPASS_CBR,
    PROP_EXTENDED_COLORFORMAT,
    PROP_FORCE_IDR,
    PROP_FORCE_INTRA,
    PROP_GPU_ID,
    PROP_IDRINTERVAL,
    PROP_IFRAMEINTERVAL,
    PROP_INITQP,
    PROP_INSERT_AUD,
    PROP_INSERT_SPS_PPS,
    PROP_INSERT_VUI,
    PROP_INTRA_REFRESH,
    PROP_MAXBITRATE,
    PROP_MAXPERF_ENABLE,
    PROP_MEASURE_ENCODER_LATENCY,
    PROP_NUM_B_FRAMES,
    PROP_NUM_REF_FRAMES,
    PROP_OUTPUT_IO_MODE,
    PROP_PEAK_BITRATE,
    PROP_POC_TYPE,
    PROP_PRESET_ID,
    PROP_PRESET_LEVEL,
    PROP_PROFILE,
    PROP_PROFILE_ALIAS,
    PROP_QP_RANGE,
    PROP_QUANT_B_FRAMES,
    PROP_QUANT_I_FRAMES,
    PROP_QUANT_P_FRAMES,
    PROP_RATECONTROL_ENABLE,
    PROP_SLICE_HEADER_SPACING,
    PROP_SLICE_INTRA_REFRESH_INTERVAL,
    PROP_TEMPORALAQ,
    PROP_TUNING_INFO_ID,
    PROP_VBVBUFSIZE,
    PROP_VBVINIT,
    PROP_VBV_SIZE,
    PROP_HW_ENCODE
};

#define DEFAULT_BITRATE 4000000u
#define DEFAULT_IFRAME 30u
#define DEFAULT_IDR 256u
#define DEFAULT_CONTROL_RATE 1
#define DEFAULT_PRESET_LEVEL 1
#define DEFAULT_TUNING 2
#define DEFAULT_VBV_SIZE 4000000u
#define DEFAULT_QUANT G_MAXUINT
#define DEFAULT_NUM_REF 1u
#define DEFAULT_POC 1u
#define DEFAULT_PRESET_ID 1u

static GType io_mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "auto", "auto"},
                                        {2, "mmap", "mmap"},
                                        {5, "dmabuf-import", "dmabuf-import"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvV4l2IOMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType control_rate_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "variable_bitrate", "variable_bitrate"},
                                        {1, "constant_bitrate", "constant_bitrate"},
                                        {2, "constantQP", "constantQP"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstV4l2VideoEncRateControlType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType preset_level_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "DisablePreset", "DisablePreset"}, {1, "UltraFastPreset", "UltraFastPreset"},
        {2, "FastPreset", "FastPreset"},       {3, "MediumPreset", "MediumPreset"},
        {4, "SlowPreset", "SlowPreset"},       {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstV4L2VideoEncHwPreset", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType profile_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Baseline (H.264) / Main (H.265)", "Baseline"},
                                        {1, "Main10 (H.265)", "Main10"},
                                        {2, "Main (H.264)", "Main"},
                                        {3, "FREXT (H.265)", "FREXT"},
                                        {4, "High (H.264)", "High"},
                                        {7, "High444 (H.264)", "High444"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstV4l2VideoEncProfileType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType tuning_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{1, "HighQualityPreset", "HighQualityPreset"},
                                        {2, "LowLatencyPreset", "LowLatencyPreset"},
                                        {3, "UltraLowLatencyPreset", "UltraLowLatencyPreset"},
                                        {4, "LosslessPreset", "LosslessPreset"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstV4L2VideoEncTuingInfoPreset", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean have_prop(GstElement *e, const char *name)
{
    return g_object_class_find_property(G_OBJECT_GET_CLASS(e), name) != NULL;
}

static const char *factory_name(GstElement *e)
{
    GstElementFactory *f = gst_element_get_factory(e);
    const char *n = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : "";
    return n ? n : "";
}

static GstCaps *coded_caps(GstNvV4l2EncCodec codec)
{
    /* Only resolved codecs reach here: effective is never H26X. */
    if (codec == GST_NV_V4L2_ENC_CODEC_H265)
        return gst_caps_from_string(H265_CAPS);
    return gst_caps_from_string(H264_CAPS);
}

static GstCaps *configured_coded_caps(GstNvV4l2Enc *self)
{
    GstCaps *caps = coded_caps(self->effective);
    if (self->effective == GST_NV_V4L2_ENC_CODEC_H264 &&
        g_strcmp0(factory_name(self->encoder), "x264enc") == 0) {
        const char *profile = NULL;
        if (self->profile == 0)
            profile = "baseline";
        else if (self->profile == 2)
            profile = "main";
        else if (self->profile == 4)
            profile = "high";
        /* x264enc selects its profile from downstream caps, not option-string. */
        if (profile)
            gst_structure_set(gst_caps_get_structure(caps, 0), "profile", G_TYPE_STRING, profile,
                              NULL);
    }
    return caps;
}

static GstNvV4l2EncCodec effective_codec(GstNvV4l2Enc *self)
{
    GstNvV4l2EncClass *klass = GST_NV_V4L2_ENC_GET_CLASS(self);
    GstNvV4l2EncCodec c = klass->codec;
    if (c != GST_NV_V4L2_ENC_CODEC_H26X)
        return c;
    GstPad *peer = gst_pad_get_peer(self->ghost_src);
    if (!peer)
        return GST_NV_V4L2_ENC_CODEC_H264;
    GstCaps *pc = gst_pad_query_caps(peer, NULL);
    gst_object_unref(peer);
    if (!pc)
        return GST_NV_V4L2_ENC_CODEC_H264;
    GstCaps *h265 = gst_caps_from_string("video/x-h265");
    GstCaps *h264 = gst_caps_from_string("video/x-h264");
    gboolean want265 = gst_caps_can_intersect(pc, h265);
    gboolean want264 = gst_caps_can_intersect(pc, h264);
    gst_caps_unref(h265);
    gst_caps_unref(h264);
    gst_caps_unref(pc);
    if (want265 && !want264)
        return GST_NV_V4L2_ENC_CODEC_H265;
    return GST_NV_V4L2_ENC_CODEC_H264;
}

/* The VA plugin registers one factory per DRM render node. The first device
 * gets the short name (vah264enc); additional devices get names such as
 * varenderD129h264enc. Select by the factory's read-only device-path rather
 * than assuming factory order follows NVIDIA's gpu-id numbering. */
static gchar *pick_va_factory(const char *suffix)
{
    const char *device = g_getenv("MAINSTREAM_DRM_DEVICE");
    if (device && device[0]) {
        GList *features =
            gst_registry_get_feature_list(gst_registry_get(), GST_TYPE_ELEMENT_FACTORY);
        gchar *selected = NULL;
        for (GList *it = features; it; it = it->next) {
            GstElementFactory *factory = GST_ELEMENT_FACTORY(it->data);
            const char *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
            if (!g_str_has_prefix(name, "va") || g_str_has_prefix(name, "vaapi") ||
                !g_str_has_suffix(name, suffix))
                continue;
            GstElement *element = gst_element_factory_create(factory, NULL);
            if (!element)
                continue;
            if (have_prop(element, "device-path")) {
                gchar *path = NULL;
                g_object_get(element, "device-path", &path, NULL);
                if (g_strcmp0(path, device) == 0)
                    selected = g_strdup(name);
                g_free(path);
            }
            gst_object_unref(element);
            if (selected)
                break;
        }
        gst_plugin_feature_list_free(features);
        return selected;
    }
    gchar *name = g_strconcat("va", suffix, NULL);
    if (!have_factory(name)) {
        g_free(name);
        return NULL;
    }
    return name;
}

static gchar *pick_va_encoder_factory(GstNvV4l2EncCodec codec)
{
    gboolean hevc = codec == GST_NV_V4L2_ENC_CODEC_H265;
    gchar *name = pick_va_factory(hevc ? "h265enc" : "h264enc");
    if (name)
        return name;
    return pick_va_factory(hevc ? "h265lpenc" : "h264lpenc");
}

static const char *pick_sw_encoder_factory(GstNvV4l2EncCodec codec)
{
    if (codec == GST_NV_V4L2_ENC_CODEC_H265) {
        if (have_factory("x265enc"))
            return "x265enc";
        return NULL;
    }
    if (have_factory("x264enc"))
        return "x264enc";
    return NULL;
}

/* constqp "I:P:B": constant QP values for I, P and B frames (DeepStream
 * Gst-nvvideo4linux2 encoder properties). A missing field repeats the one before it.
 * Returns FALSE unless every field is a valid QP (1..51). */
static gboolean parse_constqp(const gchar *str, gint qp[3])
{
    const gchar *p = str ? str : "";
    for (guint i = 0; i < 3; i++) {
        gchar *end = NULL;
        gint64 v = g_ascii_strtoll(p, &end, 10);
        qp[i] = (end == p && i) ? qp[i - 1] : (gint)CLAMP(v, 0, 51);
        p = (*end == ':') ? end + 1 : end;
    }
    return qp[0] > 0 && qp[1] > 0 && qp[2] > 0;
}

/* x264 / x265 derive the I and B quantizers from the P one in constant-QP mode:
 * QP_I = QP_P - 6 log2(ipratio), QP_B = QP_P + 6 log2(pbratio). */
static void append_qp_ratio(GString *opts, const char *key, gint delta)
{
    gchar num[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(num, sizeof(num), "%.6f", exp2(delta / 6.0));
    g_string_append_printf(opts, "%s=%s:", key, num);
}

/* H.265 access unit delimiter (H.265 7.3.2.5): NAL type 35, pic_type 2 (I, P, B). */
static const guint8 k_h265_aud[] = {0x00, 0x00, 0x00, 0x01, 0x46, 0x01, 0x50};

/* gst x265enc emits the first AU (VPS/SPS/PPS/SEI/IDR) without the AUD that x265's
 * aud=1 puts on every later AU. insert-aud asks for an AUD at the start of every AU
 * (H.265 7.4.2.4.4), so an AU that does not begin with one gets it prepended: a
 * read of the first bytes per AU and a shared read-only memory, no copy. */
static GstPadProbeReturn h265_aud_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvV4l2Enc *self = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    guint8 head[6] = {0};
    (void)pad;
    if (!self->insert_aud)
        return GST_PAD_PROBE_OK;
    gsize n = gst_buffer_extract(buf, 0, head, sizeof(head));
    guint start = head[2] == 1 ? 3 : 4;
    if (n < sizeof(head) || ((head[start] >> 1) & 0x3f) == 35)
        return GST_PAD_PROBE_OK;
    buf = gst_buffer_make_writable(buf);
    gst_buffer_prepend_memory(buf, gst_memory_new_wrapped(GST_MEMORY_FLAG_READONLY,
                                                          (gpointer)k_h265_aud, sizeof(k_h265_aud),
                                                          0, sizeof(k_h265_aud), NULL, NULL));
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    return GST_PAD_PROBE_OK;
}

static void log_noop_once(GstNvV4l2Enc *self, guint bit, const char *name)
{
    if (self->noop_logged & (1u << bit))
        return;
    self->noop_logged |= (1u << bit);
    GST_INFO_OBJECT(self, "%s accepted (no-op on this encode backend)", name);
}

static void apply_encoder_props(GstNvV4l2Enc *self)
{
    GstElement *enc = self->encoder;
    if (!enc || self->dummy)
        return;

    const char *fname = factory_name(enc);
    gboolean va = fname && g_str_has_prefix(fname, "va");
    gboolean x264 = g_strcmp0(fname, "x264enc") == 0;
    gboolean x265 = g_strcmp0(fname, "x265enc") == 0;
    gboolean kbps = va || x264 || x265;
    guint kbit = MAX(self->bitrate / 1000u, 1u);

    if (have_prop(enc, "bitrate")) {
        guint br = self->bitrate;
        if (kbps)
            br = kbit;
        g_object_set(enc, "bitrate", br, NULL);
    }
    if (have_prop(enc, "key-int-max")) {
        /* An IDR at least every idrinterval frames, an intra frame every iframeinterval. */
        guint keyint = self->iframeinterval;
        if (self->idrinterval && (!keyint || self->idrinterval < keyint))
            keyint = self->idrinterval;
        g_object_set(enc, "key-int-max", (gint)keyint, NULL);
    }
    if (have_prop(enc, "byte-stream"))
        g_object_set(enc, "byte-stream", TRUE, NULL);
    if (have_prop(enc, "aud"))
        g_object_set(enc, "aud", self->insert_aud, NULL);
    if (have_prop(enc, "bframes"))
        g_object_set(enc, "bframes", self->num_b_frames, NULL);
    /* gst-plugin-va names it b-frames. */
    if (have_prop(enc, "b-frames"))
        g_object_set(enc, "b-frames", self->num_b_frames, NULL);
    if (have_prop(enc, "cabac"))
        g_object_set(enc, "cabac", !self->disable_cabac, NULL);

    if (have_prop(enc, "speed-preset")) {
        gint sp = 1;
        switch (self->preset_level) {
            case 0:
                sp = 0;
                break;
            case 1:
                sp = 1;
                break;
            case 2:
                sp = 5;
                break;
            case 3:
                sp = 6;
                break;
            case 4:
                sp = 7;
                break;
            default:
                sp = 1;
                break;
        }
        g_object_set(enc, "speed-preset", sp, NULL);
    }

    if (have_prop(enc, "rate-control")) {
        /* gst-plugin-va (1.28): CBR=2 VBR=4 CQP=16. NVIDIA control-rate: 0=VBR 1=CBR. */
        gint rc = va ? 2 : 0;
        if (va) {
            if (self->control_rate == 0)
                rc = 4;
            else if (self->control_rate == 1)
                rc = 2;
            else
                rc = 16;
        }
        else {
            rc = (self->control_rate == 0) ? 1 : 0;
        }
        g_object_set(enc, "rate-control", rc, NULL);
    }

    /* Encoders with a writable profile property use it; x264 selects via src caps. */
    if (self->effective != GST_NV_V4L2_ENC_CODEC_H265 && have_prop(enc, "profile")) {
        const char *prof = NULL;
        if (self->profile == 0)
            prof = "baseline";
        else if (self->profile == 2)
            prof = "main";
        else if (self->profile == 4)
            prof = "high";
        if (prof)
            g_object_set(enc, "profile", prof, NULL);
    }
    /* H.264 Profile=High: x264 signals profile_idc 100 only once a High tool is on. */
    if (x264 && have_prop(enc, "dct8x8"))
        g_object_set(enc, "dct8x8", self->profile == 4, NULL);

    gint qp[3] = {0, 0, 0};
    gboolean cqp = self->control_rate == 2 && parse_constqp(self->constqp, qp);
    gint q = qp[1];

    if (kbps && have_prop(enc, "option-string")) {
        GString *opts = g_string_new(NULL);
        if (self->insert_sps_pps)
            g_string_append(opts, "repeat-headers=1:");
        if (x265) {
            /* Closed GOP: x265 keyframes are IDR (as x264's), so idrinterval and
             * force-idr yield IDR pictures rather than CRA. */
            g_string_append(opts, "open-gop=0:");
            /* x265enc has no aud property. */
            if (self->insert_aud)
                g_string_append(opts, "aud=1:");
            /* control-rate=constant_bitrate: cap the rate with a one-second VBV. */
            if (!cqp && self->control_rate == 1)
                g_string_append_printf(opts, "vbv-maxrate=%u:vbv-bufsize=%u:", kbit, kbit);
        }
        if (cqp && (x264 || x265)) {
            append_qp_ratio(opts, "ipratio", qp[1] - qp[0]);
            append_qp_ratio(opts, "pbratio", qp[2] - qp[1]);
        }
        if (opts->len)
            g_string_truncate(opts, opts->len - 1);
        g_object_set(enc, "option-string", opts->str, NULL);
        g_string_free(opts, TRUE);
    }

    /* control-rate=constantQP: x264 needs pass=quant for quantizer to apply; x265 takes qp.
     * Both take the P quantizer; ipratio / pbratio above place I and B. */
    if (cqp && have_prop(enc, "quantizer"))
        g_object_set(enc, "quantizer", MIN(q, 50), NULL);
    if (x264 && have_prop(enc, "pass"))
        g_object_set(enc, "pass", cqp ? 4 /* quant */ : 0 /* cbr */, NULL);
    if (x265 && have_prop(enc, "qp"))
        g_object_set(enc, "qp", cqp ? q : -1, NULL);
    /* gst-plugin-va encoders take one QP per frame type in constant-QP mode. */
    if (cqp && have_prop(enc, "qpi") && have_prop(enc, "qpp") && have_prop(enc, "qpb"))
        g_object_set(enc, "qpi", (guint)qp[0], "qpp", (guint)qp[1], "qpb", (guint)qp[2], NULL);

    log_noop_once(self, 0, "unmapped-nvidia-props");
}

static void push_force_key(GstNvV4l2Enc *self)
{
    if (!self->encoder || self->dummy)
        return;
    /* An upstream event travels from the encoder's src pad; a sink pad rejects it. */
    GstPad *p = gst_element_get_static_pad(self->encoder, "src");
    if (!p)
        return;
    gst_pad_send_event(p,
                       gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
    gst_object_unref(p);
}

static void drop_child(GstNvV4l2Enc *self, GstElement **slot)
{
    GstElement *e = *slot;
    if (!e)
        return;
    if (GST_OBJECT_PARENT(e) == GST_OBJECT(self)) {
        gst_bin_remove(GST_BIN(self), e);
    }
    else {
        /* Floating if never offered to the bin; a sunk reference after a refused add. */
        if (g_object_is_floating(e))
            gst_object_ref_sink(e);
        gst_object_unref(e);
    }
    *slot = NULL;
}

static void gst_nv_v4l2_enc_teardown_inner(GstNvV4l2Enc *self)
{
    if (self->ghost_sink)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    if (self->ghost_src)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    drop_child(self, &self->nvc);
    drop_child(self, &self->vc);
    drop_child(self, &self->vapost);
    drop_child(self, &self->encoder);
    drop_child(self, &self->outcaps);
    self->built = FALSE;
    self->dummy = FALSE;
    self->va_sink_probe = self->va_src_probe = 0;
}

static gboolean ghost_to(GstNvV4l2Enc *self, GstElement *first, GstElement *last)
{
    GstPad *s = gst_element_get_static_pad(first, "sink");
    GstPad *r = gst_element_get_static_pad(last, "src");
    gboolean ok = s && r && gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), s) &&
                  gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), r);
    if (s)
        gst_object_unref(s);
    if (r)
        gst_object_unref(r);
    return ok;
}

static gboolean add_and_link(GstNvV4l2Enc *self, GstElement **elems, guint n)
{
    for (guint i = 0; i < n; i++) {
        /* gst_bin_add() drops a floating element it refuses (e.g. a name already in
         * the bin); the caller's slot keeps this reference so teardown can free it. */
        gst_object_ref_sink(elems[i]);
        if (!gst_bin_add(GST_BIN(self), elems[i]))
            return FALSE;
        gst_object_unref(elems[i]);
    }
    for (guint i = 0; i + 1 < n; i++) {
        if (!gst_element_link(elems[i], elems[i + 1]))
            return FALSE;
    }
    return ghost_to(self, elems[0], elems[n - 1]);
}

static GstElement *make_dummy_encoder(GstNvV4l2EncCodec codec)
{
    GstElement *e = g_object_new(GST_TYPE_NV_V4L2_DUMMY_ENC, NULL);
    GST_NV_V4L2_DUMMY_ENC(e)->codec = codec;
    return e;
}

static gboolean gst_nv_v4l2_enc_build_dummy(GstNvV4l2Enc *self)
{
    self->encoder = make_dummy_encoder(self->effective);
    self->outcaps = gst_element_factory_make("capsfilter", "outcaps");
    if (!self->encoder || !self->outcaps)
        return FALSE;
    GstCaps *c = coded_caps(self->effective);
    g_object_set(self->outcaps, "caps", c, NULL);
    gst_caps_unref(c);
    GstElement *chain[2] = {self->encoder, self->outcaps};
    if (!add_and_link(self, chain, 2))
        return FALSE;
    self->dummy = TRUE;
    self->built = TRUE;
    return TRUE;
}

static gboolean gst_nv_v4l2_enc_finish_chain(GstNvV4l2Enc *self, GstElement **chain, guint n)
{
    self->outcaps = gst_element_factory_make("capsfilter", "outcaps");
    if (!self->outcaps)
        return FALSE;
    GstCaps *c = configured_coded_caps(self);
    g_object_set(self->outcaps, "caps", c, NULL);
    gst_caps_unref(c);
    chain[n++] = self->outcaps;
    apply_encoder_props(self);
    if (!add_and_link(self, chain, n))
        return FALSE;
    self->dummy = FALSE;
    self->built = TRUE;
    return TRUE;
}

/* DS nvv4l2h264enc/h265enc output buffers keep their input PTS. gst-plugin-va
 * encoders (GstVideoEncoder min-pts) move the stream 1000 hours later, buffers
 * and segment alike, so that a reordered first DTS stays positive. Without B
 * frames DTS equals PTS, so the input timeline is restored: the input segment
 * goes downstream and the offset comes off every timestamp. With B frames the
 * encoder's timeline stays, as no negative DTS can be expressed. */
static GstPadProbeReturn va_sink_segment_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvV4l2Enc *self = user;
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
    (void)pad;
    if (GST_EVENT_TYPE(ev) == GST_EVENT_SEGMENT) {
        gst_event_copy_segment(ev, &self->va_in_segment);
        self->va_have_in_segment = self->va_in_segment.format == GST_FORMAT_TIME;
    }
    else if (GST_EVENT_TYPE(ev) == GST_EVENT_FLUSH_STOP) {
        self->va_have_in_segment = FALSE;
        self->va_shift = 0;
    }
    return GST_PAD_PROBE_OK;
}

/* The VA encode session last stopped on each DRM device, kept open (its element
 * in PAUSED, outside any bin) until a later one there has coded a frame. Some VCN
 * firmware/driver stacks hang on the first picture of an encode session begun
 * after the process's last one was closed; one still open avoids it (#1214).
 * One session a device stays with the process at most. */
static GMutex va_parked_lock;
static GHashTable *va_parked; /* device-path -> GstElement in PAUSED */

/* Closes the parked session of `device`, after `next` (transfer full, may be
 * NULL) has taken its place. */
static void va_replace_parked(const gchar *device, GstElement *next)
{
    GstElement *old = NULL;
    gchar *key = NULL;
    g_mutex_lock(&va_parked_lock);
    if (!va_parked)
        va_parked = g_hash_table_new(g_str_hash, g_str_equal);
    if (g_hash_table_steal_extended(va_parked, device, (gpointer *)&key, (gpointer *)&old))
        g_free(key);
    if (next)
        g_hash_table_insert(va_parked, g_strdup(device), next);
    g_mutex_unlock(&va_parked_lock);
    if (old) {
        gst_element_set_state(old, GST_STATE_NULL);
        gst_object_unref(old);
    }
}

static gchar *va_device_path(GstElement *encoder)
{
    gchar *path = NULL;
    if (have_prop(encoder, "device-path"))
        g_object_get(encoder, "device-path", &path, NULL);
    return path ? path : g_strdup("");
}

/* A VA encoder with caps has opened its session. */
static gboolean va_session_open(GstNvV4l2Enc *self)
{
    if (!self->encoder || !self->va_sink_probe)
        return FALSE;
    GstPad *sink = gst_element_get_static_pad(self->encoder, "sink");
    gboolean open = gst_pad_has_current_caps(sink);
    gst_object_unref(sink);
    return open;
}

/* Moves the encoder, still in PAUSED, from the stopped bin to va_parked. The rest
 * of the chain is in READY, so no buffer is in the encoder. The chain is rebuilt
 * by the next READY->PAUSED. */
static void va_park_session(GstNvV4l2Enc *self)
{
    GstElement *encoder = gst_object_ref(self->encoder);
    GstPad *sink = gst_element_get_static_pad(encoder, "sink");
    GstPad *src = gst_element_get_static_pad(encoder, "src");
    gst_pad_remove_probe(sink, self->va_sink_probe);
    gst_pad_remove_probe(src, self->va_src_probe);
    gst_object_unref(sink);
    gst_object_unref(src);

    GstElement *kids[] = {self->nvc, self->vapost, self->outcaps};
    for (guint i = 0; i < G_N_ELEMENTS(kids); i++) {
        if (kids[i])
            gst_element_set_state(kids[i], GST_STATE_NULL);
    }
    gst_nv_v4l2_enc_teardown_inner(self);
    gst_element_set_locked_state(encoder, FALSE);
    gchar *device = va_device_path(encoder);
    va_replace_parked(device, encoder);
    g_free(device);
}

static GstPadProbeReturn va_src_timeline_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvV4l2Enc *self = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(ev) != GST_EVENT_SEGMENT)
            return GST_PAD_PROBE_OK;
        const GstSegment *out = NULL;
        gst_event_parse_segment(ev, &out);
        self->va_shift = 0;
        if (self->num_b_frames || !self->va_have_in_segment || out->format != GST_FORMAT_TIME ||
            out->start <= self->va_in_segment.start)
            return GST_PAD_PROBE_OK;
        self->va_shift = out->start - self->va_in_segment.start;
        GstEvent *restored = gst_event_new_segment(&self->va_in_segment);
        gst_event_set_seqnum(restored, gst_event_get_seqnum(ev));
        gst_event_unref(ev);
        GST_PAD_PROBE_INFO_DATA(info) = restored;
        return GST_PAD_PROBE_OK;
    }
    if (!self->va_coded) {
        /* This session has coded a frame: the one before it can close. */
        self->va_coded = TRUE;
        gchar *device = va_device_path(self->encoder);
        va_replace_parked(device, NULL);
        g_free(device);
    }
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    GstClockTime shift = self->va_shift;
    if (!shift)
        return GST_PAD_PROBE_OK;
    buf = gst_buffer_make_writable(buf);
    /* Every timestamp is at or after the shifted segment start (no reordering). */
    if (GST_BUFFER_PTS_IS_VALID(buf))
        GST_BUFFER_PTS(buf) -= shift;
    if (GST_BUFFER_DTS_IS_VALID(buf))
        GST_BUFFER_DTS(buf) -= shift;
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    return GST_PAD_PROBE_OK;
}

static gboolean gst_nv_v4l2_enc_build_va(GstNvV4l2Enc *self, const char *factory)
{
    guint n = 0;
    GstElement *chain[5];

    /* Stock apps put memory:NVMM in front of this encoder. nvvideoconvert
     * accepts that feature and hands NV12 to vapostproc. */
    if (have_factory("nvvideoconvert")) {
        self->nvc = gst_element_factory_make("nvvideoconvert", "nvc");
        if (self->nvc)
            chain[n++] = self->nvc;
    }
    /* vapostproc uploads host NV12 → VAMemory; passthrough if already VA. */
    gchar *postproc = pick_va_factory("postproc");
    if (postproc) {
        self->vapost = gst_element_factory_make(postproc, "vapost");
        if (self->vapost)
            chain[n++] = self->vapost;
        g_free(postproc);
    }
    self->encoder = gst_element_factory_make(factory, "enc");
    if (!self->encoder)
        return FALSE;
    chain[n++] = self->encoder;
    self->va_have_in_segment = FALSE;
    self->va_shift = 0;
    self->va_coded = FALSE;
    GstPad *sink = gst_element_get_static_pad(self->encoder, "sink");
    GstPad *src = gst_element_get_static_pad(self->encoder, "src");
    if (sink)
        self->va_sink_probe = gst_pad_add_probe(
            sink, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH,
            va_sink_segment_probe, self, NULL);
    if (src)
        self->va_src_probe =
            gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                              va_src_timeline_probe, self, NULL);
    if (sink)
        gst_object_unref(sink);
    if (src)
        gst_object_unref(src);
    return gst_nv_v4l2_enc_finish_chain(self, chain, n);
}

static gboolean gst_nv_v4l2_enc_build_sw(GstNvV4l2Enc *self, const char *factory)
{
    guint n = 0;
    GstElement *chain[5];

    if (have_factory("nvvideoconvert")) {
        self->nvc = gst_element_factory_make("nvvideoconvert", "nvc");
        if (self->nvc)
            chain[n++] = self->nvc;
    }
    if (have_factory("videoconvert")) {
        self->vc = gst_element_factory_make("videoconvert", "vc");
        if (self->vc)
            chain[n++] = self->vc;
    }
    self->encoder = gst_element_factory_make(factory, "enc");
    if (!self->encoder)
        return FALSE;
    chain[n++] = self->encoder;
    if (g_strcmp0(factory, "x265enc") == 0) {
        GstPad *src = gst_element_get_static_pad(self->encoder, "src");
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, h265_aud_probe, self, NULL);
        gst_object_unref(src);
    }
    return gst_nv_v4l2_enc_finish_chain(self, chain, n);
}

static gboolean gst_nv_v4l2_enc_build_inner(GstNvV4l2Enc *self)
{
    const char *factory;

    self->effective = effective_codec(self);
    if (self->hw_encode) {
        gchar *va_factory = pick_va_encoder_factory(self->effective);
        if (va_factory && gst_nv_v4l2_enc_build_va(self, va_factory)) {
            g_free(va_factory);
            return TRUE;
        }
        if (va_factory)
            GST_WARNING_OBJECT(self, "VA encoder %s failed, trying software", va_factory);
        g_free(va_factory);
        gst_nv_v4l2_enc_teardown_inner(self);
    }
    factory = pick_sw_encoder_factory(self->effective);
    if (factory && gst_nv_v4l2_enc_build_sw(self, factory))
        return TRUE;
    if (factory)
        GST_WARNING_OBJECT(self, "backend %s failed, falling back to dummy", factory);
    gst_nv_v4l2_enc_teardown_inner(self);
    return gst_nv_v4l2_enc_build_dummy(self);
}

/* READY->PAUSED. A stop took the chain down with its VA session (va_park_session).
 * nvv4l2h26xenc: the coded format downstream accepts. NULL->READY builds for the
 * peer seen then; a peer linked later (READY) can ask for the other codec, so
 * READY->PAUSED rebuilds the chain when the answer changed. Children are idle in
 * READY: they go to NULL before removal and follow the bin to PAUSED. */
static gboolean gst_nv_v4l2_enc_follow_peer(GstNvV4l2Enc *self)
{
    if (!self->built)
        return gst_nv_v4l2_enc_build_inner(self);
    if (GST_NV_V4L2_ENC_GET_CLASS(self)->codec != GST_NV_V4L2_ENC_CODEC_H26X ||
        effective_codec(self) == self->effective)
        return TRUE;
    GST_INFO_OBJECT(self, "downstream codec changed after READY: rebuilding");
    GstElement *kids[] = {self->nvc, self->vc, self->vapost, self->encoder, self->outcaps};
    for (guint i = 0; i < G_N_ELEMENTS(kids); i++) {
        if (kids[i])
            gst_element_set_state(kids[i], GST_STATE_NULL);
    }
    gst_nv_v4l2_enc_teardown_inner(self);
    return gst_nv_v4l2_enc_build_inner(self);
}

static GstStateChangeReturn gst_nv_v4l2_enc_change_state(GstElement *element,
                                                         GstStateChange transition)
{
    GstNvV4l2Enc *self = GST_NV_V4L2_ENC(element);
    if (transition == GST_STATE_CHANGE_NULL_TO_READY ||
        transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
        gboolean ok = transition == GST_STATE_CHANGE_NULL_TO_READY
                          ? gst_nv_v4l2_enc_build_inner(self)
                          : gst_nv_v4l2_enc_follow_peer(self);
        if (!ok) {
            gst_nv_v4l2_enc_teardown_inner(self);
            return GST_STATE_CHANGE_FAILURE;
        }
    }
    /* PAUSED->READY closes a VA session: the encoder sits that out. */
    gboolean park = transition == GST_STATE_CHANGE_PAUSED_TO_READY && va_session_open(self);
    if (park)
        gst_element_set_locked_state(self->encoder, TRUE);
    GstStateChangeReturn ret =
        GST_ELEMENT_CLASS(gst_nv_v4l2_enc_parent_class)->change_state(element, transition);
    if (park && ret != GST_STATE_CHANGE_FAILURE)
        va_park_session(self);
    else if (park)
        gst_element_set_locked_state(self->encoder, FALSE);
    if (ret == GST_STATE_CHANGE_FAILURE && transition == GST_STATE_CHANGE_NULL_TO_READY)
        gst_nv_v4l2_enc_teardown_inner(self);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_v4l2_enc_teardown_inner(self);
    return ret;
}

static void set_str(gchar **dst, const GValue *value)
{
    g_free(*dst);
    *dst = g_strdup(g_value_get_string(value));
}

static void gst_nv_v4l2_enc_set_property(GObject *obj, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvV4l2Enc *self = GST_NV_V4L2_ENC(obj);
    switch (prop_id) {
        case PROP_AQ:
            self->aq = g_value_get_uint(value);
            break;
        case PROP_BIT_PACKETIZATION:
            self->bit_packetization = g_value_get_boolean(value);
            break;
        case PROP_BITRATE:
            self->bitrate = g_value_get_uint(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_CAPTURE_IO_MODE:
            self->capture_io_mode = g_value_get_enum(value);
            break;
        case PROP_CONSTQP:
            set_str(&self->constqp, value);
            break;
        case PROP_COPY_META:
            self->copy_meta = g_value_get_boolean(value);
            break;
        case PROP_COPY_TIMESTAMP:
            self->copy_timestamp = g_value_get_boolean(value);
            break;
        case PROP_CONTROL_RATE:
            self->control_rate = g_value_get_enum(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_CQ:
            self->cq = g_value_get_int(value);
            break;
        case PROP_DISABLE_CABAC:
            self->disable_cabac = g_value_get_boolean(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_ENABLE_LOSSLESS:
            self->enable_lossless = g_value_get_boolean(value);
            break;
        case PROP_ENABLE_MV_BUFFER_META:
            self->enable_mv_buffer_meta = g_value_get_boolean(value);
            break;
        case PROP_ENABLE_TWOPASS_CBR:
            self->enable_twopass_cbr = g_value_get_boolean(value);
            break;
        case PROP_EXTENDED_COLORFORMAT:
            self->extended_colorformat = g_value_get_boolean(value);
            break;
        case PROP_FORCE_IDR:
            self->force_idr = g_value_get_boolean(value);
            if (self->force_idr)
                push_force_key(self);
            break;
        case PROP_FORCE_INTRA:
            self->force_intra = g_value_get_boolean(value);
            if (self->force_intra)
                push_force_key(self);
            break;
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_IDRINTERVAL:
            self->idrinterval = g_value_get_uint(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_IFRAMEINTERVAL:
            self->iframeinterval = g_value_get_uint(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_INITQP:
            set_str(&self->initqp, value);
            break;
        case PROP_INSERT_AUD:
            self->insert_aud = g_value_get_boolean(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_INSERT_SPS_PPS:
            self->insert_sps_pps = g_value_get_boolean(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_INSERT_VUI:
            self->insert_vui = g_value_get_boolean(value);
            break;
        case PROP_INTRA_REFRESH:
            set_str(&self->intra_refresh, value);
            break;
        case PROP_MAXBITRATE:
            self->maxbitrate = g_value_get_uint(value);
            break;
        case PROP_MAXPERF_ENABLE:
            self->maxperf_enable = g_value_get_boolean(value);
            break;
        case PROP_MEASURE_ENCODER_LATENCY:
            self->measure_encoder_latency = g_value_get_boolean(value);
            break;
        case PROP_NUM_B_FRAMES:
            self->num_b_frames = g_value_get_uint(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_NUM_REF_FRAMES:
            self->num_ref_frames = g_value_get_uint(value);
            break;
        case PROP_OUTPUT_IO_MODE:
            self->output_io_mode = g_value_get_enum(value);
            break;
        case PROP_PEAK_BITRATE:
            self->peak_bitrate = g_value_get_uint(value);
            break;
        case PROP_POC_TYPE:
            self->poc_type = g_value_get_uint(value);
            break;
        case PROP_PRESET_ID:
            self->preset_id = g_value_get_uint(value);
            break;
        case PROP_PRESET_LEVEL:
            self->preset_level = g_value_get_enum(value);
            if (self->built)
                apply_encoder_props(self);
            break;
        case PROP_PROFILE:
        case PROP_PROFILE_ALIAS:
            self->profile = g_value_get_enum(value);
            if (self->built) {
                apply_encoder_props(self);
                if (!self->dummy && self->outcaps) {
                    GstCaps *caps = configured_coded_caps(self);
                    g_object_set(self->outcaps, "caps", caps, NULL);
                    gst_caps_unref(caps);
                }
            }
            break;
        case PROP_QP_RANGE:
            set_str(&self->qp_range, value);
            break;
        case PROP_QUANT_B_FRAMES:
            self->quant_b_frames = g_value_get_uint(value);
            break;
        case PROP_QUANT_I_FRAMES:
            self->quant_i_frames = g_value_get_uint(value);
            break;
        case PROP_QUANT_P_FRAMES:
            self->quant_p_frames = g_value_get_uint(value);
            break;
        case PROP_RATECONTROL_ENABLE:
            self->ratecontrol_enable = g_value_get_boolean(value);
            break;
        case PROP_SLICE_HEADER_SPACING:
            self->slice_header_spacing = g_value_get_uint64(value);
            break;
        case PROP_SLICE_INTRA_REFRESH_INTERVAL:
            self->slice_intra_refresh_interval = g_value_get_uint(value);
            break;
        case PROP_TEMPORALAQ:
            self->temporalaq = g_value_get_boolean(value);
            break;
        case PROP_TUNING_INFO_ID:
            self->tuning_info_id = g_value_get_enum(value);
            break;
        case PROP_VBVBUFSIZE:
            self->vbvbufsize = g_value_get_uint(value);
            break;
        case PROP_VBVINIT:
            self->vbvinit = g_value_get_uint(value);
            break;
        case PROP_VBV_SIZE:
            self->vbv_size = g_value_get_uint(value);
            break;
        case PROP_HW_ENCODE:
            self->hw_encode = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_v4l2_enc_get_property(GObject *obj, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvV4l2Enc *self = GST_NV_V4L2_ENC(obj);
    switch (prop_id) {
        case PROP_AQ:
            g_value_set_uint(value, self->aq);
            break;
        case PROP_BIT_PACKETIZATION:
            g_value_set_boolean(value, self->bit_packetization);
            break;
        case PROP_BITRATE:
            g_value_set_uint(value, self->bitrate);
            break;
        case PROP_CAPTURE_IO_MODE:
            g_value_set_enum(value, self->capture_io_mode);
            break;
        case PROP_CONSTQP:
            g_value_set_string(value, self->constqp);
            break;
        case PROP_COPY_META:
            g_value_set_boolean(value, self->copy_meta);
            break;
        case PROP_COPY_TIMESTAMP:
            g_value_set_boolean(value, self->copy_timestamp);
            break;
        case PROP_CONTROL_RATE:
            g_value_set_enum(value, self->control_rate);
            break;
        case PROP_CQ:
            g_value_set_int(value, self->cq);
            break;
        case PROP_DISABLE_CABAC:
            g_value_set_boolean(value, self->disable_cabac);
            break;
        case PROP_ENABLE_LOSSLESS:
            g_value_set_boolean(value, self->enable_lossless);
            break;
        case PROP_ENABLE_MV_BUFFER_META:
            g_value_set_boolean(value, self->enable_mv_buffer_meta);
            break;
        case PROP_ENABLE_TWOPASS_CBR:
            g_value_set_boolean(value, self->enable_twopass_cbr);
            break;
        case PROP_EXTENDED_COLORFORMAT:
            g_value_set_boolean(value, self->extended_colorformat);
            break;
        case PROP_FORCE_IDR:
            g_value_set_boolean(value, self->force_idr);
            break;
        case PROP_FORCE_INTRA:
            g_value_set_boolean(value, self->force_intra);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_IDRINTERVAL:
            g_value_set_uint(value, self->idrinterval);
            break;
        case PROP_IFRAMEINTERVAL:
            g_value_set_uint(value, self->iframeinterval);
            break;
        case PROP_INITQP:
            g_value_set_string(value, self->initqp);
            break;
        case PROP_INSERT_AUD:
            g_value_set_boolean(value, self->insert_aud);
            break;
        case PROP_INSERT_SPS_PPS:
            g_value_set_boolean(value, self->insert_sps_pps);
            break;
        case PROP_INSERT_VUI:
            g_value_set_boolean(value, self->insert_vui);
            break;
        case PROP_INTRA_REFRESH:
            g_value_set_string(value, self->intra_refresh);
            break;
        case PROP_MAXBITRATE:
            g_value_set_uint(value, self->maxbitrate);
            break;
        case PROP_MAXPERF_ENABLE:
            g_value_set_boolean(value, self->maxperf_enable);
            break;
        case PROP_MEASURE_ENCODER_LATENCY:
            g_value_set_boolean(value, self->measure_encoder_latency);
            break;
        case PROP_NUM_B_FRAMES:
            g_value_set_uint(value, self->num_b_frames);
            break;
        case PROP_NUM_REF_FRAMES:
            g_value_set_uint(value, self->num_ref_frames);
            break;
        case PROP_OUTPUT_IO_MODE:
            g_value_set_enum(value, self->output_io_mode);
            break;
        case PROP_PEAK_BITRATE:
            g_value_set_uint(value, self->peak_bitrate);
            break;
        case PROP_POC_TYPE:
            g_value_set_uint(value, self->poc_type);
            break;
        case PROP_PRESET_ID:
            g_value_set_uint(value, self->preset_id);
            break;
        case PROP_PRESET_LEVEL:
            g_value_set_enum(value, self->preset_level);
            break;
        case PROP_PROFILE:
        case PROP_PROFILE_ALIAS:
            g_value_set_enum(value, self->profile);
            break;
        case PROP_QP_RANGE:
            g_value_set_string(value, self->qp_range);
            break;
        case PROP_QUANT_B_FRAMES:
            g_value_set_uint(value, self->quant_b_frames);
            break;
        case PROP_QUANT_I_FRAMES:
            g_value_set_uint(value, self->quant_i_frames);
            break;
        case PROP_QUANT_P_FRAMES:
            g_value_set_uint(value, self->quant_p_frames);
            break;
        case PROP_RATECONTROL_ENABLE:
            g_value_set_boolean(value, self->ratecontrol_enable);
            break;
        case PROP_SLICE_HEADER_SPACING:
            g_value_set_uint64(value, self->slice_header_spacing);
            break;
        case PROP_SLICE_INTRA_REFRESH_INTERVAL:
            g_value_set_uint(value, self->slice_intra_refresh_interval);
            break;
        case PROP_TEMPORALAQ:
            g_value_set_boolean(value, self->temporalaq);
            break;
        case PROP_TUNING_INFO_ID:
            g_value_set_enum(value, self->tuning_info_id);
            break;
        case PROP_VBVBUFSIZE:
            g_value_set_uint(value, self->vbvbufsize);
            break;
        case PROP_VBVINIT:
            g_value_set_uint(value, self->vbvinit);
            break;
        case PROP_VBV_SIZE:
            g_value_set_uint(value, self->vbv_size);
            break;
        case PROP_HW_ENCODE:
            g_value_set_boolean(value, self->hw_encode);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_v4l2_enc_finalize(GObject *obj)
{
    GstNvV4l2Enc *self = GST_NV_V4L2_ENC(obj);
    g_free(self->constqp);
    g_free(self->initqp);
    g_free(self->intra_refresh);
    g_free(self->qp_range);
    G_OBJECT_CLASS(gst_nv_v4l2_enc_parent_class)->finalize(obj);
}

static void install_bool(GObjectClass *c, guint id, const char *name, const char *blurb,
                         gboolean def)
{
    g_object_class_install_property(
        c, id,
        g_param_spec_boolean(name, name, blurb, def, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void install_uint(GObjectClass *c, guint id, const char *name, const char *blurb, guint min,
                         guint max, guint def)
{
    g_object_class_install_property(c, id,
                                    g_param_spec_uint(name, name, blurb, min, max, def,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void install_str(GObjectClass *c, guint id, const char *name, const char *blurb)
{
    g_object_class_install_property(
        c, id,
        g_param_spec_string(name, name, blurb, NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_v4l2_enc_class_init(GstNvV4l2EncClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_v4l2_enc_debug, "nvv4l2enc", 0, "nvv4l2 encoder");

    gobject_class->set_property = gst_nv_v4l2_enc_set_property;
    gobject_class->get_property = gst_nv_v4l2_enc_get_property;
    gobject_class->finalize = gst_nv_v4l2_enc_finalize;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_v4l2_enc_change_state);

    install_uint(gobject_class, PROP_AQ, "aq", "Spatial AQ strength", 0, 15, 0);
    install_bool(gobject_class, PROP_BIT_PACKETIZATION, "bit-packetization",
                 "Packet size based on number of bits", FALSE);
    install_uint(gobject_class, PROP_BITRATE, "bitrate", "Bitrate in bits/second", 0, G_MAXUINT,
                 DEFAULT_BITRATE);
    g_object_class_install_property(
        gobject_class, PROP_CAPTURE_IO_MODE,
        g_param_spec_enum("capture-io-mode", "capture-io-mode", "Capture I/O mode (src pad)",
                          io_mode_get_type(), 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_str(gobject_class, PROP_CONSTQP, "constqp", "Constant QP I:P:B");
    install_bool(gobject_class, PROP_COPY_META, "copy-meta", "Copy input metadata on output",
                 FALSE);
    install_bool(gobject_class, PROP_COPY_TIMESTAMP, "copy-timestamp", "Copy timestamps", FALSE);
    g_object_class_install_property(gobject_class, PROP_CONTROL_RATE,
                                    g_param_spec_enum("control-rate", "control-rate",
                                                      "Rate control mode", control_rate_get_type(),
                                                      DEFAULT_CONTROL_RATE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_CQ,
                                    g_param_spec_int("cq", "cq", "Constant quality level (VBR)", 0,
                                                     51, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_bool(gobject_class, PROP_DISABLE_CABAC, "disable-cabac", "Use CAVLC instead of CABAC",
                 FALSE);
    install_bool(gobject_class, PROP_ENABLE_LOSSLESS, "enable-lossless", "Lossless YUV444 encode",
                 FALSE);
    install_bool(gobject_class, PROP_ENABLE_MV_BUFFER_META, "EnableMVBufferMeta",
                 "Enable motion vector metadata", FALSE);
    install_bool(gobject_class, PROP_ENABLE_TWOPASS_CBR, "EnableTwopassCBR", "Two-pass CBR", FALSE);
    install_bool(gobject_class, PROP_EXTENDED_COLORFORMAT, "extended-colorformat",
                 "Extended color range in VUI", FALSE);
    install_bool(gobject_class, PROP_FORCE_IDR, "force-idr", "Force an IDR frame", FALSE);
    install_bool(gobject_class, PROP_FORCE_INTRA, "force-intra", "Force an intra frame", FALSE);
    install_uint(gobject_class, PROP_GPU_ID, "gpu-id", "GPU device id", 0, G_MAXUINT, 0);
    install_uint(gobject_class, PROP_IDRINTERVAL, "idrinterval", "IDR occurrence frequency", 0,
                 G_MAXUINT, DEFAULT_IDR);
    install_uint(gobject_class, PROP_IFRAMEINTERVAL, "iframeinterval", "Intra-frame interval", 0,
                 G_MAXUINT, DEFAULT_IFRAME);
    install_str(gobject_class, PROP_INITQP, "initqp", "Initial QP I:P:B");
    install_bool(gobject_class, PROP_INSERT_AUD, "insert-aud", "Insert H.264 AUD", FALSE);
    install_bool(gobject_class, PROP_INSERT_SPS_PPS, "insert-sps-pps", "Insert SPS/PPS at IDR",
                 FALSE);
    install_bool(gobject_class, PROP_INSERT_VUI, "insert-vui", "Insert VUI in SPS", FALSE);
    install_str(gobject_class, PROP_INTRA_REFRESH, "intra-refresh", "Intra refresh parameters");
    install_uint(gobject_class, PROP_MAXBITRATE, "maxbitrate", "Max bitrate (VBR)", 0, G_MAXUINT,
                 0);
    install_bool(gobject_class, PROP_MAXPERF_ENABLE, "maxperf-enable", "Max performance mode",
                 FALSE);
    install_bool(gobject_class, PROP_MEASURE_ENCODER_LATENCY, "MeasureEncoderLatency",
                 "Measure per-frame encoder latency", FALSE);
    install_uint(gobject_class, PROP_NUM_B_FRAMES, "num-B-Frames", "B frames between references", 0,
                 2, 0);
    install_uint(gobject_class, PROP_NUM_REF_FRAMES, "num-Ref-Frames", "Reference frames", 0, 8,
                 DEFAULT_NUM_REF);
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_IO_MODE,
        g_param_spec_enum("output-io-mode", "output-io-mode", "Output I/O mode (sink pad)",
                          io_mode_get_type(), 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_uint(gobject_class, PROP_PEAK_BITRATE, "peak-bitrate", "Peak bitrate (VBR)", 0,
                 G_MAXUINT, 0);
    install_uint(gobject_class, PROP_POC_TYPE, "poc-type", "Picture order count type", 0, 2,
                 DEFAULT_POC);
    install_uint(gobject_class, PROP_PRESET_ID, "preset-id", "CUVID preset id", 1, 7,
                 DEFAULT_PRESET_ID);
    g_object_class_install_property(gobject_class, PROP_PRESET_LEVEL,
                                    g_param_spec_enum("preset-level", "preset-level",
                                                      "HW preset level", preset_level_get_type(),
                                                      DEFAULT_PRESET_LEVEL,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_PROFILE,
        g_param_spec_enum("Profile", "Profile", "H.264/H.265 encoder profile", profile_get_type(),
                          0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    /* mainstream patch (patches/savant-portable-binding.md): Savant uses the lowercase DeepStream
     * profile alias. */
    g_object_class_install_property(
        gobject_class, PROP_PROFILE_ALIAS,
        g_param_spec_enum("profile", "profile", "H.264/H.265 encoder profile", profile_get_type(),
                          0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_str(gobject_class, PROP_QP_RANGE, "qp-range", "QP range P,I,B");
    install_uint(gobject_class, PROP_QUANT_B_FRAMES, "quant-b-frames", "QP for B frames", 0,
                 G_MAXUINT, DEFAULT_QUANT);
    install_uint(gobject_class, PROP_QUANT_I_FRAMES, "quant-i-frames", "QP for I frames", 0,
                 G_MAXUINT, DEFAULT_QUANT);
    install_uint(gobject_class, PROP_QUANT_P_FRAMES, "quant-p-frames", "QP for P frames", 0,
                 G_MAXUINT, DEFAULT_QUANT);
    install_bool(gobject_class, PROP_RATECONTROL_ENABLE, "ratecontrol-enable",
                 "Enable rate control", TRUE);
    g_object_class_install_property(
        gobject_class, PROP_SLICE_HEADER_SPACING,
        g_param_spec_uint64("slice-header-spacing", "slice-header-spacing", "Slice header spacing",
                            0, G_MAXUINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_uint(gobject_class, PROP_SLICE_INTRA_REFRESH_INTERVAL, "SliceIntraRefreshInterval",
                 "Slice intra refresh interval", 0, G_MAXUINT, 0);
    install_bool(gobject_class, PROP_TEMPORALAQ, "temporalaq", "Temporal adaptive quantization",
                 FALSE);
    g_object_class_install_property(gobject_class, PROP_TUNING_INFO_ID,
                                    g_param_spec_enum("tuning-info-id", "tuning-info-id",
                                                      "Tuning info preset", tuning_get_type(),
                                                      DEFAULT_TUNING,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_uint(gobject_class, PROP_VBVBUFSIZE, "vbvbufsize", "VBV buffer size in bits", 0,
                 G_MAXUINT, 0);
    install_uint(gobject_class, PROP_VBVINIT, "vbvinit", "VBV initial delay in bits", 0, G_MAXUINT,
                 0);
    install_uint(gobject_class, PROP_VBV_SIZE, "vbv-size", "Virtual buffer size", 0, G_MAXUINT,
                 DEFAULT_VBV_SIZE);
    install_bool(gobject_class, PROP_HW_ENCODE, "hw-encode", "Prefer VA-API encode when available",
                 TRUE);
}

/* nvv4l2h26xenc offers both coded formats until it streams: a peer linked in READY
 * may ask for either, and READY->PAUSED builds for the one it asked for. */
static gboolean h26x_src_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    GstElement *e = GST_ELEMENT(parent);
    if (GST_QUERY_TYPE(query) == GST_QUERY_CAPS && GST_STATE(e) <= GST_STATE_READY &&
        GST_STATE_TARGET(e) <= GST_STATE_READY) {
        GstCaps *filter = NULL;
        gst_query_parse_caps(query, &filter);
        GstCaps *tmpl = gst_pad_get_pad_template_caps(pad);
        GstCaps *res = filter ? gst_caps_intersect_full(filter, tmpl, GST_CAPS_INTERSECT_FIRST)
                              : gst_caps_ref(tmpl);
        gst_caps_unref(tmpl);
        gst_query_set_caps_result(query, res);
        gst_caps_unref(res);
        return TRUE;
    }
    return gst_pad_query_default(pad, parent, query);
}

static void gst_nv_v4l2_enc_add_ghosts(GstNvV4l2Enc *self, GstNvV4l2EncCodec codec,
                                       GstStaticPadTemplate *src_st)
{
    GstPadTemplate *sink_tmpl = gst_static_pad_template_get(&sink_template);
    GstPadTemplate *src_tmpl = gst_static_pad_template_get(src_st);
    self->codec = codec;
    self->effective = (codec == GST_NV_V4L2_ENC_CODEC_H265) ? GST_NV_V4L2_ENC_CODEC_H265
                                                            : GST_NV_V4L2_ENC_CODEC_H264;
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", sink_tmpl);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", src_tmpl);
    gst_object_unref(sink_tmpl);
    gst_object_unref(src_tmpl);
    if (codec == GST_NV_V4L2_ENC_CODEC_H26X)
        gst_pad_set_query_function(self->ghost_src, h26x_src_query);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
}

static void gst_nv_v4l2_enc_init(GstNvV4l2Enc *self)
{
    self->bitrate = DEFAULT_BITRATE;
    self->iframeinterval = DEFAULT_IFRAME;
    self->idrinterval = DEFAULT_IDR;
    self->control_rate = DEFAULT_CONTROL_RATE;
    self->preset_level = DEFAULT_PRESET_LEVEL;
    self->tuning_info_id = DEFAULT_TUNING;
    self->vbv_size = DEFAULT_VBV_SIZE;
    self->quant_b_frames = DEFAULT_QUANT;
    self->quant_i_frames = DEFAULT_QUANT;
    self->quant_p_frames = DEFAULT_QUANT;
    self->num_ref_frames = DEFAULT_NUM_REF;
    self->poc_type = DEFAULT_POC;
    self->preset_id = DEFAULT_PRESET_ID;
    self->ratecontrol_enable = TRUE;
    self->hw_encode = TRUE;
}

static void gst_nv_v4l2_h264_enc_class_init(GstNvV4l2H264EncClass *klass)
{
    GstNvV4l2EncClass *enc = GST_NV_V4L2_ENC_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    enc->codec = GST_NV_V4L2_ENC_CODEC_H264;
    gst_element_class_set_static_metadata(
        element_class, "NvV4l2 H.264 Encoder", "Codec/Encoder/Video",
        "DeepStream-compatible H.264 encoder (VA/SW/dummy)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_h264_template);
}

static void gst_nv_v4l2_h264_enc_init(GstNvV4l2H264Enc *self)
{
    gst_nv_v4l2_enc_add_ghosts(GST_NV_V4L2_ENC(self), GST_NV_V4L2_ENC_CODEC_H264,
                               &src_h264_template);
}

static void gst_nv_v4l2_h265_enc_class_init(GstNvV4l2H265EncClass *klass)
{
    GstNvV4l2EncClass *enc = GST_NV_V4L2_ENC_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    enc->codec = GST_NV_V4L2_ENC_CODEC_H265;
    gst_element_class_set_static_metadata(
        element_class, "NvV4l2 H.265 Encoder", "Codec/Encoder/Video",
        "DeepStream-compatible H.265 encoder (VA/SW/dummy)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_h265_template);
}

static void gst_nv_v4l2_h265_enc_init(GstNvV4l2H265Enc *self)
{
    gst_nv_v4l2_enc_add_ghosts(GST_NV_V4L2_ENC(self), GST_NV_V4L2_ENC_CODEC_H265,
                               &src_h265_template);
}

static void gst_nv_v4l2_h26x_enc_class_init(GstNvV4l2H26xEncClass *klass)
{
    GstNvV4l2EncClass *enc = GST_NV_V4L2_ENC_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    enc->codec = GST_NV_V4L2_ENC_CODEC_H26X;
    gst_element_class_set_static_metadata(
        element_class, "NvV4l2 H.264/H.265 Encoder", "Codec/Encoder/Video",
        "DeepStream-compatible H.264/H.265 encoder (VA/SW/dummy)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_h26x_template);
}

static void gst_nv_v4l2_h26x_enc_init(GstNvV4l2H26xEnc *self)
{
    gst_nv_v4l2_enc_add_ghosts(GST_NV_V4L2_ENC(self), GST_NV_V4L2_ENC_CODEC_H26X,
                               &src_h26x_template);
}

gboolean gst_nv_v4l2_enc_register(GstPlugin *plugin)
{
    (void)gst_nv_v4l2_dummy_enc_get_type();
    return gst_element_register(plugin, "nvv4l2h264enc", GST_RANK_PRIMARY,
                                gst_nv_v4l2_h264_enc_get_type()) &&
           gst_element_register(plugin, "nvv4l2h265enc", GST_RANK_PRIMARY,
                                gst_nv_v4l2_h265_enc_get_type()) &&
           gst_element_register(plugin, "nvv4l2h26xenc", GST_RANK_PRIMARY,
                                gst_nv_v4l2_h26x_enc_get_type());
}
