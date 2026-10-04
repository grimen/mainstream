/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvurisrcbin — clean-room GstBin matching the DS 9.1 gst-nvurisrcbin
 * factory / pad / property contract (ELEMENTS.md + gstdsnvurisrcbin.cpp
 * g_param_spec table). Inner graph: uridecodebin + nvv4l2decoder (when
 * that factory exists). Smart-record uses a parallel encoded branch when
 * enabled. ipc:// uses nvunixfdsrc. RTSP-reconnect remains an accepted no-op. disable-audio
 * defaults TRUE (video-only graphs).
 *
 * file-loop follows DS restart_stream_buf_prob: EOS is dropped, the source is
 * flush-seeked to 0, and PTS is rebased per pass so it stays monotonic. The
 * probe sits on the bin's own queue so it works with any decoder, not only
 * nvv4l2decoder. Decoded formats nvvideoconvert cannot take (e.g. Y444 from a
 * software decoder) go through a host videoconvert first.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvurisrcbin.h"
#include "gst-nvdssr.h"

#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_NUM_EXTRA_SURFACES 1
#define DEFAULT_GPU_DEVICE_ID 0
#define DEFAULT_CUDADEC_MEM_TYPE 0
#define DEFAULT_DROP_FRAME_INTERVAL 0
#define DEFAULT_SOURCE_TYPE 0
#define DEFAULT_DEC_SKIP_FRAME_TYPE 0
#define DEFAULT_BUFFER_MODE 3
#define DEFAULT_RTP_PROTOCOL 7
#define DEFAULT_LEAKY 0
#define DEFAULT_MAX_SIZE_BUFFERS 200
#define DEFAULT_LATENCY 100
#define DEFAULT_FILE_LOOP FALSE
#define DEFAULT_DISABLE_PASSTHROUGH FALSE
#define DEFAULT_LOW_LATENCY_MODE FALSE
#define DEFAULT_SMART_RECORD 0
#define DEFAULT_SMART_RECORD_PREFIX "Smart_Record"
#define DEFAULT_SMART_RECORD_CACHE 20
#define DEFAULT_SMART_RECORD_CONTAINER 0
#define DEFAULT_SMART_RECORD_MODE 0
#define DEFAULT_SMART_RECORD_DEFAULT_DURATION 20
#define DEFAULT_RTSP_RECONNECT_INTERVAL 0
#define DEFAULT_RTSP_INIT_RECONNECT_INTERVAL 0
#define DEFAULT_RTSP_RECONNECT_ATTEMPTS -1
#define DEFAULT_SOURCE_ID -1
#define DEFAULT_UDP_BUFFER_SIZE 524288
#define DEFAULT_DISABLE_AUDIO TRUE
#define DEFAULT_SEI_EXTRACT_DATA FALSE
#define DEFAULT_DROP_ON_LATENCY TRUE
#define DEFAULT_IPC_BUFFER_TIMESTAMP_COPY FALSE
#define DEFAULT_IPC_CONNECTION_ATTEMPTS -1
#define DEFAULT_IPC_CONNECTION_INTERVAL G_GUINT64_CONSTANT(1000000)
#define DEFAULT_SIMULATE_FPS_INTERVAL_MS 0

enum {
    PROP_0,
    PROP_URI,
    PROP_NUM_EXTRA_SURF,
    PROP_GPU_DEVICE_ID,
    PROP_CUDADEC_MEM_TYPE,
    PROP_DROP_FRAME_INTERVAL,
    PROP_SOURCE_TYPE,
    PROP_DEC_SKIP_FRAMES,
    PROP_BUFFER_MODE,
    PROP_RTSP_RECONNECT_ATTEMPTS,
    PROP_RTP_PROTOCOL,
    PROP_LEAKY,
    PROP_MAX_SIZE_BUFFERS,
    PROP_FILE_LOOP,
    PROP_DISABLE_PASSTHROUGH,
    PROP_DISABLE_AUDIO,
    PROP_SMART_RECORD,
    PROP_SMART_RECORD_DIR_PATH,
    PROP_SMART_RECORD_FILE_PREFIX,
    PROP_SMART_RECORD_VIDEO_CACHE,
    PROP_SMART_RECORD_CACHE,
    PROP_SMART_RECORD_CONTAINER,
    PROP_SMART_RECORD_MODE,
    PROP_SMART_RECORD_DEFAULT_DURATION,
    PROP_SMART_RECORD_STATUS,
    PROP_RTSP_RECONNECT_INTERVAL,
    PROP_RTSP_INIT_RECONNECT_INTERVAL,
    PROP_LATENCY,
    PROP_SOURCE_ID,
    PROP_UDP_BUFFER_SIZE,
    PROP_EXTRACT_SEI_TYPE5_DATA,
    PROP_LOW_LATENCY_MODE,
    PROP_SEI_UUID,
    PROP_DROP_ON_LATENCY,
    PROP_IPC_BUFFER_TIMESTAMP_COPY,
    PROP_IPC_SOCKET_PATH,
    PROP_IPC_CONNECTION_ATTEMPTS,
    PROP_IPC_CONNECTION_INTERVAL,
    PROP_SIMULATE_FPS_INTERVAL_MS
};

typedef struct _GstNvUriSrcBin GstNvUriSrcBin;
typedef struct _GstNvUriSrcBinClass GstNvUriSrcBinClass;

struct _GstNvUriSrcBinClass {
    GstBinClass parent_class;
};

struct _GstNvUriSrcBin {
    GstBin parent;
    GstElement *src_elem;
    GstElement *queue;
    GstElement *nvvidconv;
    GstElement *audio_convert;
    GstElement *audio_resample;
    GstElement *videoconvert;
    gboolean video_populated;
    gboolean audio_populated;
    NvDsSRContext *sr_ctx;

    /* file-loop state; touched from the queue streaming thread + seek task. */
    gboolean loop_started;
    gboolean loop_give_up;
    GstClockTime loop_offset;
    GstClockTime loop_max_end;

    gchar *uri;
    guint num_extra_surfaces;
    guint gpu_id;
    gint cudadec_memtype;
    guint drop_frame_interval;
    gint src_type;
    gint dec_skip_frames;
    gint buffer_mode;
    gint rtsp_reconnect_attempts;
    gint rtp_protocol;
    gint leaky;
    guint max_size_buffers;
    gboolean file_loop;
    gboolean disable_passthrough;
    gboolean disable_audio;
    gint smart_record;
    gchar *smart_rec_dir_path;
    gchar *smart_rec_file_prefix;
    guint smart_rec_cache;
    gint smart_rec_container;
    gint smart_rec_mode;
    guint smart_rec_default_duration;
    guint rtsp_reconnect_interval;
    guint init_rtsp_reconnect_interval;
    guint latency;
    gint source_id;
    guint udp_buffer_size;
    gboolean extract_sei_type5_data;
    gboolean low_latency_mode;
    gchar *sei_uuid;
    gboolean drop_on_latency;
    gboolean ipc_buffer_timestamp_copy;
    gchar *ipc_socket_path;
    gint ipc_connection_attempts;
    guint64 ipc_connection_interval;
    guint simulate_fps_interval_ms;
};

#define GST_TYPE_NV_URI_SRC_BIN (gst_nv_uri_src_bin_get_type())
#define GST_NV_URI_SRC_BIN(obj)                                                                    \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_URI_SRC_BIN, GstNvUriSrcBin))

G_DEFINE_TYPE(GstNvUriSrcBin, gst_nv_uri_src_bin, GST_TYPE_BIN);

#define GST_CAT_DEFAULT gst_nv_uri_src_bin_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_uri_src_bin_debug);

static GstStaticPadTemplate vsrc_template = GST_STATIC_PAD_TEMPLATE(
    "vsrc_%u", GST_PAD_SRC, GST_PAD_SOMETIMES,
    GST_STATIC_CAPS(GST_VIDEO_CAPS_MAKE_WITH_FEATURES(
        "memory:NVMM",
        "{ I420, NV12, P010_10LE, BGRx, RGBA, "
        "GRAY8 }") ";" GST_VIDEO_CAPS_MAKE("{ I420, P010_10LE, NV12, BGRx, RGBA, GRAY8 }")));

static GstStaticPadTemplate asrc_template = GST_STATIC_PAD_TEMPLATE(
    "asrc_%u", GST_PAD_SRC, GST_PAD_SOMETIMES, GST_STATIC_CAPS("audio/x-raw"));

