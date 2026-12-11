/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif

#include <gst/gst.h>

/*
 * Property numbering follows the stock apps that create this bin:
 *   codec      0: H.264; 1 or 2: H.265 (pose-classification sets 1 and
 *              bodypose-3d sets 2, both for HEVC)
 *   container  0 or 1: MP4; 2: Matroska (runtime_source_add_delete sets 2
 *              with a .mkv output file)
 */
#define CODEC_MAX 2
#define CONTAINER_MKV 2

typedef struct _GstNvVideoEncFileSinkBin {
    GstBin parent;
    GstElement *encoder;
    GstElement *parser;
    GstElement *mux;
    GstElement *filesink;
    GstPad *ghost;
    gchar *output_file;
    guint bitrate;
    guint codec;
    guint enc_type;
    guint gpu_id;
    guint container;
} GstNvVideoEncFileSinkBin;

typedef struct _GstNvVideoEncFileSinkBinClass {
    GstBinClass parent_class;
} GstNvVideoEncFileSinkBinClass;

G_DEFINE_TYPE(GstNvVideoEncFileSinkBin, gst_nv_video_enc_file_sink_bin, GST_TYPE_BIN)

enum {
    PROP_0,
    PROP_OUTPUT_FILE,
    PROP_BITRATE,
    PROP_CODEC,
    PROP_ENC_TYPE,
    PROP_GPU_ID,
    PROP_CONTAINER,
};

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static gboolean codec_is_h265(guint codec)
{
    return codec != 0;
}

static const gchar *mux_factory(guint container)
{
    return container == CONTAINER_MKV ? "matroskamux" : "qtmux";
}

static gboolean create_encoder(GstNvVideoEncFileSinkBin *self)
{
    gboolean h265 = codec_is_h265(self->codec);
    const gchar *encoder_name = h265 ? "nvv4l2h265enc" : "nvv4l2h264enc";
    const gchar *parser_name = h265 ? "h265parse" : "h264parse";
    GstElement *encoder = gst_element_factory_make(encoder_name, NULL);
    GstElement *parser = gst_element_factory_make(parser_name, NULL);
    if (!encoder || !parser) {
        GST_ERROR_OBJECT(self, "could not create %s or %s", encoder_name, parser_name);
        if (encoder)
            gst_object_unref(encoder);
        if (parser)
            gst_object_unref(parser);
        return FALSE;
    }
    g_object_set(encoder, "hw-encode", self->enc_type == 0, "bitrate", self->bitrate, NULL);
    gst_bin_add_many(GST_BIN(self), encoder, parser, NULL);
    if (!gst_element_link_many(encoder, parser, self->mux, NULL)) {
        GST_ERROR_OBJECT(self, "could not link encoder, parser, and mux");
        gst_bin_remove_many(GST_BIN(self), encoder, parser, NULL);
        return FALSE;
    }
    self->encoder = encoder;
    self->parser = parser;
    return TRUE;
}

static gboolean replace_encoder(GstNvVideoEncFileSinkBin *self)
{
    if (self->encoder) {
        gst_element_set_state(self->encoder, GST_STATE_NULL);
        gst_element_set_state(self->parser, GST_STATE_NULL);
        gst_element_unlink(self->encoder, self->parser);
        gst_element_unlink(self->parser, self->mux);
        gst_bin_remove_many(GST_BIN(self), self->encoder, self->parser, NULL);
        self->encoder = NULL;
        self->parser = NULL;
    }
    if (!create_encoder(self))
        return FALSE;
    if (self->ghost) {
        GstPad *sink = gst_element_get_static_pad(self->encoder, "sink");
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost), sink);
        gst_object_unref(sink);
    }
    return TRUE;
}

/* Swaps the muxer for the container's; the bin keeps its current muxer when
 * the new one cannot be created or linked. */
static void replace_mux(GstNvVideoEncFileSinkBin *self)
{
    const gchar *name = mux_factory(self->container);
    if (!self->mux || !self->filesink)
        return;
    GstElementFactory *current = gst_element_get_factory(self->mux);
    if (current && g_strcmp0(GST_OBJECT_NAME(current), name) == 0)
        return;
    GstElement *mux = gst_element_factory_make(name, NULL);
    if (!mux) {
        GST_ERROR_OBJECT(self, "could not create %s; keeping the current container", name);
        return;
    }
    gst_element_set_state(self->mux, GST_STATE_NULL);
    if (self->parser)
        gst_element_unlink(self->parser, self->mux);
    gst_element_unlink(self->mux, self->filesink);
    gst_bin_remove(GST_BIN(self), self->mux);
    gst_bin_add(GST_BIN(self), mux);
    self->mux = mux;
    if (!gst_element_link(mux, self->filesink) ||
        (self->parser && !gst_element_link(self->parser, mux)))
        GST_ERROR_OBJECT(self, "could not link %s", name);
}