static GType cudadec_memtype_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Memory type Device", "memtype_device"},
                                        {1, "Memory type Host Pinned", "memtype_pinned"},
                                        {2, "Memory type Unified", "memtype_unified"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinCudaDecMemType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType source_type_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Select source type based on URI scheme", "auto"},
                                        {1, "Supports any URI supported by GStreamer", "uri"},
                                        {2, "Customize for RTSP, supports smart recording", "rtsp"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinSourceType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType skip_frames_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Decode all frames", "decode_all"},
                                        {1, "Decode non-ref frames", "decode_non_ref"},
                                        {2, "decode key frames", "decode_key"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinSkipFrames", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType rtp_protocol_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "unknown", "rtp-unknown"},
                                        {1, "udp", "rtp-udp"},
                                        {2, "udp-mcast", "rtp-udp-mcast"},
                                        {4, "tcp", "rtp-tcp"},
                                        {7, "udp-udpmcast-tcp", "rtp-udp-udpmcast-tcp"},
                                        {10, "http", "rtp-http"},
                                        {20, "tls", "rtp-tls"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinRtpProtocol", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType buffer_mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Only use RTP timestamps", "unknown"},
                                        {1, "Slave receiver to sender clock", "slave"},
                                        {2, "Do low/high watermark buffering", "buffer"},
                                        {3, "Choose mode depending on stream live", "auto"},
                                        {4, "Synchronized sender and receiver clocks", "synced"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinBufferMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType leaky_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "No Leak", "no-leak"},
                                        {1, "Upstream Leak", "upstream-leak"},
                                        {2, "Downstream Leak", "downstream-leak"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinLeaky", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType smart_record_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "Disable Smart Record", "smart-rec-disable"},
        {1, "Trigger Smart Record through cloud messages only", "smart-rec-cloud"},
        {2, "Trigger Smart Record through cloud and local events", "smart-rec-multi"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinSmartRecordType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType smart_record_mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "Record audio and video if available", "smart-rec-mode-av"},
        {1, "Record video only if available", "smart-rec-mode-video"},
        {2, "Record audio only if available", "smart-rec-mode-audio"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinSmartRecordMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType smart_record_container_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "MP4 container", "smart-rec-mp4"},
                                        {1, "MKV container", "smart-rec-mkv"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvUriSrcBinSmartRecordContainer", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static gboolean has_prop(GObject *obj, const char *name)
{
    return g_object_class_find_property(G_OBJECT_GET_CLASS(obj), name) != NULL;
}

static void set_uint_prop(GObject *obj, const char *name, guint v)
{
    GParamSpec *ps;
    GValue val = G_VALUE_INIT;

    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(obj), name);
    if (!ps)
        return;
    g_value_init(&val, G_PARAM_SPEC_VALUE_TYPE(ps));
    if (G_VALUE_HOLDS_UINT(&val))
        g_value_set_uint(&val, v);
    else if (G_VALUE_HOLDS_INT(&val))
        g_value_set_int(&val, (gint)v);
    else if (G_VALUE_HOLDS_ENUM(&val))
        g_value_set_enum(&val, (gint)v);
    else {
        g_value_unset(&val);
        return;
    }
    g_object_set_property(obj, name, &val);
    g_value_unset(&val);
}

static void set_int_prop(GObject *obj, const char *name, gint v)
{
    GParamSpec *ps;
    GValue val = G_VALUE_INIT;

    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(obj), name);
    if (!ps)
        return;
    g_value_init(&val, G_PARAM_SPEC_VALUE_TYPE(ps));
    if (G_VALUE_HOLDS_INT(&val))
        g_value_set_int(&val, v);
    else if (G_VALUE_HOLDS_UINT(&val))
        g_value_set_uint(&val, v < 0 ? 0 : (guint)v);
    else if (G_VALUE_HOLDS_ENUM(&val))
        g_value_set_enum(&val, v);
    else {
        g_value_unset(&val);
        return;
    }
    g_object_set_property(obj, name, &val);
    g_value_unset(&val);
}

static void set_bool_prop(GObject *obj, const char *name, gboolean v)
{
    if (!has_prop(obj, name))
        return;
    g_object_set(obj, name, v, NULL);
}

static void set_str_prop(GObject *obj, const char *name, const gchar *v)
{
    if (!has_prop(obj, name))
        return;
    g_object_set(obj, name, v, NULL);
}

static gboolean factory_exists(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean nvv4l2_handles_caps(GstCaps *caps)
{
    GstElementFactory *f;
    const GList *tmpl;
    gboolean ok = FALSE;

    if (!caps)
        return FALSE;
    f = gst_element_factory_find("nvv4l2decoder");
    if (!f)
        return FALSE;
    for (tmpl = gst_element_factory_get_static_pad_templates(f); tmpl; tmpl = tmpl->next) {
        GstStaticPadTemplate *st = tmpl->data;
        GstCaps *tc;

        if (st->direction != GST_PAD_SINK)
            continue;
        tc = gst_static_caps_get(&st->static_caps);
        ok = tc && gst_caps_can_intersect(caps, tc);
        if (tc)
            gst_caps_unref(tc);
        if (ok)
            break;
    }
    gst_object_unref(f);
    return ok;
}

/* TRY=0, EXPOSE=1, SKIP=2 — GstAutoplugSelectResult (not in public headers). */
static gint on_autoplug_select(GstElement *dbin, GstPad *pad, GstCaps *caps,
                               GstElementFactory *factory, gpointer user)
{
    const gchar *name;
    const gchar *klass;

    (void)dbin;
    (void)pad;
    (void)user;
    name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
    if (name && g_str_has_prefix(name, "nvv4l2decoder"))
        return 0;
    if (!factory_exists("nvv4l2decoder") || !nvv4l2_handles_caps(caps))
        return 0;
    klass = gst_element_factory_get_metadata(factory, GST_ELEMENT_METADATA_KLASS);
    if (klass && strstr(klass, "Decoder") && strstr(klass, "Video")) {
        GST_DEBUG("skip autoplug decoder %s; prefer nvv4l2decoder", name ? name : "?");
        return 2;
    }
    return 0;
}

static GstPadProbeReturn fps_throttle_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvUriSrcBin *self = user;

    (void)pad;
    if ((info->type & GST_PAD_PROBE_TYPE_BUFFER) && self->simulate_fps_interval_ms > 0)
        g_usleep(self->simulate_fps_interval_ms * 1000);
    return GST_PAD_PROBE_OK;
}

static void configure_nvv4l2decoder(GstNvUriSrcBin *self, GObject *object)
{
    set_int_prop(object, "skip-frames", self->dec_skip_frames);
    set_bool_prop(object, "enable-max-performance", TRUE);
    set_uint_prop(object, "gpu-id", self->gpu_id);
    set_int_prop(object, "cudadec-memtype", self->cudadec_memtype);
    set_uint_prop(object, "drop-frame-interval", self->drop_frame_interval);
    set_bool_prop(object, "low-latency-mode", self->low_latency_mode);
    set_bool_prop(object, "extract-sei-type5-data", self->extract_sei_type5_data);
    set_str_prop(object, "sei-uuid", self->sei_uuid);
    set_uint_prop(object, "num-extra-surfaces", self->num_extra_surfaces);
    set_bool_prop(object, "va-memory", TRUE);
    /* hw-decode is not a DS nvurisrcbin property; nvv4l2decoder default TRUE. */
    if (self->simulate_fps_interval_ms > 0 && GST_IS_ELEMENT(object)) {
        GstPad *sink = gst_element_get_static_pad(GST_ELEMENT(object), "sink");
        if (sink) {
            gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, fps_throttle_probe, self, NULL);
            gst_object_unref(sink);
        }
    }
}

static void on_child_added(GstChildProxy *proxy, GObject *object, gchar *name, gpointer user)
{
    GstNvUriSrcBin *self = user;
    const gchar *fname = "";

    (void)proxy;
    if (GST_IS_ELEMENT(object)) {
        GstElementFactory *f = gst_element_get_factory(GST_ELEMENT(object));
        if (f)
            fname = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
    }
    if (name && g_str_has_prefix(name, "decodebin")) {
        g_signal_connect(object, "child-added", G_CALLBACK(on_child_added), self);
        if (g_signal_lookup("autoplug-select", G_OBJECT_TYPE(object)))
            g_signal_connect(object, "autoplug-select", G_CALLBACK(on_autoplug_select), self);
    }
    if (name && (g_str_has_prefix(name, "h264parse") || g_str_has_prefix(name, "h265parse")))
        set_int_prop(object, "config-interval", -1);
    if (name && g_str_has_prefix(name, "fakesink"))
        set_bool_prop(object, "enable-last-sample", FALSE);
    if ((name && g_str_has_prefix(name, "nvv4l2decoder")) ||
        (fname && g_str_has_prefix(fname, "nvv4l2decoder")))
        configure_nvv4l2decoder(self, object);
}

static void on_source_setup(GstElement *dbin, GstElement *src, gpointer user)
{
    GstNvUriSrcBin *self = user;

    (void)dbin;
    set_uint_prop(G_OBJECT(src), "latency", self->latency);
    set_bool_prop(G_OBJECT(src), "drop-on-latency", self->drop_on_latency);
    set_uint_prop(G_OBJECT(src), "udp-buffer-size", self->udp_buffer_size);
    set_int_prop(G_OBJECT(src), "buffer-mode", self->buffer_mode);
}

static gboolean loop_enabled(GstNvUriSrcBin *self)
{
    return self->file_loop && self->uri && g_str_has_prefix(self->uri, "file:");
}

static void loop_seek_to_start(GstElement *element, gpointer user)
{
    GstNvUriSrcBin *self = GST_NV_URI_SRC_BIN(element);
    GstPad *sink = NULL;
    GstEvent *seek;

    (void)user;
    GST_OBJECT_LOCK(self);
    if (self->queue)
        sink = gst_element_get_static_pad(self->queue, "sink");
    GST_OBJECT_UNLOCK(self);
    if (!sink)
        return;
    seek = gst_event_new_seek(1.0, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT,
                              GST_SEEK_TYPE_SET, 0, GST_SEEK_TYPE_NONE, GST_CLOCK_TIME_NONE);
    /* Pushing on a sink pad sends the seek upstream into uridecodebin. */
    if (!gst_pad_push_event(sink, seek)) {
        GST_WARNING_OBJECT(self, "file-loop seek failed; ending stream");
        g_atomic_int_set(&self->loop_give_up, TRUE);
        gst_pad_send_event(sink, gst_event_new_eos());
    }
    gst_object_unref(sink);
}

static GstPadProbeReturn loop_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvUriSrcBin *self = user;

    (void)pad;
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER) {
        GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
        GstClockTime end;

        if (self->loop_offset > 0) {
            buf = gst_buffer_make_writable(buf);
            if (GST_BUFFER_PTS_IS_VALID(buf))
                GST_BUFFER_PTS(buf) += self->loop_offset;
            if (GST_BUFFER_DTS_IS_VALID(buf))
                GST_BUFFER_DTS(buf) += self->loop_offset;
            GST_PAD_PROBE_INFO_DATA(info) = buf;
        }
        if (GST_BUFFER_PTS_IS_VALID(buf)) {
            end = GST_BUFFER_PTS(buf) +
                  (GST_BUFFER_DURATION_IS_VALID(buf) ? GST_BUFFER_DURATION(buf) : 0);
            if (!GST_CLOCK_TIME_IS_VALID(self->loop_max_end) || end > self->loop_max_end)
                self->loop_max_end = end;
        }
        return GST_PAD_PROBE_OK;
    }
    if (info->type & (GST_PAD_PROBE_TYPE_EVENT_BOTH | GST_PAD_PROBE_TYPE_EVENT_FLUSH)) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);

        switch (GST_EVENT_TYPE(ev)) {
            case GST_EVENT_EOS:
                if (g_atomic_int_get(&self->loop_give_up))
                    return GST_PAD_PROBE_OK;
                if (GST_CLOCK_TIME_IS_VALID(self->loop_max_end))
                    self->loop_offset = self->loop_max_end;
                self->loop_started = TRUE;
                gst_element_call_async(GST_ELEMENT(self), loop_seek_to_start, NULL, NULL);
                return GST_PAD_PROBE_DROP;
            case GST_EVENT_SEGMENT:
                /* The sink pad drops its sticky segment on flush before probes
                 * run, so every pass needs one. Keep it open-ended so rebased
                 * PTS is never clipped against the clip duration. */
                {
                    const GstSegment *in;
                    GstSegment seg;

                    gst_event_parse_segment(ev, &in);
                    if (in->format != GST_FORMAT_TIME || !GST_CLOCK_TIME_IS_VALID(in->stop))
                        return GST_PAD_PROBE_OK;
                    gst_segment_copy_into(in, &seg);
                    seg.stop = GST_CLOCK_TIME_NONE;
                    seg.duration = GST_CLOCK_TIME_NONE;
                    gst_event_unref(ev);
                    GST_PAD_PROBE_INFO_DATA(info) = gst_event_new_segment(&seg);
                    return GST_PAD_PROBE_OK;
                }
            case GST_EVENT_FLUSH_START:
            case GST_EVENT_FLUSH_STOP:
                return self->loop_started ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
            case GST_EVENT_QOS:
                /* Timestamps restart each pass; downstream QOS would drop frames. */
                return GST_PAD_PROBE_DROP;
            default:
                break;
        }
    }
    return GST_PAD_PROBE_OK;
}

static void loop_reset(GstNvUriSrcBin *self)
{
    self->loop_started = FALSE;
    self->loop_give_up = FALSE;
    self->loop_offset = 0;
    self->loop_max_end = GST_CLOCK_TIME_NONE;
}

static gboolean nvvidconv_accepts(GstElement *nvvidconv, GstCaps *caps)
{
    GstPad *sink = gst_element_get_static_pad(nvvidconv, "sink");
    GstCaps *accepted;
    gboolean ok;

    if (!sink)
        return FALSE;
    accepted = gst_pad_query_caps(sink, NULL);
    ok = accepted && caps && gst_caps_can_intersect(caps, accepted);
    if (accepted)
        gst_caps_unref(accepted);
    gst_object_unref(sink);
    return ok;
}

static gboolean ghost_src(GstNvUriSrcBin *self, GstElement *tail, const char *pad_name,
                          GstStaticPadTemplate *tmpl)
{
    GstPad *src, *ghost;
    GstPadTemplate *pt;
    gboolean ok;

    src = gst_element_get_static_pad(tail, "src");
    if (!src)
        return FALSE;
    pt = gst_static_pad_template_get(tmpl);
    ghost = gst_ghost_pad_new_from_template(pad_name, src, pt);
    gst_object_unref(pt);
    gst_object_unref(src);
    if (!ghost)
        return FALSE;
    gst_pad_set_active(ghost, TRUE);
    ok = gst_element_add_pad(GST_ELEMENT(self), ghost);
    return ok;
}

static gpointer sr_done(NvDsSRRecordingInfo *info, gpointer user_data)
{
    GstNvUriSrcBin *self = user_data;
    g_signal_emit_by_name(self, "sr-done", info, NULL);
    return NULL;
}

static void start_sr(GstNvUriSrcBin *self, gpointer session_ptr, guint start, guint duration,
                     gpointer user_data, gpointer unused)
{
    NvDsSRSessionId local_session = 0;
    (void)unused;
    if (self->sr_ctx && NvDsSRStart(self->sr_ctx, session_ptr ? session_ptr : &local_session, start,
                                    duration, user_data ? user_data : self) != NVDSSR_STATUS_OK)
        GST_WARNING_OBJECT(self, "smart recording could not start");
}

static void stop_sr(GstNvUriSrcBin *self, guint session, gpointer unused)
{
    (void)unused;
    if (self->sr_ctx && NvDsSRStop(self->sr_ctx, session) != NVDSSR_STATUS_OK)
        GST_WARNING_OBJECT(self, "smart recording could not stop");
}

/* Record a decoded source through an independent encoded branch. This keeps
 * the source's public decoded pad unchanged while feeding gst-nvdssr actual
 * H264 access units and allowing start-sr to select the cached interval. */