static void gst_nv_video_enc_file_sink_bin_set_property(GObject *object, guint property_id,
                                                        const GValue *value, GParamSpec *pspec)
{
    GstNvVideoEncFileSinkBin *self = (GstNvVideoEncFileSinkBin *)object;
    switch (property_id) {
        case PROP_OUTPUT_FILE:
            g_free(self->output_file);
            self->output_file = g_value_dup_string(value);
            g_object_set(self->filesink, "location", self->output_file, NULL);
            break;
        case PROP_BITRATE:
            self->bitrate = g_value_get_uint(value);
            if (self->encoder)
                g_object_set(self->encoder, "bitrate", self->bitrate, NULL);
            break;
        case PROP_CODEC: {
            guint codec = g_value_get_uint(value);
            gboolean rebuild = codec_is_h265(codec) != codec_is_h265(self->codec);
            self->codec = codec;
            if (rebuild || !self->encoder)
                replace_encoder(self);
            break;
        }
        case PROP_ENC_TYPE:
            self->enc_type = g_value_get_uint(value);
            if (self->encoder)
                g_object_set(self->encoder, "hw-encode", self->enc_type == 0, NULL);
            break;
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_CONTAINER:
            self->container = g_value_get_uint(value);
            if (self->container > CONTAINER_MKV)
                GST_WARNING_OBJECT(self, "unknown container %u; writing MP4", self->container);
            replace_mux(self);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
    }
}

static void gst_nv_video_enc_file_sink_bin_get_property(GObject *object, guint property_id,
                                                        GValue *value, GParamSpec *pspec)
{
    GstNvVideoEncFileSinkBin *self = (GstNvVideoEncFileSinkBin *)object;
    switch (property_id) {
        case PROP_OUTPUT_FILE:
            g_value_set_string(value, self->output_file);
            break;
        case PROP_BITRATE:
            g_value_set_uint(value, self->bitrate);
            break;
        case PROP_CODEC:
            g_value_set_uint(value, self->codec);
            break;
        case PROP_ENC_TYPE:
            g_value_set_uint(value, self->enc_type);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_CONTAINER:
            g_value_set_uint(value, self->container);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property_id, pspec);
    }
}

static void gst_nv_video_enc_file_sink_bin_finalize(GObject *object)
{
    GstNvVideoEncFileSinkBin *self = (GstNvVideoEncFileSinkBin *)object;
    g_free(self->output_file);
    G_OBJECT_CLASS(gst_nv_video_enc_file_sink_bin_parent_class)->finalize(object);
}

static void gst_nv_video_enc_file_sink_bin_class_init(GstNvVideoEncFileSinkBinClass *klass)
{
    GObjectClass *object = G_OBJECT_CLASS(klass);
    GstElementClass *element = GST_ELEMENT_CLASS(klass);
    object->set_property = gst_nv_video_enc_file_sink_bin_set_property;
    object->get_property = gst_nv_video_enc_file_sink_bin_get_property;
    object->finalize = gst_nv_video_enc_file_sink_bin_finalize;
    g_object_class_install_property(
        object, PROP_OUTPUT_FILE,
        g_param_spec_string("output-file", "Output file", "Output file path", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        object, PROP_BITRATE,
        g_param_spec_uint("bitrate", "Bitrate", "Encoded bitrate in bits per second", 0, G_MAXUINT,
                          4000000, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(object, PROP_CODEC,
                                    g_param_spec_uint("codec", "Codec", "0: H.264, 1 or 2: H.265",
                                                      0, CODEC_MAX, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(object, PROP_ENC_TYPE,
                                    g_param_spec_uint("enc-type", "Encoder type",
                                                      "0: hardware preferred, 1: software", 0, 1, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(object, PROP_GPU_ID,
                                    g_param_spec_uint("gpu-id", "GPU ID", "GPU device index", 0,
                                                      G_MAXUINT, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        object, PROP_CONTAINER,
        g_param_spec_uint("container", "Container", "Output container (0 or 1: MP4, 2: Matroska)",
                          0, G_MAXUINT, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    gst_element_class_add_static_pad_template(element, &sink_template);
    gst_element_class_set_static_metadata(element, "DeepStream encoder file sink bin", "Sink/Bin",
                                          "Encodes raw video and writes an MP4 or Matroska file",
                                          "mainstream contributors");
}

static void gst_nv_video_enc_file_sink_bin_init(GstNvVideoEncFileSinkBin *self)
{
    self->bitrate = 4000000;
    self->output_file = g_strdup("out.mp4");
    self->mux = gst_element_factory_make(mux_factory(0), NULL);
    self->filesink = gst_element_factory_make("filesink", NULL);
    if (!self->mux || !self->filesink)
        return;
    gst_bin_add_many(GST_BIN(self), self->mux, self->filesink, NULL);
    g_object_set(self->filesink, "location", self->output_file, NULL);
    if (!gst_element_link(self->mux, self->filesink) || !create_encoder(self))
        return;
    GstPad *sink = gst_element_get_static_pad(self->encoder, "sink");
    self->ghost = gst_ghost_pad_new("sink", sink);
    gst_pad_set_active(self->ghost, TRUE);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost);
    gst_object_unref(sink);
}

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvvideoencfilesinkbin", GST_RANK_NONE,
                                gst_nv_video_enc_file_sink_bin_get_type());
}

GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, nvvideoencfilesinkbin,
                  "DeepStream-compatible encoded file sink", plugin_init, "1.0", "BSD",
                  "mainstream", "https://github.com/grimen/mainstream")