static GstElement *build_sr_branch(GstNvUriSrcBin *self, GstElement *tail)
{
    GstElement *tee, *main_queue, *main_convert, *rec_queue, *convert, *capsfilter, *encoder,
        *parser;
    NvDsSRInitParams params = {0};
    GstCaps *caps;
    GstElement *recordbin;

    params.callback = sr_done;
    params.containerType =
        self->smart_rec_container == 1 ? NVDSSR_CONTAINER_MKV : NVDSSR_CONTAINER_MP4;
    params.fileNamePrefix = self->smart_rec_file_prefix;
    params.dirpath = self->smart_rec_dir_path;
    params.cacheSize = self->smart_rec_cache;
    params.defaultDuration = self->smart_rec_default_duration;
    if (NvDsSRCreate(&self->sr_ctx, &params) != NVDSSR_STATUS_OK)
        return NULL;
    recordbin = self->sr_ctx->recordbin;
    tee = gst_element_factory_make("tee", "sr_tee");
    main_queue = gst_element_factory_make("queue", "sr_main_queue");
    main_convert = gst_element_factory_make("nvvideoconvert", "sr_main_convert");
    rec_queue = gst_element_factory_make("queue", "sr_record_queue");
    convert = gst_element_factory_make("nvvideoconvert", "sr_convert");
    capsfilter = gst_element_factory_make("capsfilter", "sr_i420");
    encoder = gst_element_factory_make("x264enc", "sr_encoder");
    parser = gst_element_factory_make("h264parse", "sr_parser");
    if (!tee || !main_queue || !main_convert || !rec_queue || !convert || !capsfilter || !encoder ||
        !parser)
        return NULL;
    caps = gst_caps_from_string("video/x-raw,format=I420");
    g_object_set(capsfilter, "caps", caps, NULL);
    gst_caps_unref(caps);
    g_object_set(encoder, "tune", 4, "key-int-max", 15, "bframes", 0, NULL);
    gst_bin_add_many(GST_BIN(self), tee, main_queue, main_convert, rec_queue, convert, capsfilter,
                     encoder, parser, recordbin, NULL);
    if (!gst_element_link(tail, tee) ||
        !gst_element_link_many(tee, main_queue, main_convert, NULL) ||
        !gst_element_link_many(tee, rec_queue, convert, capsfilter, encoder, parser, recordbin,
                               NULL))
        return NULL;
    gst_element_sync_state_with_parent(tee);
    gst_element_sync_state_with_parent(main_queue);
    gst_element_sync_state_with_parent(main_convert);
    gst_element_sync_state_with_parent(rec_queue);
    gst_element_sync_state_with_parent(convert);
    gst_element_sync_state_with_parent(capsfilter);
    gst_element_sync_state_with_parent(encoder);
    gst_element_sync_state_with_parent(parser);
    gst_element_sync_state_with_parent(recordbin);
    return main_convert;
}

/* Decoder templates list memory:NVMM ahead of memory:VAMemory. Structure 0
 * alone therefore misses a VA or DMA-BUF decoder, nvvideoconvert prefers raw
 * against an ANY sink, and the device surface is destroyed before IPC export.
 * A host NVMM tag has neither feature, so CPU decode stays on raw memory. */
static gboolean caps_offer_device_memory(const GstCaps *caps)
{
    guint i;

    if (!caps || gst_caps_is_any(caps) || gst_caps_is_empty(caps))
        return FALSE;
    for (i = 0; i < gst_caps_get_size(caps); i++) {
        const GstCapsFeatures *features = gst_caps_get_features(caps, i);
        if (features && (gst_caps_features_contains(features, "memory:VAMemory") ||
                         gst_caps_features_contains(features, "memory:DMABuf")))
            return TRUE;
    }
    return FALSE;
}

static gboolean populate_video(GstNvUriSrcBin *self, GstPad *pad, GstCaps *caps)
{
    GstPad *sink;
    GstElement *tail;

    if (self->video_populated)
        return TRUE;
    self->queue = gst_element_factory_make("queue", "nvurisrc_bin_queue");
    if (!self->queue)
        return FALSE;
    g_object_set(self->queue, "leaky", self->leaky, "max-size-buffers", self->max_size_buffers,
                 NULL);
    if (loop_enabled(self)) {
        GstPad *qsink = gst_element_get_static_pad(self->queue, "sink");
        loop_reset(self);
        gst_pad_add_probe(qsink,
                          GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_BOTH |
                              GST_PAD_PROBE_TYPE_EVENT_FLUSH,
                          loop_probe, self, NULL);
        gst_object_unref(qsink);
    }
    gst_bin_add(GST_BIN(self), self->queue);
    gst_element_sync_state_with_parent(self->queue);
    tail = self->queue;

    /* Keep VAMemory through decode, then convert for streammux's NVMM/raw sink. */
    self->nvvidconv = gst_element_factory_make("nvvideoconvert", "nvurisrc_bin_nvvidconv_elem");
    if (self->nvvidconv) {
        set_bool_prop(G_OBJECT(self->nvvidconv), "disable-passthrough", self->disable_passthrough);
        set_uint_prop(G_OBJECT(self->nvvidconv), "gpu-id", self->gpu_id);
        gst_bin_add(GST_BIN(self), self->nvvidconv);
        gst_element_sync_state_with_parent(self->nvvidconv);
        /* Software decoders can emit formats nvvideoconvert does not take. */
        if (!nvvidconv_accepts(self->nvvidconv, caps) && factory_exists("videoconvert")) {
            self->videoconvert =
                gst_element_factory_make("videoconvert", "nvurisrc_bin_videoconvert");
        }
        if (self->videoconvert) {
            gst_bin_add(GST_BIN(self), self->videoconvert);
            gst_element_sync_state_with_parent(self->videoconvert);
            if (gst_element_link(self->queue, self->videoconvert))
                tail = self->videoconvert;
            else {
                gst_element_set_state(self->videoconvert, GST_STATE_NULL);
                gst_bin_remove(GST_BIN(self), self->videoconvert);
                self->videoconvert = NULL;
            }
        }
        if (gst_element_link(tail, self->nvvidconv))
            tail = self->nvvidconv;
        else {
            gst_element_set_state(self->nvvidconv, GST_STATE_NULL);
            gst_bin_remove(GST_BIN(self), self->nvvidconv);
            self->nvvidconv = NULL;
        }
        /* VA decode must negotiate a device output from nvvideoconvert so
         * its VAMemory buffer reaches HIP without a raw host bridge. */
        if (self->nvvidconv && caps_offer_device_memory(caps)) {
            GstElement *device_caps = gst_element_factory_make("capsfilter", "nvurisrc_bin_nvmm");
            GstCaps *nvmm = gst_caps_from_string("video/x-raw(memory:NVMM),format=(string)NV12");
            if (!device_caps || !nvmm) {
                if (device_caps)
                    gst_object_unref(device_caps);
                if (nvmm)
                    gst_caps_unref(nvmm);
                return FALSE;
            }
            g_object_set(device_caps, "caps", nvmm, NULL);
            gst_caps_unref(nvmm);
            gst_bin_add(GST_BIN(self), device_caps);
            gst_element_sync_state_with_parent(device_caps);
            if (!gst_element_link(tail, device_caps))
                return FALSE;
            tail = device_caps;
        }
    }

    if (self->smart_record != 0) {
        /* Cloud-only and cloud/local modes both need an encoded branch;
         * the mode controls who sends start-sr, not whether recording exists. */
        tail = build_sr_branch(self, tail);
        if (!tail)
            return FALSE;
    }
    if (!ghost_src(self, tail, "vsrc_0", &vsrc_template))
        return FALSE;
    sink = gst_element_get_static_pad(self->queue, "sink");
    if (!sink || gst_pad_link(pad, sink) != GST_PAD_LINK_OK) {
        if (sink)
            gst_object_unref(sink);
        return FALSE;
    }
    gst_object_unref(sink);
    self->video_populated = TRUE;
    return TRUE;
}

static gboolean populate_audio(GstNvUriSrcBin *self, GstPad *pad)
{
    GstPad *sink;

    if (self->audio_populated)
        return TRUE;
    self->audio_convert = gst_element_factory_make("audioconvert", "nvurisrc_bin_audioconvert");
    self->audio_resample = gst_element_factory_make("audioresample", "nvurisrc_bin_audioresample");
    if (!self->audio_convert || !self->audio_resample)
        return FALSE;
    gst_bin_add_many(GST_BIN(self), self->audio_convert, self->audio_resample, NULL);
    if (!gst_element_link(self->audio_convert, self->audio_resample))
        return FALSE;
    gst_element_sync_state_with_parent(self->audio_convert);
    gst_element_sync_state_with_parent(self->audio_resample);
    if (!ghost_src(self, self->audio_resample, "asrc_0", &asrc_template))
        return FALSE;
    sink = gst_element_get_static_pad(self->audio_convert, "sink");
    if (!sink || gst_pad_link(pad, sink) != GST_PAD_LINK_OK) {
        if (sink)
            gst_object_unref(sink);
        return FALSE;
    }
    gst_object_unref(sink);
    self->audio_populated = TRUE;
    return TRUE;
}

static void on_pad_added(GstElement *decodebin, GstPad *pad, gpointer user)
{
    GstNvUriSrcBin *self = user;
    GstCaps *caps;
    const GstStructure *str;
    const gchar *name;

    (void)decodebin;
    caps = gst_pad_get_current_caps(pad);
    if (!caps)
        caps = gst_pad_query_caps(pad, NULL);
    if (!caps || gst_caps_is_empty(caps) || gst_caps_get_size(caps) == 0) {
        if (caps)
            gst_caps_unref(caps);
        return;
    }
    str = gst_caps_get_structure(caps, 0);
    name = gst_structure_get_name(str);
    if (name && g_str_has_prefix(name, "video")) {
        if (!populate_video(self, pad, caps))
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Failed to link video pad"), (NULL));
    }
    else if (name && g_str_has_prefix(name, "audio") && !self->disable_audio) {
        if (!populate_audio(self, pad))
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Failed to link audio pad"), (NULL));
    }
    gst_caps_unref(caps);
}

static gboolean is_ipc_uri(const gchar *uri)
{
    const gchar *scheme = uri ? g_uri_peek_scheme(uri) : NULL;
    return scheme && g_ascii_strcasecmp(scheme, "ipc") == 0;
}

static gchar *ipc_path_from_uri(const gchar *uri)
{
    GUri *parsed = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
    gchar *path = NULL;
    if (parsed && g_uri_get_scheme(parsed) &&
        g_ascii_strcasecmp(g_uri_get_scheme(parsed), "ipc") == 0 &&
        (!g_uri_get_host(parsed) || !*g_uri_get_host(parsed)) &&
        !g_uri_get_userinfo(parsed) &&
        g_uri_get_port(parsed) == -1 && !g_uri_get_query(parsed) &&
        !g_uri_get_fragment(parsed)) {
        const gchar *value = g_uri_get_path(parsed);
        if (value && value[0] == '/' && value[1])
            path = g_strdup(value);
    }
    if (parsed)
        g_uri_unref(parsed);
    return path;
}

static gboolean populate_uri_bin(GstNvUriSrcBin *self)
{
    if (is_ipc_uri(self->uri)) {
        gchar *uri_path = ipc_path_from_uri(self->uri);
        const gchar *path = self->ipc_socket_path ? self->ipc_socket_path : uri_path;
        if (!uri_path || !path || path[0] != '/' || !path[1]) {
            GST_ELEMENT_ERROR(self, RESOURCE, SETTINGS, ("Invalid ipc:// socket path"),
                              ("uri=%s", self->uri));
            g_free(uri_path);
            return FALSE;
        }
        self->src_elem = gst_element_factory_make("nvunixfdsrc", "nvurisrc_bin_src_elem");
        if (!self->src_elem) {
            GST_ELEMENT_ERROR(self, RESOURCE, NOT_FOUND, ("Could not create nvunixfdsrc"),
                              (NULL));
            g_free(uri_path);
            return FALSE;
        }
        g_object_set(self->src_elem, "socket-path", path, "connection-attempts",
                     self->ipc_connection_attempts, "connection-interval",
                     self->ipc_connection_interval, "buffer-timestamp-copy",
                     self->ipc_buffer_timestamp_copy, NULL);
        gst_bin_add(GST_BIN(self), self->src_elem);
        if (!ghost_src(self, self->src_elem, "vsrc_0", &vsrc_template)) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Failed to expose IPC video pad"),
                              (NULL));
            g_free(uri_path);
            return FALSE;
        }
        self->video_populated = TRUE;
        g_free(uri_path);
        return TRUE;
    }
    self->src_elem = gst_element_factory_make("uridecodebin", "nvurisrc_bin_src_elem");
    if (!self->src_elem) {
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Could not create element 'uridecodebin'"),
                          (NULL));
        return FALSE;
    }
    if (self->uri)
        g_object_set(self->src_elem, "uri", self->uri, NULL);
    if (self->disable_audio && has_prop(G_OBJECT(self->src_elem), "caps")) {
        GstCaps *vcaps = gst_caps_from_string("video/x-raw; video/x-raw(memory:NVMM); "
                                              "video/x-raw(memory:VAMemory); "
                                              "video/x-raw(memory:DMABuf)");
        g_object_set(self->src_elem, "caps", vcaps, NULL);
        gst_caps_unref(vcaps);
    }
    g_signal_connect(self->src_elem, "pad-added", G_CALLBACK(on_pad_added), self);
    g_signal_connect(self->src_elem, "child-added", G_CALLBACK(on_child_added), self);
    if (g_signal_lookup("autoplug-select", G_OBJECT_TYPE(self->src_elem)))
        g_signal_connect(self->src_elem, "autoplug-select", G_CALLBACK(on_autoplug_select), self);
    g_signal_connect(self->src_elem, "source-setup", G_CALLBACK(on_source_setup), self);
    g_signal_connect_swapped(self->src_elem, "no-more-pads", G_CALLBACK(gst_element_no_more_pads),
                             self);
    gst_bin_add(GST_BIN(self), self->src_elem);
    return TRUE;
}

static GList *collect_iterator_objects(GstIterator *it)
{
    GList *out = NULL;
    GstIteratorResult r;

    for (;;) {
        GValue v = G_VALUE_INIT;
        r = gst_iterator_next(it, &v);
        if (r == GST_ITERATOR_OK) {
            out = g_list_prepend(out, gst_object_ref(g_value_get_object(&v)));
            g_value_unset(&v);
        }
        else if (r == GST_ITERATOR_RESYNC) {
            g_list_free_full(out, gst_object_unref);
            out = NULL;
            gst_iterator_resync(it);
        }
        else {
            break;
        }
    }
    return out;
}

static void teardown_bin(GstNvUriSrcBin *self)
{
    GstIterator *it;
    GList *pads, *elems, *l;

    if (self->sr_ctx) {
        /* Release the context while its record bin is still parented here. */
        NvDsSRDestroy(self->sr_ctx);
        self->sr_ctx = NULL;
    }

    /* A pending file-loop seek looks the queue up under this lock. */
    GST_OBJECT_LOCK(self);
    self->queue = NULL;
    GST_OBJECT_UNLOCK(self);

    it = gst_element_iterate_src_pads(GST_ELEMENT(self));
    pads = collect_iterator_objects(it);
    gst_iterator_free(it);
    for (l = pads; l; l = l->next) {
        GstPad *pad = l->data;
        if (GST_IS_GHOST_PAD(pad))
            gst_ghost_pad_set_target(GST_GHOST_PAD(pad), NULL);
        gst_element_remove_pad(GST_ELEMENT(self), pad);
        gst_object_unref(pad);
    }
    g_list_free(pads);

    it = gst_bin_iterate_elements(GST_BIN(self));
    elems = collect_iterator_objects(it);
    gst_iterator_free(it);
    for (l = elems; l; l = l->next) {
        GstElement *e = l->data;
        gst_element_set_state(e, GST_STATE_NULL);
        gst_bin_remove(GST_BIN(self), e);
        gst_object_unref(e);
    }
    g_list_free(elems);

    self->src_elem = NULL;
    self->videoconvert = NULL;
    self->nvvidconv = NULL;
    self->audio_convert = NULL;
    self->audio_resample = NULL;
    self->video_populated = FALSE;
    self->audio_populated = FALSE;
    self->sr_ctx = NULL;
}

static GstStateChangeReturn gst_nv_uri_src_bin_change_state(GstElement *element,
                                                            GstStateChange transition)
{
    GstNvUriSrcBin *self = GST_NV_URI_SRC_BIN(element);
    GstStateChangeReturn ret;

    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        if (!self->src_elem && !populate_uri_bin(self))
            return GST_STATE_CHANGE_FAILURE;
    }
    ret = GST_ELEMENT_CLASS(gst_nv_uri_src_bin_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        teardown_bin(self);
    return ret;
}

static void gst_nv_uri_src_bin_set_property(GObject *obj, guint prop_id, const GValue *value,
                                            GParamSpec *pspec)
{
    GstNvUriSrcBin *self = GST_NV_URI_SRC_BIN(obj);

    switch (prop_id) {
        case PROP_URI:
            if (self->src_elem && is_ipc_uri(self->uri) !=
                                      is_ipc_uri(g_value_get_string(value))) {
                GST_ELEMENT_WARNING(self, RESOURCE, SETTINGS,
                                    ("Cannot change URI scheme while READY"),
                                    ("Set the source to NULL before switching to or from ipc://"));
                break;
            }
            g_free(self->uri);
            self->uri = g_value_dup_string(value);
            if (self->src_elem && has_prop(G_OBJECT(self->src_elem), "uri"))
                g_object_set(self->src_elem, "uri", self->uri, NULL);
            else if (self->src_elem && is_ipc_uri(self->uri) && !self->ipc_socket_path) {
                gchar *path = ipc_path_from_uri(self->uri);
                if (path)
                    g_object_set(self->src_elem, "socket-path", path, NULL);
                g_free(path);
            }
            break;
        case PROP_NUM_EXTRA_SURF:
            self->num_extra_surfaces = g_value_get_uint(value);
            break;
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_CUDADEC_MEM_TYPE:
            self->cudadec_memtype = g_value_get_enum(value);
            break;
        case PROP_DROP_FRAME_INTERVAL:
            self->drop_frame_interval = g_value_get_uint(value);
            break;
        case PROP_SOURCE_TYPE:
            self->src_type = g_value_get_enum(value);
            break;
        case PROP_DEC_SKIP_FRAMES:
            self->dec_skip_frames = g_value_get_enum(value);
            break;
        case PROP_BUFFER_MODE:
            self->buffer_mode = g_value_get_enum(value);
            break;
        case PROP_RTSP_RECONNECT_ATTEMPTS:
            self->rtsp_reconnect_attempts = g_value_get_int(value);
            if (self->rtsp_reconnect_attempts == 0)
                self->rtsp_reconnect_attempts = DEFAULT_RTSP_RECONNECT_ATTEMPTS;
            break;
        case PROP_RTP_PROTOCOL:
            self->rtp_protocol = g_value_get_enum(value);
            break;
        case PROP_LEAKY:
            self->leaky = g_value_get_enum(value);
            break;
        case PROP_MAX_SIZE_BUFFERS:
            self->max_size_buffers = g_value_get_uint(value);
            break;
        case PROP_FILE_LOOP:
            self->file_loop = g_value_get_boolean(value);
            break;
        case PROP_DISABLE_PASSTHROUGH:
            self->disable_passthrough = g_value_get_boolean(value);
            break;
        case PROP_DISABLE_AUDIO:
            self->disable_audio = g_value_get_boolean(value);
            break;
        case PROP_SMART_RECORD:
            self->smart_record = g_value_get_enum(value);
            break;
        case PROP_SMART_RECORD_DIR_PATH:
            g_free(self->smart_rec_dir_path);
            self->smart_rec_dir_path = g_value_dup_string(value);
            break;
        case PROP_SMART_RECORD_FILE_PREFIX:
            g_free(self->smart_rec_file_prefix);
            self->smart_rec_file_prefix = g_value_dup_string(value);
            break;
        case PROP_SMART_RECORD_VIDEO_CACHE:
        case PROP_SMART_RECORD_CACHE:
            self->smart_rec_cache = g_value_get_uint(value);
            break;
        case PROP_SMART_RECORD_CONTAINER:
            self->smart_rec_container = g_value_get_enum(value);
            break;
        case PROP_SMART_RECORD_MODE:
            self->smart_rec_mode = g_value_get_enum(value);
            break;
        case PROP_SMART_RECORD_DEFAULT_DURATION:
            self->smart_rec_default_duration = g_value_get_uint(value);
            break;
        case PROP_RTSP_RECONNECT_INTERVAL:
            self->rtsp_reconnect_interval = g_value_get_uint(value);
            break;
        case PROP_RTSP_INIT_RECONNECT_INTERVAL:
            self->init_rtsp_reconnect_interval = g_value_get_uint(value);
            break;
        case PROP_LATENCY:
            self->latency = g_value_get_uint(value);
            break;
        case PROP_SOURCE_ID:
            self->source_id = g_value_get_int(value);
            break;
        case PROP_UDP_BUFFER_SIZE:
            self->udp_buffer_size = g_value_get_uint(value);
            break;
        case PROP_EXTRACT_SEI_TYPE5_DATA:
            self->extract_sei_type5_data = g_value_get_boolean(value);
            break;
        case PROP_LOW_LATENCY_MODE:
            self->low_latency_mode = g_value_get_boolean(value);
            break;
        case PROP_SEI_UUID:
            g_free(self->sei_uuid);
            self->sei_uuid = g_value_dup_string(value);
            break;
        case PROP_DROP_ON_LATENCY:
            self->drop_on_latency = g_value_get_boolean(value);
            break;
        case PROP_IPC_BUFFER_TIMESTAMP_COPY:
            self->ipc_buffer_timestamp_copy = g_value_get_boolean(value);
            if (self->src_elem && has_prop(G_OBJECT(self->src_elem), "buffer-timestamp-copy"))
                g_object_set(self->src_elem, "buffer-timestamp-copy",
                             self->ipc_buffer_timestamp_copy, NULL);
            break;
        case PROP_IPC_SOCKET_PATH:
            g_free(self->ipc_socket_path);
            self->ipc_socket_path = g_value_dup_string(value);
            if (self->src_elem && is_ipc_uri(self->uri)) {
                gchar *uri_path = ipc_path_from_uri(self->uri);
                g_object_set(self->src_elem, "socket-path",
                             self->ipc_socket_path ? self->ipc_socket_path : uri_path, NULL);
                g_free(uri_path);
            }
            break;
        case PROP_IPC_CONNECTION_ATTEMPTS:
            self->ipc_connection_attempts = g_value_get_int(value);
            if (self->src_elem && is_ipc_uri(self->uri))
                g_object_set(self->src_elem, "connection-attempts",
                             self->ipc_connection_attempts, NULL);
            break;
        case PROP_IPC_CONNECTION_INTERVAL:
            self->ipc_connection_interval = g_value_get_uint64(value);
            if (self->src_elem && is_ipc_uri(self->uri))
                g_object_set(self->src_elem, "connection-interval",
                             self->ipc_connection_interval, NULL);
            break;
        case PROP_SIMULATE_FPS_INTERVAL_MS:
            self->simulate_fps_interval_ms = g_value_get_uint(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_uri_src_bin_get_property(GObject *obj, guint prop_id, GValue *value,
                                            GParamSpec *pspec)
{
    GstNvUriSrcBin *self = GST_NV_URI_SRC_BIN(obj);

    switch (prop_id) {
        case PROP_URI:
            g_value_set_string(value, self->uri);
            break;
        case PROP_NUM_EXTRA_SURF:
            g_value_set_uint(value, self->num_extra_surfaces);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_CUDADEC_MEM_TYPE:
            g_value_set_enum(value, self->cudadec_memtype);
            break;
        case PROP_DROP_FRAME_INTERVAL:
            g_value_set_uint(value, self->drop_frame_interval);
            break;
        case PROP_SOURCE_TYPE:
            g_value_set_enum(value, self->src_type);
            break;
        case PROP_DEC_SKIP_FRAMES:
            g_value_set_enum(value, self->dec_skip_frames);
            break;
        case PROP_BUFFER_MODE:
            g_value_set_enum(value, self->buffer_mode);
            break;
        case PROP_RTSP_RECONNECT_ATTEMPTS:
            g_value_set_int(value, self->rtsp_reconnect_attempts);
            break;
        case PROP_RTP_PROTOCOL:
            g_value_set_enum(value, self->rtp_protocol);
            break;
        case PROP_LEAKY:
            g_value_set_enum(value, self->leaky);
            break;
        case PROP_MAX_SIZE_BUFFERS:
            g_value_set_uint(value, self->max_size_buffers);
            break;
        case PROP_FILE_LOOP:
            g_value_set_boolean(value, self->file_loop);
            break;
        case PROP_DISABLE_PASSTHROUGH:
            g_value_set_boolean(value, self->disable_passthrough);
            break;
        case PROP_DISABLE_AUDIO:
            g_value_set_boolean(value, self->disable_audio);
            break;
        case PROP_SMART_RECORD:
            g_value_set_enum(value, self->smart_record);
            break;
        case PROP_SMART_RECORD_DIR_PATH:
            g_value_set_string(value, self->smart_rec_dir_path);
            break;
        case PROP_SMART_RECORD_FILE_PREFIX:
            g_value_set_string(value, self->smart_rec_file_prefix);
            break;
        case PROP_SMART_RECORD_VIDEO_CACHE:
        case PROP_SMART_RECORD_CACHE:
            g_value_set_uint(value, self->smart_rec_cache);
            break;
        case PROP_SMART_RECORD_CONTAINER:
            g_value_set_enum(value, self->smart_rec_container);
            break;
        case PROP_SMART_RECORD_MODE:
            g_value_set_enum(value, self->smart_rec_mode);
            break;
        case PROP_SMART_RECORD_DEFAULT_DURATION:
            g_value_set_uint(value, self->smart_rec_default_duration);
            break;
        case PROP_SMART_RECORD_STATUS:
            g_value_set_boolean(value, FALSE);
            break;
        case PROP_RTSP_RECONNECT_INTERVAL:
            g_value_set_uint(value, self->rtsp_reconnect_interval);
            break;
        case PROP_RTSP_INIT_RECONNECT_INTERVAL:
            g_value_set_uint(value, self->init_rtsp_reconnect_interval);
            break;
        case PROP_LATENCY:
            g_value_set_uint(value, self->latency);
            break;
        case PROP_SOURCE_ID:
            g_value_set_int(value, self->source_id);
            break;
        case PROP_UDP_BUFFER_SIZE:
            g_value_set_uint(value, self->udp_buffer_size);
            break;
        case PROP_EXTRACT_SEI_TYPE5_DATA:
            g_value_set_boolean(value, self->extract_sei_type5_data);
            break;
        case PROP_LOW_LATENCY_MODE:
            g_value_set_boolean(value, self->low_latency_mode);
            break;
        case PROP_SEI_UUID:
            g_value_set_string(value, self->sei_uuid);
            break;
        case PROP_DROP_ON_LATENCY:
            g_value_set_boolean(value, self->drop_on_latency);
            break;
        case PROP_IPC_BUFFER_TIMESTAMP_COPY:
            g_value_set_boolean(value, self->ipc_buffer_timestamp_copy);
            break;
        case PROP_IPC_SOCKET_PATH:
            g_value_set_string(value, self->ipc_socket_path);
            break;
        case PROP_IPC_CONNECTION_ATTEMPTS:
            g_value_set_int(value, self->ipc_connection_attempts);
            break;
        case PROP_IPC_CONNECTION_INTERVAL:
            g_value_set_uint64(value, self->ipc_connection_interval);
            break;
        case PROP_SIMULATE_FPS_INTERVAL_MS:
            g_value_set_uint(value, self->simulate_fps_interval_ms);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_uri_src_bin_finalize(GObject *obj)
{
    GstNvUriSrcBin *self = GST_NV_URI_SRC_BIN(obj);

    g_free(self->uri);
    g_free(self->smart_rec_dir_path);
    g_free(self->smart_rec_file_prefix);
    g_free(self->sei_uuid);
    g_free(self->ipc_socket_path);
    G_OBJECT_CLASS(gst_nv_uri_src_bin_parent_class)->finalize(obj);
}

static void gst_nv_uri_src_bin_class_init(GstNvUriSrcBinClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_uri_src_bin_debug, "nvurisrcbin", 0, "nvurisrcbin");

    gobject_class->set_property = gst_nv_uri_src_bin_set_property;
    gobject_class->get_property = gst_nv_uri_src_bin_get_property;
    gobject_class->finalize = gst_nv_uri_src_bin_finalize;
    gstelement_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_uri_src_bin_change_state);

    gst_element_class_add_static_pad_template(gstelement_class, &vsrc_template);
    gst_element_class_add_static_pad_template(gstelement_class, &asrc_template);

    g_object_class_install_property(
        gobject_class, PROP_URI,
        g_param_spec_string("uri", "URI of source", "URI of the file or rtsp source", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_NUM_EXTRA_SURF,
        g_param_spec_uint("num-extra-surfaces", "Set extra decoder surfaces",
                          "Number of surfaces in addition to minimum decode surfaces", 0, G_MAXUINT,
                          DEFAULT_NUM_EXTRA_SURFACES,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint("gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT,
                          DEFAULT_GPU_DEVICE_ID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_CUDADEC_MEM_TYPE,
        g_param_spec_enum("cudadec-memtype", "Memory type for cuda decoder buffers",
                          "Set to specify memory type for cuda decoder buffers",
                          cudadec_memtype_get_type(), DEFAULT_CUDADEC_MEM_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_DROP_FRAME_INTERVAL,
        g_param_spec_uint("drop-frame-interval", "Set decoder drop frame interval",
                          "Interval to drop the frames", 0, 30, DEFAULT_DROP_FRAME_INTERVAL,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_SOURCE_TYPE,
        g_param_spec_enum("type", "Set source type", "Set the type of source",
                          source_type_get_type(), DEFAULT_SOURCE_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_DEC_SKIP_FRAMES,
        g_param_spec_enum("dec-skip-frames", "Type of frames to skip during decoding",
                          "Type of frames to skip during decoding", skip_frames_get_type(),
                          DEFAULT_DEC_SKIP_FRAME_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_BUFFER_MODE,
        g_param_spec_enum("buffer-mode", "Control the buffering algorithm in use",
                          "Control the buffering algorithm in use", buffer_mode_get_type(),
                          DEFAULT_BUFFER_MODE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_RTSP_RECONNECT_ATTEMPTS,
        g_param_spec_int("rtsp-reconnect-attempts", "Set rtsp reconnect attempts value",
                         "Set rtsp reconnect attempt value", G_MININT, G_MAXINT,
                         DEFAULT_RTSP_RECONNECT_ATTEMPTS,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_RTP_PROTOCOL,
        g_param_spec_enum("select-rtp-protocol", "Transport Protocol to use for RTP",
                          "Transport Protocol to use for RTP", rtp_protocol_get_type(),
                          DEFAULT_RTP_PROTOCOL,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_LEAKY,
        g_param_spec_enum("leaky", "Where the queue leaks, if at all",
                          "Where the queue leaks, if at all", leaky_get_type(), DEFAULT_LEAKY,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_MAX_SIZE_BUFFERS,
        g_param_spec_uint("max-size-buffers", "Maximum number of buffers in the queue",
                          "Maximum number of buffers in the queue", 0, G_MAXUINT,
                          DEFAULT_MAX_SIZE_BUFFERS,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_FILE_LOOP,
        g_param_spec_boolean("file-loop", "Loop file sources after EOS",
                             "Loop file sources after EOS", DEFAULT_FILE_LOOP,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DISABLE_PASSTHROUGH,
        g_param_spec_boolean("disable-passthrough", "disable-passthrough",
                             "Disable passthrough mode at init time, applicable for "
                             "nvvideoconvert only.",
                             DEFAULT_DISABLE_PASSTHROUGH,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DISABLE_AUDIO,
        g_param_spec_boolean("disable-audio", "disable-audio",
                             "Disable audio path mode at init time", DEFAULT_DISABLE_AUDIO,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_SMART_RECORD,
                                    g_param_spec_enum("smart-record", "Enable Smart Record",
                                                      "Enable Smart Record (no-op on this runtime)",
                                                      smart_record_get_type(), DEFAULT_SMART_RECORD,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_DIR_PATH,
        g_param_spec_string("smart-rec-dir-path", "Path of directory to save the recorded file",
                            "Path of directory to save the recorded file.", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_FILE_PREFIX,
        g_param_spec_string("smart-rec-file-prefix", "Prefix of file name for recorded video",
                            "By default, Smart_Record is the prefix", DEFAULT_SMART_RECORD_PREFIX,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_VIDEO_CACHE,
        g_param_spec_uint("smart-rec-video-cache", "Size of video cache in seconds.",
                          "DEPRECATED: Use 'smart-rec-cache' instead", 0, G_MAXUINT,
                          DEFAULT_SMART_RECORD_CACHE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_CACHE,
        g_param_spec_uint("smart-rec-cache", "Size of cache in seconds",
                          "Size of cache in seconds, applies to both audio and video cache", 0,
                          G_MAXUINT, DEFAULT_SMART_RECORD_CACHE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_CONTAINER,
        g_param_spec_enum("smart-rec-container", "Container format of recorded video",
                          "Container format of recorded video", smart_record_container_get_type(),
                          DEFAULT_SMART_RECORD_CONTAINER,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_MODE,
        g_param_spec_enum("smart-rec-mode", "Smart record mode", "Smart record mode",
                          smart_record_mode_get_type(), DEFAULT_SMART_RECORD_MODE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_DEFAULT_DURATION,
        g_param_spec_uint("smart-rec-default-duration", "Smart record default duration",
                          "Stop recording after this duration if no stop event", 0, G_MAXUINT,
                          DEFAULT_SMART_RECORD_DEFAULT_DURATION,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_STATUS,
        g_param_spec_boolean("smart-rec-status", "Smart Record Status",
                             "Boolean indicating if SR is currently recording", FALSE,
                             G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_RTSP_RECONNECT_INTERVAL,
        g_param_spec_uint("rtsp-reconnect-interval", "RTSP Reconnect Interval",
                          "Timeout in seconds to wait since last data from an RTSP source", 0,
                          G_MAXUINT, DEFAULT_RTSP_RECONNECT_INTERVAL,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_RTSP_INIT_RECONNECT_INTERVAL,
        g_param_spec_uint("init-rtsp-reconnect-interval",
                          "RTSP Reconnect Interval on rtspsrc error",
                          "Timeout in seconds before forcing a reconnection on rtspsrc error", 0,
                          G_MAXUINT, DEFAULT_RTSP_INIT_RECONNECT_INTERVAL,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_LATENCY,
        g_param_spec_uint("latency", "Latency", "Jitterbuffer size in milliseconds", 0, G_MAXUINT,
                          DEFAULT_LATENCY,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_SOURCE_ID,
        g_param_spec_int("source-id", "Source ID", "Unique ID for the input source", -1, G_MAXINT,
                         DEFAULT_SOURCE_ID,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_UDP_BUFFER_SIZE,
        g_param_spec_uint("udp-buffer-size", "UDP Buffer Size", "UDP Buffer Size in bytes", 0,
                          G_MAXUINT, DEFAULT_UDP_BUFFER_SIZE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_EXTRACT_SEI_TYPE5_DATA,
        g_param_spec_boolean("extract-sei-type5-data", "extract-sei-type5-data",
                             "Extract and attach SEI type5 unregistered data",
                             DEFAULT_SEI_EXTRACT_DATA, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_LOW_LATENCY_MODE,
        g_param_spec_boolean("low-latency-mode", "low-latency-mode",
                             "Set low latency mode for I/IPPP streams on decoder",
                             DEFAULT_LOW_LATENCY_MODE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SEI_UUID,
        g_param_spec_string("sei-uuid", "Set sei uuid on decoder", "Set sei uuid on decoder", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_DROP_ON_LATENCY,
        g_param_spec_boolean("drop-on-latency", "Drop buffers when maximum latency is reached",
                             "Tells the jitterbuffer to never exceed the given latency in size",
                             DEFAULT_DROP_ON_LATENCY, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_IPC_BUFFER_TIMESTAMP_COPY,
        g_param_spec_boolean("ipc-buffer-timestamp-copy", "Copy buffer timestamp for nvunixfdsrc",
                             "Copy buffer timestamp for nvunixfdsrc plugin",
                             DEFAULT_IPC_BUFFER_TIMESTAMP_COPY,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_IPC_SOCKET_PATH,
        g_param_spec_string("ipc-socket-path", "Path to the control socket",
                            "The path to the control socket used to control the shared memory",
                            NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_IPC_CONNECTION_ATTEMPTS,
        g_param_spec_int("ipc-connection-attempts", "ipc-connection-attempts",
                         "Max number of attempts for connection (-1 = unlimited)", -1, G_MAXINT,
                         DEFAULT_IPC_CONNECTION_ATTEMPTS,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_IPC_CONNECTION_INTERVAL,
        g_param_spec_uint64("ipc-connection-interval", "ipc-connection-interval",
                            "connection interval between connection attempts in micro seconds", 0,
                            G_MAXUINT64, DEFAULT_IPC_CONNECTION_INTERVAL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SIMULATE_FPS_INTERVAL_MS,
        g_param_spec_uint("simulate-fps-interval-ms", "Simulate FPS Interval",
                          "Frame interval in milliseconds for FPS simulation (0 to disable)", 0,
                          1000, DEFAULT_SIMULATE_FPS_INTERVAL_MS,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));

    g_signal_new("start-sr", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION, 0, NULL,
                 NULL, NULL, G_TYPE_NONE, 4, G_TYPE_POINTER, G_TYPE_UINT, G_TYPE_UINT,
                 G_TYPE_POINTER);
    g_signal_new("stop-sr", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION, 0, NULL,
                 NULL, NULL, G_TYPE_NONE, 1, G_TYPE_UINT);
    g_signal_new("sr-done", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                 G_TYPE_NONE, 2, G_TYPE_POINTER, G_TYPE_POINTER);

    gst_element_class_set_static_metadata(gstelement_class, "NvUriSrc Bin", "Source/Bin/Video",
                                          "DeepStream-compatible URI source bin "
                                          "(uridecodebin + nvv4l2decoder)",
                                          "mainstream contributors");
}

static void gst_nv_uri_src_bin_init(GstNvUriSrcBin *self)
{
    g_object_set(G_OBJECT(self), "async-handling", TRUE, NULL);
    g_signal_connect(self, "start-sr", G_CALLBACK(start_sr), NULL);
    g_signal_connect(self, "stop-sr", G_CALLBACK(stop_sr), NULL);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SOURCE);
    self->num_extra_surfaces = DEFAULT_NUM_EXTRA_SURFACES;
    self->gpu_id = DEFAULT_GPU_DEVICE_ID;
    self->cudadec_memtype = DEFAULT_CUDADEC_MEM_TYPE;
    self->drop_frame_interval = DEFAULT_DROP_FRAME_INTERVAL;
    self->src_type = DEFAULT_SOURCE_TYPE;
    self->dec_skip_frames = DEFAULT_DEC_SKIP_FRAME_TYPE;
    self->buffer_mode = DEFAULT_BUFFER_MODE;
    self->rtp_protocol = DEFAULT_RTP_PROTOCOL;
    self->leaky = DEFAULT_LEAKY;
    self->max_size_buffers = DEFAULT_MAX_SIZE_BUFFERS;
    self->file_loop = DEFAULT_FILE_LOOP;
    self->disable_passthrough = DEFAULT_DISABLE_PASSTHROUGH;
    self->low_latency_mode = DEFAULT_LOW_LATENCY_MODE;
    self->disable_audio = DEFAULT_DISABLE_AUDIO;
    self->smart_record = DEFAULT_SMART_RECORD;
    self->smart_rec_file_prefix = g_strdup(DEFAULT_SMART_RECORD_PREFIX);
    self->smart_rec_container = DEFAULT_SMART_RECORD_CONTAINER;
    self->smart_rec_mode = DEFAULT_SMART_RECORD_MODE;
    self->smart_rec_default_duration = DEFAULT_SMART_RECORD_DEFAULT_DURATION;
    self->smart_rec_cache = DEFAULT_SMART_RECORD_CACHE;
    self->rtsp_reconnect_interval = DEFAULT_RTSP_RECONNECT_INTERVAL;
    self->init_rtsp_reconnect_interval = DEFAULT_RTSP_INIT_RECONNECT_INTERVAL;
    self->rtsp_reconnect_attempts = DEFAULT_RTSP_RECONNECT_ATTEMPTS;
    self->latency = DEFAULT_LATENCY;
    self->source_id = DEFAULT_SOURCE_ID;
    self->udp_buffer_size = DEFAULT_UDP_BUFFER_SIZE;
    self->extract_sei_type5_data = DEFAULT_SEI_EXTRACT_DATA;
    self->drop_on_latency = DEFAULT_DROP_ON_LATENCY;
    self->ipc_buffer_timestamp_copy = DEFAULT_IPC_BUFFER_TIMESTAMP_COPY;
    self->ipc_connection_attempts = DEFAULT_IPC_CONNECTION_ATTEMPTS;
    self->ipc_connection_interval = DEFAULT_IPC_CONNECTION_INTERVAL;
    self->simulate_fps_interval_ms = DEFAULT_SIMULATE_FPS_INTERVAL_MS;
    loop_reset(self);
}

gboolean gst_nv_uri_src_bin_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvurisrcbin", GST_RANK_PRIMARY, GST_TYPE_NV_URI_SRC_BIN);
}
