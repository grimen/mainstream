/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultiurisrcbin — clean-room GstBin matching DS 9.1 gst-nvmultiurisrcbin
 * factory / pad / property names. Inner graph: N × nvurisrcbin → nvstreammux,
 * ghost mux src. REST v1 on ip-address:port when port != "0" (rest.h).
 *
 * Source life cycle follows the Apache gst-nvmultiurisrcbincreator.cpp and
 * gstdsnvmultiurisrcbin.cpp call sites:
 *  - source-id: round-robin over [0, max-batch-size) skipping ids in use
 *    (s_get_source_id); sensorID-padID-mapping takes the number inside the
 *    sensor id.
 *  - add / remove post "stream-add" / "stream-remove" element messages with
 *    source-id, sensor-id, sensor-name, uri (gst-nvdscustommessage.c).
 *  - a source is removed when it reaches EOS, when it fails to open (the
 *    ERROR is re-posted as a WARNING so the pipeline keeps running), or on an
 *    "attempt-exceeded" message. Removal of those runs on a worker thread.
 *  - every frame leaving the mux carries sensorInfo_meta for its source. The
 *    strings are interned (never freed), so shallow meta copies stay valid.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvmultiurisrcbin.h"
#include "rest.h"

#include <gst/video/video.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#define DEFAULT_HTTP_IP "localhost"
#define DEFAULT_HTTP_PORT 0
#define DEFAULT_MAX_BATCH_SIZE 30
#define DEFAULT_NUM_EXTRA_SURFACES 1
#define DEFAULT_GPU_DEVICE_ID 0
#define DEFAULT_DROP_FRAME_INTERVAL 0
#define DEFAULT_DROP_ON_LATENCY TRUE
#define DEFAULT_DEC_SKIP_FRAMES 0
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
#define DEFAULT_UDP_BUFFER_SIZE 524288
#define DEFAULT_DISABLE_AUDIO TRUE
#define DEFAULT_SEI_EXTRACT_DATA FALSE
#define DEFAULT_IPC_BUFFER_TIMESTAMP_COPY FALSE
#define DEFAULT_IPC_CONNECTION_ATTEMPTS -1
#define DEFAULT_IPC_CONNECTION_INTERVAL G_GUINT64_CONSTANT(1000000)
#define DEFAULT_SENSORID_PADID_MAPPING FALSE
#define DEFAULT_ENABLE_ERROR_PROPAGATION FALSE
#define DEFAULT_CUDADEC_MEM_TYPE 0
#define DEFAULT_BATCHED_PUSH_TIMEOUT -1
#define DEFAULT_WIDTH 0
#define DEFAULT_HEIGHT 0
#define DEFAULT_LIVE_SOURCE FALSE
#define DEFAULT_ATTACH_SYS_TIME_STAMP TRUE
#define DEFAULT_ASYNC_PROCESS TRUE
#define DEFAULT_NO_PIPELINE_EOS FALSE
#define DEFAULT_BUFFER_POOL_SIZE 4
#define DEFAULT_NUM_SURFACES 1
#define DEFAULT_MUX_TIMEOUT_FALLBACK 33000

/* gst-nvdscustommessage.c structure names. */
#define MSG_STREAM_ADD "stream-add"
#define MSG_STREAM_REMOVE "stream-remove"
#define MSG_FORCE_PIPELINE_EOS "force-pipeline-eos"
#define MSG_ATTEMPT_EXCEEDED "attempt-exceeded"

enum {
    PROP_0,
    PROP_URI_LIST,
    PROP_SENSOR_ID_LIST,
    PROP_SENSOR_NAME_LIST,
    PROP_MODE,
    PROP_HTTP_PORT,
    PROP_MAX_BATCH_SIZE,
    PROP_HTTP_IP,
    PROP_PORT_STR,
    PROP_IP_ADDRESS,
    PROP_NUM_EXTRA_SURF,
    PROP_GPU_DEVICE_ID,
    PROP_DEC_SKIP_FRAMES,
    PROP_CUDADEC_MEM_TYPE,
    PROP_DROP_FRAME_INTERVAL,
    PROP_DROP_ON_LATENCY,
    PROP_BUFFER_MODE,
    PROP_RTP_PROTOCOL,
    PROP_LEAKY,
    PROP_MAX_SIZE_BUFFERS,
    PROP_FILE_LOOP,
    PROP_SMART_RECORD,
    PROP_SMART_RECORD_DIR_PATH,
    PROP_SMART_RECORD_FILE_PREFIX,
    PROP_SMART_RECORD_VIDEO_CACHE,
    PROP_SMART_RECORD_CACHE,
    PROP_SMART_RECORD_CONTAINER,
    PROP_SMART_RECORD_MODE,
    PROP_SMART_RECORD_DEFAULT_DURATION,
    PROP_RTSP_RECONNECT_INTERVAL,
    PROP_RTSP_INIT_RECONNECT_INTERVAL,
    PROP_RTSP_RECONNECT_ATTEMPTS,
    PROP_LATENCY,
    PROP_UDP_BUFFER_SIZE,
    PROP_DISABLE_PASSTHROUGH,
    PROP_DISABLE_AUDIO,
    PROP_EXTRACT_SEI_TYPE5_DATA_DEC,
    PROP_SEI_UUID,
    PROP_LOW_LATENCY_MODE,
    PROP_IPC_BUFFER_TIMESTAMP_COPY,
    PROP_IPC_SOCKET_PATH,
    PROP_IPC_CONNECTION_ATTEMPTS,
    PROP_IPC_CONNECTION_INTERVAL,
    PROP_SENSORID_PADID_MAPPING,
    PROP_ENABLE_ERROR_PROPAGATION,
    PROP_PROTO_LIB,
    PROP_CONN_STR,
    PROP_TOPIC,
    PROP_SIMULATE_FPS_INTERVAL_MS,
    PROP_BATCHED_PUSH_TIMEOUT,
    PROP_WIDTH,
    PROP_HEIGHT,
    PROP_ENABLE_PADDING,
    PROP_LIVE_SOURCE,
    PROP_NUM_SURFACES_PER_FRAME,
    PROP_NVBUF_MEMORY_TYPE,
    PROP_COMPUTE_HW,
    PROP_INTERPOLATION_METHOD,
    PROP_BUFFER_POOL_SIZE,
    PROP_ATTACH_SYS_TIME_STAMP,
    PROP_SYNC_INPUTS,
    PROP_MAX_LATENCY,
    PROP_FRAME_NUM_RESET_ON_EOS,
    PROP_FRAME_NUM_RESET_ON_STREAM_RESET,
    PROP_FRAME_DURATION,
    PROP_ASYNC_PROCESS,
    PROP_NO_PIPELINE_EOS,
    PROP_CONFIG_FILE_PATH,
    PROP_EXTRACT_SEI_TYPE5_DATA_MUX,
    PROP_SORT_BATCH_BUFFERS,
    PROP_CACHE_BUFFERS,
    PROP_CACHE_BUFFERS_TIMEOUT,
    PROP_EXTRACT_SIM_TIME,
    PROP_ALIGN_FIRST_BUFFER,
    PROP_SYNC_INPUTS_NTP,
    PROP_DROP_BACKWARD_SEI
};

typedef struct _GstNvMultiUriSrcBin GstNvMultiUriSrcBin;
typedef struct _GstNvMultiUriSrcBinClass GstNvMultiUriSrcBinClass;
typedef struct _GstNvMultiUriSource GstNvMultiUriSource;

struct _GstNvMultiUriSrcBinClass {
    GstBinClass parent_class;
};

/* Owned by the bin's source list until detached (removing = TRUE), then by
 * whoever finishes the removal. */
struct _GstNvMultiUriSource {
    GstNvMultiUriSrcBin *parent;
    gchar *uri;
    gchar *sensor_id;
    gchar *sensor_name;
    guint source_id;
    GstElement *uribin; /* ref */
    GstPad *vsrc;       /* ref; the nvurisrcbin pad linked to the mux */
    GstPad *mux_sink;   /* ref; requested nvstreammux sink_%u */
    gulong pad_added_id;
    gulong eos_probe_id;
    gboolean removing;
};

struct _GstNvMultiUriSrcBin {
    GstBin parent;
    GRecMutex lock; /* sources, n_sources, base_index, mux pads */
    GstElement *mux;
    GstPad *bin_src_pad;
    gulong meta_probe_id;
    GList *sources;
    guint n_sources;
    guint base_index;
    GstNvMultiUriRest *rest;

    /* source_id -> NvDsSensorInfo_meta (interned strings), read by the mux
     * src probe; never held while calling into GStreamer. */
    GMutex meta_lock;
    GHashTable *meta_table;

    /* Removal worker for EOS / error / attempt-exceeded (never removes from
     * a streaming thread). */
    GMutex wq_lock;
    GCond wq_cond;
    GQueue wq;
    gboolean wq_stop;
    GThread *worker;

    gchar *uri_list;
    gchar **uri_list_v;
    gchar *sensor_id_list;
    gchar **sensor_id_list_v;
    gchar *sensor_name_list;
    gchar **sensor_name_list_v;
    gint mode;
    gchar *http_ip;
    guint http_port;
    guint max_batch_size;
    guint num_extra_surfaces;
    guint gpu_id;
    gint cudadec_memtype;
    guint drop_frame_interval;
    gboolean drop_on_latency;
    gint dec_skip_frames;
    gint buffer_mode;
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
    gint rtsp_reconnect_attempts;
    guint latency;
    guint udp_buffer_size;
    gboolean extract_sei_type5_data_dec;
    gboolean low_latency_mode;
    gchar *sei_uuid;
    gboolean ipc_buffer_timestamp_copy;
    gchar *ipc_socket_path;
    gint ipc_connection_attempts;
    guint64 ipc_connection_interval;
    gboolean sensorid_padid_mapping;
    gboolean enable_error_propagation;
    gchar *proto_lib;
    gchar *conn_str;
    gchar *topic;
    guint simulate_fps_interval_ms;
    gint batched_push_timeout;
    guint width;
    guint height;
    gboolean enable_padding;
    gboolean live_source;
    guint num_surfaces_per_frame;
    gint nvbuf_memory_type;
    gint compute_hw;
    gint interpolation_method;
    guint buffer_pool_size;
    gboolean attach_sys_ts;
    gboolean sync_inputs;
    guint max_latency;
    gboolean frame_num_reset_on_eos;
    gboolean frame_num_reset_on_stream_reset;
    gint frame_duration;
    gboolean async_process;
    gboolean drop_pipeline_eos;
    gchar *config_file_path;
    gboolean extract_sei_type5_data_mux;
    gboolean sort_batch;
    gboolean cache_buffer;
    gint cache_buffer_timeout;
    gboolean extract_sei_sim_time;
    gboolean align_first_buffer;
    gint sync_inputs_ntp;
    gboolean drop_backward_sei;
};

#define GST_TYPE_NV_MULTI_URI_SRC_BIN (gst_nv_multi_uri_src_bin_get_type())
#define GST_NV_MULTI_URI_SRC_BIN(obj)                                                              \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_MULTI_URI_SRC_BIN, GstNvMultiUriSrcBin))

G_DEFINE_TYPE(GstNvMultiUriSrcBin, gst_nv_multi_uri_src_bin, GST_TYPE_BIN);

#define GST_CAT_DEFAULT gst_nv_multi_uri_src_bin_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_multi_uri_src_bin_debug);

static GQuark source_quark;

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS(GST_VIDEO_CAPS_MAKE_WITH_FEATURES(
        "memory:NVMM", "{ NV12, RGBA, I420 }") ";" GST_VIDEO_CAPS_MAKE("{ NV12, RGBA, I420 }")));

/* ---- DS 9.1 enum types (gstdsnvmultiurisrcbin.cpp GEnumValue tables) ---- */

#define DEFINE_ENUM(fn, type_name, ...)                                                            \
    static GType fn(void)                                                                          \
    {                                                                                              \
        static gsize id = 0;                                                                       \
        static const GEnumValue values[] = {__VA_ARGS__, {0, NULL, NULL}};                         \
        if (g_once_init_enter(&id)) {                                                              \
            GType t = g_enum_register_static(type_name, values);                                   \
            g_once_init_leave(&id, t);                                                             \
        }                                                                                          \
        return (GType)id;                                                                          \
    }

DEFINE_ENUM(mode_get_type, "GstNvMultiUriSrcBinModeType2",
            {0, "Mode Video-Only",
             "Video streams are muxed together; audio streams are ignored; Default"},
            {1, "Mode Audio-Only", "Audio streams are muxed together; video streams are ignored"})
DEFINE_ENUM(cudadec_memtype_get_type, "GstNvUriSrcBinCudaDecMemType2",
            {0, "Memory type Device", "memtype_device"},
            {1, "Memory type Host Pinned", "memtype_pinned"},
            {2, "Memory type Unified", "memtype_unified"})
DEFINE_ENUM(skip_frames_get_type, "SkipFrames2", {0, "Decode all frames", "decode_all"},
            {1, "Decode non-ref frames", "decode_non_ref"}, {2, "decode key frames", "decode_key"})
DEFINE_ENUM(rtp_protocol_get_type, "RtpProtocol2", {0, "unknown", "rtp-unknown"},
            {1, "udp", "rtp-udp"}, {2, "udp-mcast", "rtp-udp-mcast"}, {4, "tcp", "rtp-tcp"},
            {7, "udp-udpmcast-tcp", "rtp-udp-udpmcast-tcp"}, {10, "http", "rtp-http"},
            {20, "tls", "rtp-tls"})
DEFINE_ENUM(leaky_get_type, "Leaky2", {0, "No Leak", "no-leak"},
            {1, "Upstream Leak", "upstream-leak"}, {2, "Downstream Leak", "downstream-leak"})
DEFINE_ENUM(buffer_mode_get_type, "BufferMode2", {0, "Only use RTP timestamps", "unknown"},
            {1, "Slave receiver to sender clock", "slave"},
            {2, "Do low/high watermark buffering", "buffer"},
            {3, "Choose mode depending on stream live", "auto"},
            {4, "Synchronized sender and receiver clocks", "synced"})
DEFINE_ENUM(smart_record_get_type, "SmartRecordType2",
            {0, "Disable Smart Record", "smart-rec-disable"},
            {1, "Trigger Smart Record through cloud messages only", "smart-rec-cloud"},
            {2, "Trigger Smart Record through cloud and local events", "smart-rec-multi"})
DEFINE_ENUM(smart_record_mode_get_type, "SmartRecordMode2",
            {0, "Record audio and video if available", "smart-rec-mode-av"},
            {1, "Record video only if available", "smart-rec-mode-video"},
            {2, "Record audio only if available", "smart-rec-mode-audio"})
DEFINE_ENUM(smart_record_container_get_type, "SmartRecordContainerType2",
            {0, "MP4 container", "smart-rec-mp4"}, {1, "MKV container", "smart-rec-mkv"})

/* ---- helpers ---- */

static gboolean has_prop(GObject *obj, const char *name)
{
    return g_object_class_find_property(G_OBJECT_GET_CLASS(obj), name) != NULL;
}

static void set_if(GObject *obj, const char *name, ...)
{
    va_list ap;

    if (!has_prop(obj, name))
        return;
    va_start(ap, name);
    g_object_set_valist(obj, name, ap);
    va_end(ap);
}

static gchar **split_csv(const gchar *s)
{
    gchar **v;
    guint i;

    if (!s || !s[0])
        return NULL;
    v = g_strsplit(s, ",", -1);
    for (i = 0; v[i]; i++)
        g_strstrip(v[i]);
    return v;
}

static guint parse_port_str(const gchar *s)
{
    gchar *end = NULL;
    unsigned long v;

    if (!s || !s[0])
        return 0;
    v = strtoul(s, &end, 10);
    if (end == s)
        return 0;
    if (v > G_MAXUINT)
        return G_MAXUINT;
    return (guint)v;
}

static const gchar *or_empty(const gchar *s)
{
    return s ? s : "";
}

static void post_sensor_message(GstNvMultiUriSrcBin *self, const char *name,
                                const GstNvMultiUriSource *src)
{
    GstStructure *s = gst_structure_new(name, "source-id", G_TYPE_UINT, src->source_id, "sensor-id",
                                        G_TYPE_STRING, src->sensor_id, "sensor-name", G_TYPE_STRING,
                                        src->sensor_name, "uri", G_TYPE_STRING, src->uri, NULL);
    gst_element_post_message(GST_ELEMENT(self),
                             gst_message_new_custom(GST_MESSAGE_ELEMENT, GST_OBJECT(self), s));
}

/* Called with self->lock. */
static GstNvMultiUriSource *find_source_by_sensor(GstNvMultiUriSrcBin *self, const gchar *sensor_id)
{
    GList *l;

    if (!sensor_id)
        return NULL;
    for (l = self->sources; l; l = l->next) {
        GstNvMultiUriSource *s = l->data;
        if (s->sensor_id && strcmp(s->sensor_id, sensor_id) == 0)
            return s;
    }
    return NULL;
}

/* Called with self->lock. */
static GstNvMultiUriSource *find_source_by_id(GstNvMultiUriSrcBin *self, guint source_id)
{
    GList *l;

    for (l = self->sources; l; l = l->next) {
        GstNvMultiUriSource *s = l->data;
        if (s->source_id == source_id)
            return s;
    }
    return NULL;
}

static void source_free(GstNvMultiUriSource *src)
{
    if (src->vsrc)
        gst_object_unref(src->vsrc);
    if (src->mux_sink)
        gst_object_unref(src->mux_sink);
    if (src->uribin)
        gst_object_unref(src->uribin);
    g_free(src->uri);
    g_free(src->sensor_id);
    g_free(src->sensor_name);
    g_free(src);
}

static void apply_mux_props(GstNvMultiUriSrcBin *self)
{
    gint timeout;
    GObject *mux = G_OBJECT(self->mux);

    timeout =
        self->batched_push_timeout > 0 ? self->batched_push_timeout : DEFAULT_MUX_TIMEOUT_FALLBACK;
    set_if(mux, "batch-size", self->max_batch_size ? self->max_batch_size : 1, NULL);
    set_if(mux, "batched-push-timeout", timeout, NULL);
    set_if(mux, "width", self->width, NULL);
    set_if(mux, "height", self->height, NULL);
    set_if(mux, "num-surfaces-per-frame", self->num_surfaces_per_frame, NULL);
    set_if(mux, "live-source", self->live_source, NULL);
    set_if(mux, "sync-inputs", self->sync_inputs, NULL);
    set_if(mux, "attach-sys-ts", self->attach_sys_ts, NULL);
    set_if(mux, "drop-pipeline-eos", self->drop_pipeline_eos, NULL);
    set_if(mux, "config-file-path", self->config_file_path, NULL);
    set_if(mux, "gpu-id", self->gpu_id, NULL);
    set_if(mux, "frame-num-reset-on-eos", self->frame_num_reset_on_eos, NULL);
    set_if(mux, "frame-num-reset-on-stream-reset", self->frame_num_reset_on_stream_reset, NULL);
    /* Creator init: the remaining mux knobs are only pushed when set. */
    if (self->buffer_pool_size != DEFAULT_BUFFER_POOL_SIZE)
        set_if(mux, "buffer-pool-size", self->buffer_pool_size, NULL);
    if (self->extract_sei_type5_data_mux)
        set_if(mux, "extract-sei-type5-data", self->extract_sei_type5_data_mux, NULL);
    if (self->compute_hw)
        set_if(mux, "compute-hw", self->compute_hw, NULL);
    if (self->interpolation_method != 1)
        set_if(mux, "interpolation-method", self->interpolation_method, NULL);
    if (self->nvbuf_memory_type)
        set_if(mux, "nvbuf-memory-type", self->nvbuf_memory_type, NULL);
    if (self->enable_padding)
        set_if(mux, "enable-padding", self->enable_padding, NULL);
    if (!self->async_process)
        set_if(mux, "async-process", self->async_process, NULL);
    if (self->sort_batch)
        set_if(mux, "sort-batch", self->sort_batch, NULL);
    if (self->cache_buffer)
        set_if(mux, "cache-buffer", self->cache_buffer, NULL);
    if (self->cache_buffer_timeout != -1)
        set_if(mux, "cache-buffer-timeout", self->cache_buffer_timeout, NULL);
    if (self->extract_sei_sim_time)
        set_if(mux, "extract-sei-sim-time", self->extract_sei_sim_time, NULL);
    if (self->align_first_buffer)
        set_if(mux, "align-first-buffer", self->align_first_buffer, NULL);
    if (self->sync_inputs_ntp)
        set_if(mux, "sync-inputs-ntp", self->sync_inputs_ntp, NULL);
    if (self->drop_backward_sei)
        set_if(mux, "drop-backward-sei", self->drop_backward_sei, NULL);
    /* nvstreammux's max-latency and frame-duration are guint64: widen the
     * varargs, sign-extending frame-duration so -1 stays "disabled". */
    if (self->max_latency)
        set_if(mux, "max-latency", (guint64)self->max_latency, NULL);
    if (self->frame_duration)
        set_if(mux, "frame-duration", (guint64)(gint64)self->frame_duration, NULL);
}

static void apply_src_props(GstNvMultiUriSrcBin *self, GstElement *uribin, const gchar *uri,
                            gint source_id)
{
    GObject *o = G_OBJECT(uribin);

    set_if(o, "uri", uri, NULL);
    set_if(o, "disable-audio", self->disable_audio, NULL);
    set_if(o, "file-loop", self->file_loop, NULL);
    set_if(o, "gpu-id", self->gpu_id, NULL);
    set_if(o, "source-id", source_id, NULL);
    set_if(o, "num-extra-surfaces", self->num_extra_surfaces, NULL);
    set_if(o, "cudadec-memtype", self->cudadec_memtype, NULL);
    set_if(o, "drop-frame-interval", self->drop_frame_interval, NULL);
    set_if(o, "drop-on-latency", self->drop_on_latency, NULL);
    set_if(o, "dec-skip-frames", self->dec_skip_frames, NULL);
    set_if(o, "buffer-mode", self->buffer_mode, NULL);
    set_if(o, "select-rtp-protocol", self->rtp_protocol, NULL);
    set_if(o, "leaky", self->leaky, NULL);
    set_if(o, "max-size-buffers", self->max_size_buffers, NULL);
    set_if(o, "disable-passthrough", self->disable_passthrough, NULL);
    set_if(o, "low-latency-mode", self->low_latency_mode, NULL);
    set_if(o, "latency", self->latency, NULL);
    set_if(o, "udp-buffer-size", self->udp_buffer_size, NULL);
    set_if(o, "rtsp-reconnect-interval", self->rtsp_reconnect_interval, NULL);
    set_if(o, "init-rtsp-reconnect-interval", self->init_rtsp_reconnect_interval, NULL);
    set_if(o, "rtsp-reconnect-attempts", self->rtsp_reconnect_attempts, NULL);
    set_if(o, "extract-sei-type5-data", self->extract_sei_type5_data_dec, NULL);
    set_if(o, "sei-uuid", self->sei_uuid, NULL);
    set_if(o, "simulate-fps-interval-ms", self->simulate_fps_interval_ms, NULL);
    /* s_nvmultiurisrcbincreator_set_properties_nvuribin: smart record + IPC. */
    if (self->smart_record)
        set_if(o, "smart-record", self->smart_record, NULL);
    if (self->smart_rec_dir_path)
        set_if(o, "smart-rec-dir-path", self->smart_rec_dir_path, NULL);
    if (self->smart_rec_file_prefix)
        set_if(o, "smart-rec-file-prefix", self->smart_rec_file_prefix, NULL);
    if (self->smart_rec_cache)
        set_if(o, "smart-rec-cache", self->smart_rec_cache, NULL);
    if (self->smart_rec_mode)
        set_if(o, "smart-rec-mode", self->smart_rec_mode, NULL);
    if (self->smart_rec_container)
        set_if(o, "smart-rec-container", self->smart_rec_container, NULL);
    if (self->smart_rec_default_duration)
        set_if(o, "smart-rec-default-duration", self->smart_rec_default_duration, NULL);
    if (self->ipc_socket_path)
        set_if(o, "ipc-socket-path", self->ipc_socket_path, NULL);
    set_if(o, "ipc-buffer-timestamp-copy", self->ipc_buffer_timestamp_copy, NULL);
    set_if(o, "ipc-connection-attempts", self->ipc_connection_attempts, NULL);
    set_if(o, "ipc-connection-interval", self->ipc_connection_interval, NULL);
}

/* ---- sensorInfo_meta on the mux src pad ---- */

typedef struct {
    NvDsSensorInfo_meta m;
    gconstpointer owner; /* GstNvMultiUriSource that put it */
} MetaEntry;

static void meta_table_put(GstNvMultiUriSrcBin *self, const GstNvMultiUriSource *src)
{
    MetaEntry *e = g_new0(MetaEntry, 1);

    e->m.source_id = src->source_id;
    e->m.uri = g_intern_string(or_empty(src->uri));
    e->m.sensor_id = g_intern_string(or_empty(src->sensor_id));
    e->m.sensor_name = g_intern_string(or_empty(src->sensor_name));
    e->owner = src;
    g_mutex_lock(&self->meta_lock);
    g_hash_table_replace(self->meta_table, GUINT_TO_POINTER(src->source_id), e);
    g_mutex_unlock(&self->meta_lock);
}

/* Dropped only once the mux pad is gone, so frames still queued in the mux
 * keep their sensor info; a newer source on the same id is left alone. */
static void meta_table_drop(GstNvMultiUriSrcBin *self, const GstNvMultiUriSource *src)
{
    MetaEntry *e;

    g_mutex_lock(&self->meta_lock);
    e = g_hash_table_lookup(self->meta_table, GUINT_TO_POINTER(src->source_id));
    if (e && e->owner == src)
        g_hash_table_remove(self->meta_table, GUINT_TO_POINTER(src->source_id));
    g_mutex_unlock(&self->meta_lock);
}

static GstPadProbeReturn mux_src_meta_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    GstNvMultiUriSrcBin *self = data;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *bm;
    NvDsMetaList *l;

    (void)pad;
    bm = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!bm)
        return GST_PAD_PROBE_OK;
    g_mutex_lock(&self->meta_lock);
    for (l = bm->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        const MetaEntry *e = g_hash_table_lookup(self->meta_table, GUINT_TO_POINTER(fm->source_id));
        if (e)
            fm->sensorInfo_meta = e->m;
    }
    g_mutex_unlock(&self->meta_lock);
    return GST_PAD_PROBE_OK;
}

/* ---- removal ---- */

/* Unhook a source from the table; FALSE if someone else already did.
 * The caller then owns `src` and must finish_removal() it. */
static gboolean detach_source(GstNvMultiUriSrcBin *self, GstNvMultiUriSource *src)
{
    gboolean ok = FALSE;

    g_rec_mutex_lock(&self->lock);
    if (!src->removing) {
        src->removing = TRUE;
        self->sources = g_list_remove(self->sources, src);
        self->n_sources--;
        ok = TRUE;
    }
    g_rec_mutex_unlock(&self->lock);
    return ok;
}

/* Tear a detached source down; never from one of its streaming threads.
 * `flush`: removal on request (REST), which flushes the source's mux sink pad
 * first; EOS / error removals let its queued frames be batched. */
static void finish_removal(GstNvMultiUriSrcBin *self, GstNvMultiUriSource *src, gboolean flush)
{
    GstElement *uribin = src->uribin;
    gulong eos_probe;

    if (uribin && src->pad_added_id)
        g_signal_handler_disconnect(uribin, src->pad_added_id);
    src->pad_added_id = 0;
    g_rec_mutex_lock(&self->lock);
    eos_probe = src->eos_probe_id;
    src->eos_probe_id = 0;
    g_rec_mutex_unlock(&self->lock);
    if (src->vsrc && eos_probe)
        gst_pad_remove_probe(src->vsrc, eos_probe);
    if (src->mux_sink && flush) {
        /* DS flushes the mux sink pad before the source's state change
         * (gst-nvmultiurisrcbincreator.cpp
         * s_nvmultiurisrcbincreator_remove_source_impl, forceSourceStateChange):
         * the source thread may be parked in nvstreammux on a full pad queue,
         * holding the sink STREAM_LOCK, while downstream is slow. A FLUSH_START
         * event would flush every stream in nvstreammux, so the pad is
         * deactivated: that marks it FLUSHING, makes nvstreammux let the parked
         * chain go, and then waits for the STREAM_LOCK. */
        gst_pad_set_active(src->mux_sink, FALSE);
    }
    else if (src->mux_sink) {
        /* Serialized events (EOS) hold the sink STREAM_LOCK while nvstreammux
         * handles them; let an in-flight EOS finish before the pad goes. */
        GST_PAD_STREAM_LOCK(src->mux_sink);
        GST_PAD_STREAM_UNLOCK(src->mux_sink);
    }
    if (uribin) {
        gst_element_set_locked_state(uribin, TRUE);
        gst_element_set_state(uribin, GST_STATE_NULL);
        if (src->vsrc && src->mux_sink)
            gst_pad_unlink(src->vsrc, src->mux_sink);
        g_object_set_qdata(G_OBJECT(uribin), source_quark, NULL);
        if (GST_OBJECT_PARENT(uribin) == GST_OBJECT(self))
            gst_bin_remove(GST_BIN(self), uribin);
    }
    if (src->mux_sink && self->mux)
        gst_element_release_request_pad(self->mux, src->mux_sink);
    meta_table_drop(self, src);
    GST_DEBUG_OBJECT(self, "removed source %u (%s)", src->source_id, or_empty(src->sensor_id));
    post_sensor_message(self, MSG_STREAM_REMOVE, src);
    source_free(src);
}

static gpointer removal_worker(gpointer data)
{
    GstNvMultiUriSrcBin *self = data;

    g_mutex_lock(&self->wq_lock);
    for (;;) {
        GstNvMultiUriSource *src;

        while (g_queue_is_empty(&self->wq) && !self->wq_stop)
            g_cond_wait(&self->wq_cond, &self->wq_lock);
        src = g_queue_pop_head(&self->wq);
        if (!src)
            break; /* stop requested and the queue is drained */
        g_mutex_unlock(&self->wq_lock);
        finish_removal(self, src, FALSE);
        g_mutex_lock(&self->wq_lock);
    }
    g_mutex_unlock(&self->wq_lock);
    return NULL;
}

/* Detach + queue for the worker. Safe from streaming / bus threads; callers
 * that found `src` in the list keep self->lock held across this call. */
static void schedule_removal(GstNvMultiUriSrcBin *self, GstNvMultiUriSource *src, const char *why)
{
    if (!detach_source(self, src))
        return;
    GST_INFO_OBJECT(self, "removing source %u (%s): %s", src->source_id, or_empty(src->sensor_id),
                    why);
    g_mutex_lock(&self->wq_lock);
    g_queue_push_tail(&self->wq, src);
    g_cond_signal(&self->wq_cond);
    g_mutex_unlock(&self->wq_lock);
}

static void worker_start(GstNvMultiUriSrcBin *self)
{
    g_mutex_lock(&self->wq_lock);
    self->wq_stop = FALSE;
    g_mutex_unlock(&self->wq_lock);
    if (!self->worker)
        self->worker = g_thread_new("nvmultiurisrcbin-rm", removal_worker, self);
}

/* Stop the worker after it drained the queue; leftovers (worker never ran)
 * are finished here. */
static void worker_stop(GstNvMultiUriSrcBin *self)
{
    GstNvMultiUriSource *src;

    g_mutex_lock(&self->wq_lock);
    self->wq_stop = TRUE;
    g_cond_broadcast(&self->wq_cond);
    g_mutex_unlock(&self->wq_lock);
    if (self->worker) {
        g_thread_join(self->worker);
        self->worker = NULL;
    }
    while ((src = g_queue_pop_head(&self->wq)))
        finish_removal(self, src, FALSE);
}

/* ---- source add ---- */

static GstPadProbeReturn src_eos_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    GstNvMultiUriSource *src = data;
    GstNvMultiUriSrcBin *self = src->parent;
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);

    (void)pad;
    if (!ev || GST_EVENT_TYPE(ev) != GST_EVENT_EOS)
        return GST_PAD_PROBE_OK;
    /* The EOS still reaches nvstreammux (pipeline EOS when all sources end);
     * the worker waits for it before releasing the pad. This probe removes
     * itself, so the removal must not remove it again. */
    g_rec_mutex_lock(&self->lock);
    src->eos_probe_id = 0;
    schedule_removal(self, src, "EOS");
    g_rec_mutex_unlock(&self->lock);
    return GST_PAD_PROBE_REMOVE;
}

static void on_src_pad_added(GstElement *uribin, GstPad *pad, gpointer data)
{
    GstNvMultiUriSource *src = data;
    GstNvMultiUriSrcBin *self = src->parent;
    gchar *pname;
    GstPad *sink;

    (void)uribin;
    /* NVDS_MULTIURISRCBIN_MODE_VIDEO links vsrc_*; audio mode needs the
     * audio-capable nvstreammux (not wired yet). */
    if (!g_str_has_prefix(GST_PAD_NAME(pad), "vsrc_"))
        return;
    g_rec_mutex_lock(&self->lock);
    if (src->removing || src->mux_sink || !self->mux) {
        g_rec_mutex_unlock(&self->lock);
        return;
    }
    pname = g_strdup_printf("sink_%u", src->source_id);
    sink = gst_element_request_pad_simple(self->mux, pname);
    g_free(pname);
    if (!sink) {
        GST_ERROR_OBJECT(self, "mux sink_%u request failed", src->source_id);
        g_rec_mutex_unlock(&self->lock);
        return;
    }
    src->mux_sink = sink;
    src->vsrc = gst_object_ref(pad);
    src->eos_probe_id =
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, src_eos_probe, src, NULL);
    g_rec_mutex_unlock(&self->lock);
    if (gst_pad_link(pad, sink) != GST_PAD_LINK_OK)
        GST_ERROR_OBJECT(self, "link %s -> mux sink_%u failed", GST_PAD_NAME(pad), src->source_id);
}

/* s_get_source_id. Called with self->lock. */
static gint alloc_source_id(GstNvMultiUriSrcBin *self, const gchar *sensor_id)
{
    guint i;

    if (self->sensorid_padid_mapping && sensor_id) {
        const gchar *p = sensor_id;
        gint id;
        while (*p && !g_ascii_isdigit(*p))
            p++;
        id = atoi(p);
        return find_source_by_id(self, (guint)id) ? -1 : id;
    }
    for (i = 0; i < self->max_batch_size; i++) {
        guint idx = (self->base_index + i) % self->max_batch_size;
        gchar name[32];
        GstPad *busy;

        if (find_source_by_id(self, idx))
            continue;
        g_snprintf(name, sizeof(name), "sink_%u", idx);
        busy = self->mux ? gst_element_get_static_pad(self->mux, name) : NULL;
        if (busy) {
            gst_object_unref(busy);
            continue;
        }
        self->base_index = idx + 1;
        return (gint)idx;
    }
    return -1;
}

/* Called with self->lock. */
static gboolean add_source(GstNvMultiUriSrcBin *self, const gchar *uri, const gchar *sensor_id,
                           const gchar *sensor_name)
{
    GstNvMultiUriSource *src;
    GstPad *vsrc;
    gint id;

    if (!uri || !uri[0] || !self->mux)
        return FALSE;
    id = alloc_source_id(self, sensor_id && sensor_id[0] ? sensor_id : NULL);
    if (id < 0) {
        GST_WARNING_OBJECT(self, "no free source id for %s", uri);
        return FALSE;
    }
    src = g_new0(GstNvMultiUriSource, 1);
    src->parent = self;
    src->uri = g_strdup(uri);
    src->sensor_id = sensor_id && sensor_id[0] ? g_strdup(sensor_id) : NULL;
    src->sensor_name = sensor_name && sensor_name[0] ? g_strdup(sensor_name) : NULL;
    src->source_id = (guint)id;
    src->uribin = gst_element_factory_make("nvurisrcbin", NULL);
    if (!src->uribin) {
        GST_ERROR_OBJECT(self, "gst_element_factory_make(nvurisrcbin) failed");
        source_free(src);
        return FALSE;
    }
    gst_object_ref_sink(src->uribin);
    apply_src_props(self, src->uribin, src->uri, id);
    g_object_set_qdata(G_OBJECT(src->uribin), source_quark, src);
    if (!gst_bin_add(GST_BIN(self), src->uribin)) {
        source_free(src);
        return FALSE;
    }
    self->sources = g_list_append(self->sources, src);
    self->n_sources++;
    meta_table_put(self, src);
    src->pad_added_id =
        g_signal_connect(src->uribin, "pad-added", G_CALLBACK(on_src_pad_added), src);
    vsrc = gst_element_get_static_pad(src->uribin, "vsrc_0");
    if (vsrc) {
        on_src_pad_added(src->uribin, vsrc, src);
        gst_object_unref(vsrc);
    }
    post_sensor_message(self, MSG_STREAM_ADD, src);
    return TRUE;
}

static void sync_children_async(GstElement *element, gpointer user)
{
    (void)user;
    gst_bin_sync_children_states(GST_BIN(element));
}

/* ---- bus: source errors, attempt-exceeded ---- */

/* Messages DS treats as "the source element failed" (didSourceElemError). */
static gboolean is_source_error(GstMessage *msg, const GError *err)
{
    static const char *const needles[] = {"Invalid URI",
                                          "No URI handler implemented for",
                                          "Resource not found",
                                          "Could not open resource for",
                                          "No supported authentication protocol was found",
                                          "Could not get/set settings from/on resource"};
    const gchar *name = GST_OBJECT_NAME(GST_MESSAGE_SRC(msg));
    guint i;

    if (!err || !err->message)
        return FALSE;
    if ((g_strcmp0(name, "source") == 0 || g_strcmp0(name, "src") == 0) &&
        strstr(err->message, "GStreamer error:"))
        return TRUE;
    for (i = 0; i < G_N_ELEMENTS(needles); i++)
        if (strstr(err->message, needles[i]))
            return TRUE;
    return FALSE;
}

/* The nvurisrcbin (direct child) a message comes from, if any. */
static GstElement *owning_uribin(GstNvMultiUriSrcBin *self, GstObject *from)
{
    GstObject *cur = from ? gst_object_ref(from) : NULL;

    while (cur) {
        GstObject *parent = gst_object_get_parent(cur);
        if (parent == GST_OBJECT(self)) {
            gst_object_unref(parent);
            if (GST_IS_ELEMENT(cur) && g_object_get_qdata(G_OBJECT(cur), source_quark))
                return GST_ELEMENT(cur);
            break;
        }
        gst_object_unref(cur);
        cur = parent;
    }
    if (cur)
        gst_object_unref(cur);
    return NULL;
}

static GstNvMultiUriSource *source_of_uribin(GstNvMultiUriSrcBin *self, GstElement *uribin)
{
    GList *l;

    for (l = self->sources; l; l = l->next) {
        GstNvMultiUriSource *s = l->data;
        if (s->uribin == uribin)
            return s;
    }
    return NULL;
}

static void gst_nv_multi_uri_src_bin_handle_message(GstBin *bin, GstMessage *msg)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(bin);
    GstBinClass *parent = GST_BIN_CLASS(gst_nv_multi_uri_src_bin_parent_class);

    switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_ERROR: {
            GError *err = NULL;
            gchar *dbg = NULL;
            GstElement *uribin = owning_uribin(self, GST_MESSAGE_SRC(msg));
            GstNvMultiUriSource *src = NULL;
            gboolean convert = FALSE;

            if (!uribin)
                break;
            gst_message_parse_error(msg, &err, &dbg);
            if (is_source_error(msg, err)) {
                /* Every such error becomes a WARNING, also the follow-ups that
                 * arrive after the source was already scheduled for removal. */
                g_rec_mutex_lock(&self->lock);
                src = source_of_uribin(self, uribin);
                if (src) {
                    /* As on WARNING: back to the initial RTSP reconnect interval. */
                    set_if(G_OBJECT(uribin), "rtsp-reconnect-interval",
                           self->init_rtsp_reconnect_interval, NULL);
                    GST_DEBUG_OBJECT(self, "source %u error -> warning: %s", src->source_id,
                                     err->message);
                    schedule_removal(self, src, "source error");
                }
                g_rec_mutex_unlock(&self->lock);
                convert = TRUE;
            }
            if (convert) {
                GstMessage *warn = gst_message_new_warning(GST_MESSAGE_SRC(msg), err, dbg);
                g_clear_error(&err);
                g_free(dbg);
                gst_object_unref(uribin);
                gst_message_unref(msg);
                parent->handle_message(bin, warn);
                return;
            }
            g_clear_error(&err);
            g_free(dbg);
            gst_object_unref(uribin);
            break;
        }
        case GST_MESSAGE_WARNING: {
            const gchar *name = GST_OBJECT_NAME(GST_MESSAGE_SRC(msg));
            GstElement *uribin;

            if (g_strcmp0(name, "src") != 0 && g_strcmp0(name, "nvurisrc_bin_src_elem") != 0)
                break;
            uribin = owning_uribin(self, GST_MESSAGE_SRC(msg));
            if (uribin) {
                set_if(G_OBJECT(uribin), "rtsp-reconnect-interval",
                       self->init_rtsp_reconnect_interval, NULL);
                gst_object_unref(uribin);
            }
            break;
        }
        case GST_MESSAGE_ELEMENT: {
            const GstStructure *s = gst_message_get_structure(msg);
            gboolean exceeded = FALSE;
            guint id = 0;
            GstNvMultiUriSource *src;

            if (!s || !gst_structure_has_name(s, MSG_ATTEMPT_EXCEEDED) ||
                !gst_structure_get_boolean(s, "attempt_exceeded", &exceeded) || !exceeded ||
                !gst_structure_get_uint(s, "source-id", &id))
                break;
            g_rec_mutex_lock(&self->lock);
            src = find_source_by_id(self, id);
            if (src)
                schedule_removal(self, src, "reconnect attempts exceeded");
            g_rec_mutex_unlock(&self->lock);
            break;
        }
        default:
            break;
    }
    parent->handle_message(bin, msg);
}

/* ---- REST seam (rest.h) ---- */

guint gst_nv_multi_uri_src_bin_rest_stream(GstElement *bin, const gchar *change,
                                           const gchar *camera_url, const gchar *camera_id,
                                           const gchar *camera_name, const gchar **log)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(bin);
    GstNvMultiUriSource *src = NULL;
    GList *l;
    gboolean ok;

    if (change && (strstr(change, "add") || strstr(change, "streaming"))) {
        g_rec_mutex_lock(&self->lock);
        if (self->n_sources >= self->max_batch_size) {
            g_rec_mutex_unlock(&self->lock);
            *log = "STREAM_ADD_FAIL, Active sources exceded max-batch-size of nvstreammux";
            return 500;
        }
        if (find_source_by_sensor(self, camera_id)) {
            g_rec_mutex_unlock(&self->lock);
            *log = "STREAM_ADD_FAIL, Duplicate Camera id, unable to add stream";
            return 500;
        }
        ok = add_source(self, camera_url, camera_id, camera_name);
        g_rec_mutex_unlock(&self->lock);
        gst_element_call_async(bin, sync_children_async, NULL, NULL);
        if (!ok) {
            *log = "STREAM_ADD_FAIL, Failed to add source stream";
            return 500;
        }
        *log = "STREAM_ADD_SUCCESS";
        return 200;
    }
    if (change && strstr(change, "remove")) {
        g_rec_mutex_lock(&self->lock);
        for (l = self->sources; l && !src; l = l->next) {
            GstNvMultiUriSource *s = l->data;
            if (s->uri && s->sensor_id && g_strcmp0(s->uri, camera_url) == 0 &&
                g_strcmp0(s->sensor_id, camera_id) == 0)
                src = s;
        }
        ok = src && detach_source(self, src);
        g_rec_mutex_unlock(&self->lock);
        if (!ok) {
            *log = "STREAM_REMOVE_FAIL, No record found. Failed to remove source stream";
            return 500;
        }
        finish_removal(self, src, TRUE);
        gst_element_call_async(bin, sync_children_async, NULL, NULL);
        *log = "STREAM_REMOVE_SUCCESS";
        return 200;
    }
    *log = "Sensor API change string not supported";
    return 400;
}

void gst_nv_multi_uri_source_info_free(gpointer data)
{
    GstNvMultiUriSourceInfo *i = data;

    if (!i)
        return;
    g_free(i->sensor_id);
    g_free(i->sensor_name);
    g_free(i->uri);
    g_free(i);
}

GList *gst_nv_multi_uri_src_bin_rest_sources(GstElement *bin)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(bin);
    GList *out = NULL, *l;

    g_rec_mutex_lock(&self->lock);
    for (l = self->sources; l; l = l->next) {
        const GstNvMultiUriSource *s = l->data;
        GstNvMultiUriSourceInfo *i = g_new0(GstNvMultiUriSourceInfo, 1);
        i->source_id = s->source_id;
        i->sensor_id = g_strdup(s->sensor_id);
        i->sensor_name = g_strdup(s->sensor_name);
        i->uri = g_strdup(s->uri);
        out = g_list_append(out, i);
    }
    g_rec_mutex_unlock(&self->lock);
    return out;
}

GstState gst_nv_multi_uri_src_bin_rest_state(GstElement *bin)
{
    GstState st;

    GST_OBJECT_LOCK(bin);
    st = GST_STATE(bin);
    GST_OBJECT_UNLOCK(bin);
    return st;
}

void gst_nv_multi_uri_src_bin_rest_force_eos(GstElement *bin, gboolean quit)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(bin);
    GstElement *mux = NULL;

    g_rec_mutex_lock(&self->lock);
    if (self->mux)
        mux = gst_object_ref(self->mux);
    g_rec_mutex_unlock(&self->lock);
    if (mux) {
        set_if(G_OBJECT(mux), "drop-pipeline-eos", FALSE, NULL);
        gst_object_unref(mux);
    }
    if (quit)
        gst_element_post_message(
            bin, gst_message_new_custom(GST_MESSAGE_ELEMENT, GST_OBJECT(bin),
                                        gst_structure_new(MSG_FORCE_PIPELINE_EOS, "force_eos",
                                                          G_TYPE_BOOLEAN, TRUE, NULL)));
}

gboolean gst_nv_multi_uri_src_bin_rest_set_mux_prop(GstElement *bin, const gchar *prop,
                                                    const gchar *value)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(bin);
    GstElement *mux = NULL;

    g_rec_mutex_lock(&self->lock);
    if (self->mux)
        mux = gst_object_ref(self->mux);
    g_rec_mutex_unlock(&self->lock);
    if (!mux)
        return FALSE;
    /* set_nvuribin_mux_prop reports success whether or not the mux has it. */
    if (has_prop(G_OBJECT(mux), prop))
        gst_util_set_object_arg(G_OBJECT(mux), prop, value);
    gst_object_unref(mux);
    return TRUE;
}

gboolean gst_nv_multi_uri_src_bin_rest_set_source_prop(GstElement *bin, const gchar *stream_id,
                                                       const gchar *factory, const gchar *prop,
                                                       const gchar *uribin_prop, const gchar *value)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(bin);
    GstNvMultiUriSource *src;
    GstElement *uribin = NULL;
    GstIterator *it;
    GValue v = G_VALUE_INIT;
    gchar *end = NULL;
    guint64 id;
    gboolean done = FALSE;

    if (!stream_id || !stream_id[0])
        return FALSE;
    id = g_ascii_strtoull(stream_id, &end, 10);
    if (end == stream_id || *end != '\0' || id > G_MAXUINT)
        return FALSE;
    g_rec_mutex_lock(&self->lock);
    src = find_source_by_id(self, (guint)id);
    if (src && src->uribin)
        uribin = gst_object_ref(src->uribin);
    g_rec_mutex_unlock(&self->lock);
    if (!uribin)
        return FALSE;
    if (uribin_prop && has_prop(G_OBJECT(uribin), uribin_prop))
        gst_util_set_object_arg(G_OBJECT(uribin), uribin_prop, value);
    it = gst_bin_iterate_recurse(GST_BIN(uribin));
    while (!done) {
        switch (gst_iterator_next(it, &v)) {
            case GST_ITERATOR_OK: {
                GObject *e = g_value_get_object(&v);
                GstElementFactory *f = gst_element_get_factory(GST_ELEMENT(e));
                if (f &&
                    g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)), factory) == 0 &&
                    has_prop(e, prop))
                    gst_util_set_object_arg(e, prop, value);
                g_value_reset(&v);
                break;
            }
            case GST_ITERATOR_RESYNC:
                gst_iterator_resync(it);
                break;
            default:
                done = TRUE;
                break;
        }
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    gst_object_unref(uribin);
    return TRUE;
}

/* ---- state ---- */

static gboolean setup_bin(GstNvMultiUriSrcBin *self)
{
    GstPad *muxsrc;
    guint i, n_sensor = 0, n_name = 0;

    if (self->mux)
        return TRUE;
    self->mux = gst_element_factory_make("nvstreammux", "mux");
    if (!self->mux) {
        GST_ERROR_OBJECT(self, "gst_element_factory_make(nvstreammux) failed");
        return FALSE;
    }
    apply_mux_props(self);
    gst_bin_add(GST_BIN(self), self->mux);
    muxsrc = gst_element_get_static_pad(self->mux, "src");
    if (!muxsrc || !gst_ghost_pad_set_target(GST_GHOST_PAD(self->bin_src_pad), muxsrc)) {
        GST_ERROR_OBJECT(self, "failed to ghost nvstreammux src");
        if (muxsrc)
            gst_object_unref(muxsrc);
        /* Leave no half-built bin behind: a retried NULL->READY starts over. */
        gst_bin_remove(GST_BIN(self), self->mux);
        self->mux = NULL;
        return FALSE;
    }
    self->meta_probe_id =
        gst_pad_add_probe(muxsrc, GST_PAD_PROBE_TYPE_BUFFER, mux_src_meta_probe, self, NULL);
    gst_object_unref(muxsrc);
    self->base_index = 0;
    worker_start(self);

    if (self->sensor_id_list_v)
        n_sensor = g_strv_length(self->sensor_id_list_v);
    if (self->sensor_name_list_v)
        n_name = g_strv_length(self->sensor_name_list_v);
    if (self->uri_list_v) {
        for (i = 0; self->uri_list_v[i]; i++) {
            const gchar *u = self->uri_list_v[i];
            const gchar *sid = (i < n_sensor) ? self->sensor_id_list_v[i] : NULL;
            const gchar *sname = (i < n_name) ? self->sensor_name_list_v[i] : NULL;
            if (!u || !u[0])
                continue;
            if (!add_source(self, u, sid, sname))
                GST_WARNING_OBJECT(self, "failed to add uri-list entry %s", u);
        }
    }

    if (self->http_port > 0 && !self->rest) {
        gchar port[16];
        g_snprintf(port, sizeof(port), "%u", self->http_port);
        self->rest = gst_nv_multi_uri_rest_start(self->http_ip, port, GST_ELEMENT(self));
        if (!self->rest) {
            GST_WARNING_OBJECT(self, "REST server start failed on %s:%u",
                               self->http_ip ? self->http_ip : "?", self->http_port);
        }
    }
    return TRUE;
}

static void teardown_bin(GstNvMultiUriSrcBin *self)
{
    GList *all, *l;

    worker_stop(self);
    g_rec_mutex_lock(&self->lock);
    all = g_list_copy(self->sources);
    g_rec_mutex_unlock(&self->lock);
    for (l = all; l; l = l->next) {
        GstNvMultiUriSource *src = l->data;
        if (detach_source(self, src))
            finish_removal(self, src, FALSE);
    }
    g_list_free(all);
    if (self->bin_src_pad)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->bin_src_pad), NULL);
    if (self->mux) {
        GstPad *muxsrc = gst_element_get_static_pad(self->mux, "src");
        if (muxsrc && self->meta_probe_id)
            gst_pad_remove_probe(muxsrc, self->meta_probe_id);
        if (muxsrc)
            gst_object_unref(muxsrc);
        self->meta_probe_id = 0;
        gst_element_set_state(self->mux, GST_STATE_NULL);
        gst_bin_remove(GST_BIN(self), self->mux);
        self->mux = NULL;
    }
    self->base_index = 0;
}

static GstStateChangeReturn gst_nv_multi_uri_src_bin_change_state(GstElement *element,
                                                                  GstStateChange transition)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(element);
    GstStateChangeReturn ret;

    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        gboolean ok;
        g_rec_mutex_lock(&self->lock);
        ok = setup_bin(self);
        g_rec_mutex_unlock(&self->lock);
        if (!ok)
            return GST_STATE_CHANGE_FAILURE;
    }
    if (transition == GST_STATE_CHANGE_READY_TO_NULL) {
        GstNvMultiUriRest *rest;
        g_rec_mutex_lock(&self->lock);
        rest = self->rest;
        self->rest = NULL;
        g_rec_mutex_unlock(&self->lock);
        gst_nv_multi_uri_rest_stop(rest);
        worker_stop(self);
    }
    ret =
        GST_ELEMENT_CLASS(gst_nv_multi_uri_src_bin_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        teardown_bin(self);
    return ret;
}

static void replace_csv(gchar **dst, gchar ***dstv, const gchar *s)
{
    g_free(*dst);
    *dst = g_strdup(s);
    if (*dstv)
        g_strfreev(*dstv);
    *dstv = split_csv(*dst);
}

static void gst_nv_multi_uri_src_bin_set_property(GObject *obj, guint prop_id, const GValue *value,
                                                  GParamSpec *pspec)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(obj);

    switch (prop_id) {
        case PROP_URI_LIST:
            replace_csv(&self->uri_list, &self->uri_list_v, g_value_get_string(value));
            break;
        case PROP_SENSOR_ID_LIST:
            replace_csv(&self->sensor_id_list, &self->sensor_id_list_v, g_value_get_string(value));
            break;
        case PROP_SENSOR_NAME_LIST:
            replace_csv(&self->sensor_name_list, &self->sensor_name_list_v,
                        g_value_get_string(value));
            break;
        case PROP_MODE:
            self->mode = g_value_get_enum(value);
            break;
        case PROP_HTTP_IP:
        case PROP_IP_ADDRESS:
            g_free(self->http_ip);
            self->http_ip = g_value_dup_string(value);
            break;
        case PROP_HTTP_PORT:
            self->http_port = g_value_get_uint(value);
            break;
        case PROP_PORT_STR:
            self->http_port = parse_port_str(g_value_get_string(value));
            break;
        case PROP_MAX_BATCH_SIZE:
            self->max_batch_size = g_value_get_uint(value);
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
        case PROP_DROP_ON_LATENCY:
            self->drop_on_latency = g_value_get_boolean(value);
            break;
        case PROP_DEC_SKIP_FRAMES:
            self->dec_skip_frames = g_value_get_enum(value);
            break;
        case PROP_BUFFER_MODE:
            self->buffer_mode = g_value_get_enum(value);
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
        case PROP_RTSP_RECONNECT_ATTEMPTS:
            self->rtsp_reconnect_attempts = g_value_get_int(value);
            break;
        case PROP_LATENCY:
            self->latency = g_value_get_uint(value);
            break;
        case PROP_UDP_BUFFER_SIZE:
            self->udp_buffer_size = g_value_get_uint(value);
            break;
        case PROP_DISABLE_PASSTHROUGH:
            self->disable_passthrough = g_value_get_boolean(value);
            break;
        case PROP_DISABLE_AUDIO:
            self->disable_audio = g_value_get_boolean(value);
            break;
        case PROP_EXTRACT_SEI_TYPE5_DATA_DEC:
            self->extract_sei_type5_data_dec = g_value_get_boolean(value);
            break;
        case PROP_SEI_UUID:
            g_free(self->sei_uuid);
            self->sei_uuid = g_value_dup_string(value);
            break;
        case PROP_LOW_LATENCY_MODE:
            self->low_latency_mode = g_value_get_boolean(value);
            break;
        case PROP_IPC_BUFFER_TIMESTAMP_COPY:
            self->ipc_buffer_timestamp_copy = g_value_get_boolean(value);
            break;
        case PROP_IPC_SOCKET_PATH:
            g_free(self->ipc_socket_path);
            self->ipc_socket_path = g_value_dup_string(value);
            break;
        case PROP_IPC_CONNECTION_ATTEMPTS:
            self->ipc_connection_attempts = g_value_get_int(value);
            break;
        case PROP_IPC_CONNECTION_INTERVAL:
            self->ipc_connection_interval = g_value_get_uint64(value);
            break;
        case PROP_SENSORID_PADID_MAPPING:
            self->sensorid_padid_mapping = g_value_get_boolean(value);
            break;
        case PROP_ENABLE_ERROR_PROPAGATION:
            self->enable_error_propagation = g_value_get_boolean(value);
            break;
        case PROP_PROTO_LIB:
            g_free(self->proto_lib);
            self->proto_lib = g_value_dup_string(value);
            break;
        case PROP_CONN_STR:
            g_free(self->conn_str);
            self->conn_str = g_value_dup_string(value);
            break;
        case PROP_TOPIC:
            g_free(self->topic);
            self->topic = g_value_dup_string(value);
            break;
        case PROP_SIMULATE_FPS_INTERVAL_MS:
            self->simulate_fps_interval_ms = g_value_get_uint(value);
            break;
        case PROP_BATCHED_PUSH_TIMEOUT:
            self->batched_push_timeout = g_value_get_int(value);
            break;
        case PROP_WIDTH:
            self->width = g_value_get_uint(value);
            break;
        case PROP_HEIGHT:
            self->height = g_value_get_uint(value);
            break;
        case PROP_ENABLE_PADDING:
            self->enable_padding = g_value_get_boolean(value);
            break;
        case PROP_LIVE_SOURCE:
            self->live_source = g_value_get_boolean(value);
            break;
        case PROP_NUM_SURFACES_PER_FRAME:
            self->num_surfaces_per_frame = g_value_get_uint(value);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            self->nvbuf_memory_type = g_value_get_int(value);
            break;
        case PROP_COMPUTE_HW:
            self->compute_hw = g_value_get_int(value);
            break;
        case PROP_INTERPOLATION_METHOD:
            self->interpolation_method = g_value_get_int(value);
            break;
        case PROP_BUFFER_POOL_SIZE:
            self->buffer_pool_size = g_value_get_uint(value);
            break;
        case PROP_ATTACH_SYS_TIME_STAMP:
            self->attach_sys_ts = g_value_get_boolean(value);
            break;
        case PROP_SYNC_INPUTS:
            self->sync_inputs = g_value_get_boolean(value);
            break;
        case PROP_MAX_LATENCY:
            self->max_latency = g_value_get_uint(value);
            break;
        case PROP_FRAME_NUM_RESET_ON_EOS:
            self->frame_num_reset_on_eos = g_value_get_boolean(value);
            break;
        case PROP_FRAME_NUM_RESET_ON_STREAM_RESET:
            self->frame_num_reset_on_stream_reset = g_value_get_boolean(value);
            break;
        case PROP_FRAME_DURATION:
            self->frame_duration = g_value_get_int(value);
            break;
        case PROP_ASYNC_PROCESS:
            self->async_process = g_value_get_boolean(value);
            break;
        case PROP_NO_PIPELINE_EOS:
            self->drop_pipeline_eos = g_value_get_boolean(value);
            break;
        case PROP_CONFIG_FILE_PATH:
            g_free(self->config_file_path);
            self->config_file_path = g_value_dup_string(value);
            break;
        case PROP_EXTRACT_SEI_TYPE5_DATA_MUX:
            self->extract_sei_type5_data_mux = g_value_get_boolean(value);
            break;
        case PROP_SORT_BATCH_BUFFERS:
            self->sort_batch = g_value_get_boolean(value);
            break;
        case PROP_CACHE_BUFFERS:
            self->cache_buffer = g_value_get_boolean(value);
            break;
        case PROP_CACHE_BUFFERS_TIMEOUT:
            self->cache_buffer_timeout = g_value_get_int(value);
            break;
        case PROP_EXTRACT_SIM_TIME:
            self->extract_sei_sim_time = g_value_get_boolean(value);
            break;
        case PROP_ALIGN_FIRST_BUFFER:
            self->align_first_buffer = g_value_get_boolean(value);
            break;
        case PROP_SYNC_INPUTS_NTP:
            self->sync_inputs_ntp = g_value_get_int(value);
            break;
        case PROP_DROP_BACKWARD_SEI:
            self->drop_backward_sei = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_multi_uri_src_bin_get_property(GObject *obj, guint prop_id, GValue *value,
                                                  GParamSpec *pspec)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(obj);
    gchar portbuf[16];

    switch (prop_id) {
        case PROP_URI_LIST:
            g_value_set_string(value, self->uri_list);
            break;
        case PROP_SENSOR_ID_LIST:
            g_value_set_string(value, self->sensor_id_list);
            break;
        case PROP_SENSOR_NAME_LIST:
            g_value_set_string(value, self->sensor_name_list);
            break;
        case PROP_MODE:
            g_value_set_enum(value, self->mode);
            break;
        case PROP_HTTP_IP:
        case PROP_IP_ADDRESS:
            g_value_set_string(value, self->http_ip);
            break;
        case PROP_HTTP_PORT:
            g_value_set_uint(value, self->http_port);
            break;
        case PROP_PORT_STR:
            g_snprintf(portbuf, sizeof(portbuf), "%u", self->http_port);
            g_value_set_string(value, portbuf);
            break;
        case PROP_MAX_BATCH_SIZE:
            g_value_set_uint(value, self->max_batch_size);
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
        case PROP_DROP_ON_LATENCY:
            g_value_set_boolean(value, self->drop_on_latency);
            break;
        case PROP_DEC_SKIP_FRAMES:
            g_value_set_enum(value, self->dec_skip_frames);
            break;
        case PROP_BUFFER_MODE:
            g_value_set_enum(value, self->buffer_mode);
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
        case PROP_RTSP_RECONNECT_INTERVAL:
            g_value_set_uint(value, self->rtsp_reconnect_interval);
            break;
        case PROP_RTSP_INIT_RECONNECT_INTERVAL:
            g_value_set_uint(value, self->init_rtsp_reconnect_interval);
            break;
        case PROP_RTSP_RECONNECT_ATTEMPTS:
            g_value_set_int(value, self->rtsp_reconnect_attempts);
            break;
        case PROP_LATENCY:
            g_value_set_uint(value, self->latency);
            break;
        case PROP_UDP_BUFFER_SIZE:
            g_value_set_uint(value, self->udp_buffer_size);
            break;
        case PROP_DISABLE_PASSTHROUGH:
            g_value_set_boolean(value, self->disable_passthrough);
            break;
        case PROP_DISABLE_AUDIO:
            g_value_set_boolean(value, self->disable_audio);
            break;
        case PROP_EXTRACT_SEI_TYPE5_DATA_DEC:
            g_value_set_boolean(value, self->extract_sei_type5_data_dec);
            break;
        case PROP_SEI_UUID:
            g_value_set_string(value, self->sei_uuid);
            break;
        case PROP_LOW_LATENCY_MODE:
            g_value_set_boolean(value, self->low_latency_mode);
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
        case PROP_SENSORID_PADID_MAPPING:
            g_value_set_boolean(value, self->sensorid_padid_mapping);
            break;
        case PROP_ENABLE_ERROR_PROPAGATION:
            g_value_set_boolean(value, self->enable_error_propagation);
            break;
        case PROP_PROTO_LIB:
            g_value_set_string(value, self->proto_lib);
            break;
        case PROP_CONN_STR:
            g_value_set_string(value, self->conn_str);
            break;
        case PROP_TOPIC:
            g_value_set_string(value, self->topic);
            break;
        case PROP_SIMULATE_FPS_INTERVAL_MS:
            g_value_set_uint(value, self->simulate_fps_interval_ms);
            break;
        case PROP_BATCHED_PUSH_TIMEOUT:
            g_value_set_int(value, self->batched_push_timeout);
            break;
        case PROP_WIDTH:
            g_value_set_uint(value, self->width);
            break;
        case PROP_HEIGHT:
            g_value_set_uint(value, self->height);
            break;
        case PROP_ENABLE_PADDING:
            g_value_set_boolean(value, self->enable_padding);
            break;
        case PROP_LIVE_SOURCE:
            g_value_set_boolean(value, self->live_source);
            break;
        case PROP_NUM_SURFACES_PER_FRAME:
            g_value_set_uint(value, self->num_surfaces_per_frame);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            g_value_set_int(value, self->nvbuf_memory_type);
            break;
        case PROP_COMPUTE_HW:
            g_value_set_int(value, self->compute_hw);
            break;
        case PROP_INTERPOLATION_METHOD:
            g_value_set_int(value, self->interpolation_method);
            break;
        case PROP_BUFFER_POOL_SIZE:
            g_value_set_uint(value, self->buffer_pool_size);
            break;
        case PROP_ATTACH_SYS_TIME_STAMP:
            g_value_set_boolean(value, self->attach_sys_ts);
            break;
        case PROP_SYNC_INPUTS:
            g_value_set_boolean(value, self->sync_inputs);
            break;
        case PROP_MAX_LATENCY:
            g_value_set_uint(value, self->max_latency);
            break;
        case PROP_FRAME_NUM_RESET_ON_EOS:
            g_value_set_boolean(value, self->frame_num_reset_on_eos);
            break;
        case PROP_FRAME_NUM_RESET_ON_STREAM_RESET:
            g_value_set_boolean(value, self->frame_num_reset_on_stream_reset);
            break;
        case PROP_FRAME_DURATION:
            g_value_set_int(value, self->frame_duration);
            break;
        case PROP_ASYNC_PROCESS:
            g_value_set_boolean(value, self->async_process);
            break;
        case PROP_NO_PIPELINE_EOS:
            g_value_set_boolean(value, self->drop_pipeline_eos);
            break;
        case PROP_CONFIG_FILE_PATH:
            g_value_set_string(value, self->config_file_path);
            break;
        case PROP_EXTRACT_SEI_TYPE5_DATA_MUX:
            g_value_set_boolean(value, self->extract_sei_type5_data_mux);
            break;
        case PROP_SORT_BATCH_BUFFERS:
            g_value_set_boolean(value, self->sort_batch);
            break;
        case PROP_CACHE_BUFFERS:
            g_value_set_boolean(value, self->cache_buffer);
            break;
        case PROP_CACHE_BUFFERS_TIMEOUT:
            g_value_set_int(value, self->cache_buffer_timeout);
            break;
        case PROP_EXTRACT_SIM_TIME:
            g_value_set_boolean(value, self->extract_sei_sim_time);
            break;
        case PROP_ALIGN_FIRST_BUFFER:
            g_value_set_boolean(value, self->align_first_buffer);
            break;
        case PROP_SYNC_INPUTS_NTP:
            g_value_set_int(value, self->sync_inputs_ntp);
            break;
        case PROP_DROP_BACKWARD_SEI:
            g_value_set_boolean(value, self->drop_backward_sei);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_multi_uri_src_bin_finalize(GObject *obj)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(obj);

    gst_nv_multi_uri_rest_stop(self->rest);
    self->rest = NULL;
    worker_stop(self);
    g_hash_table_destroy(self->meta_table);
    g_mutex_clear(&self->meta_lock);
    g_mutex_clear(&self->wq_lock);
    g_cond_clear(&self->wq_cond);
    g_free(self->uri_list);
    if (self->uri_list_v)
        g_strfreev(self->uri_list_v);
    g_free(self->sensor_id_list);
    if (self->sensor_id_list_v)
        g_strfreev(self->sensor_id_list_v);
    g_free(self->sensor_name_list);
    if (self->sensor_name_list_v)
        g_strfreev(self->sensor_name_list_v);
    g_free(self->http_ip);
    g_free(self->smart_rec_dir_path);
    g_free(self->smart_rec_file_prefix);
    g_free(self->sei_uuid);
    g_free(self->ipc_socket_path);
    g_free(self->proto_lib);
    g_free(self->conn_str);
    g_free(self->topic);
    g_free(self->config_file_path);
    g_rec_mutex_clear(&self->lock);
    G_OBJECT_CLASS(gst_nv_multi_uri_src_bin_parent_class)->finalize(obj);
}

#define PFLAGS (G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)
#define PFLAGS_R (PFLAGS | GST_PARAM_MUTABLE_READY)

static void gst_nv_multi_uri_src_bin_class_init(GstNvMultiUriSrcBinClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_multi_uri_src_bin_debug, "nvmultiurisrcbin", 0,
                            "nvmultiurisrcbin");

    gobject_class->set_property = gst_nv_multi_uri_src_bin_set_property;
    gobject_class->get_property = gst_nv_multi_uri_src_bin_get_property;
    gobject_class->finalize = gst_nv_multi_uri_src_bin_finalize;
    gstelement_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_multi_uri_src_bin_change_state);
    GST_BIN_CLASS(klass)->handle_message =
        GST_DEBUG_FUNCPTR(gst_nv_multi_uri_src_bin_handle_message);
    source_quark = g_quark_from_static_string("nvmultiurisrcbin-source");

    gst_element_class_add_static_pad_template(gstelement_class, &src_template);
    gst_element_class_set_static_metadata(gstelement_class, "NvMultiUri Bin", "Source/Bin",
                                          "N nvurisrcbin instances muxed by nvstreammux",
                                          "mainstream contributors");

    g_object_class_install_property(
        gobject_class, PROP_URI_LIST,
        g_param_spec_string("uri-list", "comma separated URI list of sources",
                            "URI of the file or rtsp source", NULL, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_SENSOR_ID_LIST,
        g_param_spec_string("sensor-id-list", "comma separated list of source sensor IDs",
                            "one to one mapped with the uri-list", NULL, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_SENSOR_NAME_LIST,
        g_param_spec_string("sensor-name-list",
                            "optional comma separated list of source sensor names",
                            "one to one mapped with the uri-list", NULL, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_MODE,
                                    g_param_spec_enum("mode", "Video-only or Audio-only",
                                                      "Set Video-only or Audio-only",
                                                      mode_get_type(), 0, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_DISABLE_AUDIO,
                                    g_param_spec_boolean("disable-audio", "disable-audio",
                                                         "Disable audio path at init time",
                                                         DEFAULT_DISABLE_AUDIO, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_IP_ADDRESS,
        g_param_spec_string("ip-address", "Set REST API HTTP IP Address", "REST API HTTP Endpoint",
                            DEFAULT_HTTP_IP, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_HTTP_IP,
                                    g_param_spec_string("http-ip", "REST listen address",
                                                        "Alias of ip-address", DEFAULT_HTTP_IP,
                                                        PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_DISABLE_PASSTHROUGH,
        g_param_spec_boolean("disable-passthrough", "disable-passthrough",
                             "Disable passthrough on inner nvvideoconvert",
                             DEFAULT_DISABLE_PASSTHROUGH, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_PORT_STR,
        g_param_spec_string("port", "Set REST API HTTP Port number",
                            "REST API HTTP Endpoint; pass \"0\" to disable REST", "0", PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_HTTP_PORT,
                                    g_param_spec_uint("http-port", "REST listen port",
                                                      "Alias of port as uint; 0 disables REST", 0,
                                                      65535, DEFAULT_HTTP_PORT, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_SEI_UUID,
        g_param_spec_string("sei-uuid", "Set sei uuid", "Set sei uuid on decoder", NULL, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_MAX_BATCH_SIZE,
        g_param_spec_uint("max-batch-size", "Set the maximum batch size to be used for nvstreammux",
                          "Maximum number of sources", 0, G_MAXUINT, DEFAULT_MAX_BATCH_SIZE,
                          PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_NUM_EXTRA_SURF,
        g_param_spec_uint("num-extra-surfaces", "Set extra decoder surfaces",
                          "Number of extra decoder surfaces", 0, G_MAXUINT,
                          DEFAULT_NUM_EXTRA_SURFACES, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_GPU_DEVICE_ID,
                                    g_param_spec_uint("gpu-id", "Set GPU Device ID",
                                                      "Set GPU Device ID", 0, G_MAXUINT,
                                                      DEFAULT_GPU_DEVICE_ID, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_CUDADEC_MEM_TYPE,
        g_param_spec_enum("cudadec-memtype", "Memory type for cuda decoder buffers",
                          "Memory type for cuda decoder buffers", cudadec_memtype_get_type(),
                          DEFAULT_CUDADEC_MEM_TYPE, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_DROP_FRAME_INTERVAL,
                                    g_param_spec_uint("drop-frame-interval",
                                                      "Set decoder drop frame interval",
                                                      "Interval to drop decoder frames", 0, 30,
                                                      DEFAULT_DROP_FRAME_INTERVAL, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_DROP_ON_LATENCY,
        g_param_spec_boolean("drop-on-latency", "Drop buffers when maximum latency is reached",
                             "Jitterbuffer latency cap", DEFAULT_DROP_ON_LATENCY, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_EXTRACT_SEI_TYPE5_DATA_DEC,
        g_param_spec_boolean("extract-sei-type5-data-dec", "Extract SEI data for decoder",
                             "Extract SEI type5 on decoder", DEFAULT_SEI_EXTRACT_DATA, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_LOW_LATENCY_MODE,
                                    g_param_spec_boolean("low-latency-mode", "low-latency-mode",
                                                         "Decoder low latency mode",
                                                         DEFAULT_LOW_LATENCY_MODE, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_DEC_SKIP_FRAMES,
        g_param_spec_enum("dec-skip-frames", "Type of frames to skip during decoding",
                          "Type of frames to skip during decoding", skip_frames_get_type(),
                          DEFAULT_DEC_SKIP_FRAMES, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_BUFFER_MODE,
        g_param_spec_enum("buffer-mode", "Control the buffering algorithm in use",
                          "Control the buffering algorithm in use", buffer_mode_get_type(),
                          DEFAULT_BUFFER_MODE, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_RTP_PROTOCOL,
        g_param_spec_enum("select-rtp-protocol", "Transport Protocol to use for RTP",
                          "Transport Protocol to use for RTP", rtp_protocol_get_type(),
                          DEFAULT_RTP_PROTOCOL, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_LEAKY,
                                    g_param_spec_enum("leaky", "Where the queue leaks, if at all",
                                                      "Where the queue leaks, if at all",
                                                      leaky_get_type(), DEFAULT_LEAKY, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_MAX_SIZE_BUFFERS,
        g_param_spec_uint("max-size-buffers", "Maximum number of buffers in the queue",
                          "Maximum number of buffers in the queue", 0, G_MAXUINT,
                          DEFAULT_MAX_SIZE_BUFFERS, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_FILE_LOOP,
                                    g_param_spec_boolean("file-loop", "Loop file sources after EOS",
                                                         "Loop file sources after EOS",
                                                         DEFAULT_FILE_LOOP, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_RTSP_RECONNECT_INTERVAL,
        g_param_spec_uint("rtsp-reconnect-interval", "RTSP Reconnect Interval",
                          "RTSP reconnect timeout seconds", 0, G_MAXUINT,
                          DEFAULT_RTSP_RECONNECT_INTERVAL, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_RTSP_INIT_RECONNECT_INTERVAL,
        g_param_spec_uint("init-rtsp-reconnect-interval",
                          "RTSP Reconnect Interval on rtspsrc error",
                          "RTSP reconnect on error timeout seconds", 0, G_MAXUINT,
                          DEFAULT_RTSP_INIT_RECONNECT_INTERVAL, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_RTSP_RECONNECT_ATTEMPTS,
        g_param_spec_int("rtsp-reconnect-attempts", "Set RTSP Reconnect attempts",
                         "Set RTSP reconnect attempts", G_MININT, G_MAXINT,
                         DEFAULT_RTSP_RECONNECT_ATTEMPTS, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_LATENCY,
                                    g_param_spec_uint("latency", "Latency",
                                                      "Jitterbuffer size in milliseconds", 0,
                                                      G_MAXUINT, DEFAULT_LATENCY, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_UDP_BUFFER_SIZE,
                                    g_param_spec_uint("udp-buffer-size", "UDP Buffer Size",
                                                      "UDP Buffer Size in bytes", 0, G_MAXUINT,
                                                      DEFAULT_UDP_BUFFER_SIZE, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD,
        g_param_spec_enum("smart-record", "Enable Smart Record", "Enable Smart Record",
                          smart_record_get_type(), DEFAULT_SMART_RECORD, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_DIR_PATH,
        g_param_spec_string("smart-rec-dir-path", "Path of directory to save the recorded file",
                            "Path of directory to save the recorded file", NULL, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_SMART_RECORD_FILE_PREFIX,
                                    g_param_spec_string("smart-rec-file-prefix",
                                                        "Prefix of file name for recorded video",
                                                        "Prefix of file name for recorded video",
                                                        DEFAULT_SMART_RECORD_PREFIX, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_VIDEO_CACHE,
        g_param_spec_uint("smart-rec-video-cache", "Size of video cache in seconds",
                          "DEPRECATED: Use smart-rec-cache", 0, G_MAXUINT,
                          DEFAULT_SMART_RECORD_CACHE, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_SMART_RECORD_CACHE,
                                    g_param_spec_uint("smart-rec-cache", "Size of cache in seconds",
                                                      "Size of cache in seconds", 0, G_MAXUINT,
                                                      DEFAULT_SMART_RECORD_CACHE, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_CONTAINER,
        g_param_spec_enum("smart-rec-container", "Container format of recorded video",
                          "Container format of recorded video", smart_record_container_get_type(),
                          DEFAULT_SMART_RECORD_CONTAINER, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_MODE,
        g_param_spec_enum("smart-rec-mode", "Smart record mode", "Smart record mode",
                          smart_record_mode_get_type(), DEFAULT_SMART_RECORD_MODE, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_SMART_RECORD_DEFAULT_DURATION,
        g_param_spec_uint("smart-rec-default-duration", "Smart record default duration",
                          "Stop recording after this duration if no stop event", 0, G_MAXUINT,
                          DEFAULT_SMART_RECORD_DEFAULT_DURATION, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_IPC_BUFFER_TIMESTAMP_COPY,
        g_param_spec_boolean("ipc-buffer-timestamp-copy", "Copy buffer timestamp for nvunixfdsrc",
                             "Copy buffer timestamp for nvunixfdsrc",
                             DEFAULT_IPC_BUFFER_TIMESTAMP_COPY, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_IPC_SOCKET_PATH,
        g_param_spec_string("ipc-socket-path", "Path to the control socket",
                            "Path to the control socket", NULL, PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_IPC_CONNECTION_ATTEMPTS,
        g_param_spec_int("ipc-connection-attempts", "ipc-connection-attempts",
                         "Max connection attempts (-1 unlimited)", -1, G_MAXINT,
                         DEFAULT_IPC_CONNECTION_ATTEMPTS, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_IPC_CONNECTION_INTERVAL,
        g_param_spec_uint64("ipc-connection-interval", "ipc-connection-interval",
                            "Connection interval in microseconds", 0, G_MAXUINT64,
                            DEFAULT_IPC_CONNECTION_INTERVAL, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_SENSORID_PADID_MAPPING,
                                    g_param_spec_boolean("sensorID-padID-mapping",
                                                         "SensorID PadID Mapping",
                                                         "Map sensor id integers onto mux pad ids",
                                                         DEFAULT_SENSORID_PADID_MAPPING, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_ENABLE_ERROR_PROPAGATION,
                                    g_param_spec_boolean("enable-error-propagation",
                                                         "Enable Error Propagation",
                                                         "Enable error message propagation (no-op)",
                                                         DEFAULT_ENABLE_ERROR_PROPAGATION, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_PROTO_LIB,
        g_param_spec_string("proto-lib", "Protocol Adapter Library Path",
                            "Message protocol adapter library (no-op)", NULL, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_CONN_STR,
        g_param_spec_string("conn-str", "Message Broker Connection String",
                            "Message broker connection string (no-op)", NULL, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_TOPIC,
                                    g_param_spec_string("topic", "Message Broker Topic",
                                                        "Message broker topic (no-op)", NULL,
                                                        PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_SIMULATE_FPS_INTERVAL_MS,
        g_param_spec_uint("simulate-fps-interval-ms", "Simulate FPS Interval",
                          "Frame interval in milliseconds for FPS simulation", 0, 1000, 0,
                          PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_BATCHED_PUSH_TIMEOUT,
        g_param_spec_int("batched-push-timeout", "(nvstreammux) Batched Push Timeout",
                         "Timeout in microseconds to push a partial batch; -1 wait infinitely", -1,
                         G_MAXINT, DEFAULT_BATCHED_PUSH_TIMEOUT, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_WIDTH,
        g_param_spec_uint("width", "(nvstreammux) Width",
                          "Width of each frame in output batched buffer", 0, G_MAXUINT,
                          DEFAULT_WIDTH, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_HEIGHT,
        g_param_spec_uint("height", "(nvstreammux) Height",
                          "Height of each frame in output batched buffer", 0, G_MAXUINT,
                          DEFAULT_HEIGHT, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_ENABLE_PADDING,
        g_param_spec_boolean("enable-padding", "(nvstreammux) Enable Padding",
                             "Maintain input aspect ratio when scaling", FALSE, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_NUM_SURFACES_PER_FRAME,
        g_param_spec_uint("num-surfaces-per-frame",
                          "(nvstreammux) Max number of surfaces per frame",
                          "Max number of surfaces per frame", 1, 4, DEFAULT_NUM_SURFACES, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_LIVE_SOURCE,
                                    g_param_spec_boolean("live-source", "(nvstreammux) live source",
                                                         "Inform muxer that sources are live",
                                                         DEFAULT_LIVE_SOURCE, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_SYNC_INPUTS,
        g_param_spec_boolean("sync-inputs", "(nvstreammux) Synchronize Inputs",
                             "Force synchronization of input frames", FALSE, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_BUFFER_POOL_SIZE,
        g_param_spec_uint("buffer-pool-size", "Buffer Pool Size",
                          "Maximum number of buffers from muxer's output pool", 0, 1024,
                          DEFAULT_BUFFER_POOL_SIZE, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_MAX_LATENCY,
                                    g_param_spec_uint("max-latency", "maximum lantency",
                                                      "Additional latency in live mode", 0,
                                                      G_MAXUINT, 0, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_ATTACH_SYS_TIME_STAMP,
                                    g_param_spec_boolean("attach-sys-ts",
                                                         "Set system timestamp as ntp timestamp",
                                                         "Attach system timestamp as ntp timestamp",
                                                         DEFAULT_ATTACH_SYS_TIME_STAMP, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_CONFIG_FILE_PATH,
                                    g_param_spec_string("config-file-path", "Set config file path",
                                                        "Mux configuration file path", NULL,
                                                        PFLAGS_R));
    g_object_class_install_property(
        gobject_class, PROP_NVBUF_MEMORY_TYPE,
        g_param_spec_int("nvbuf-memory-type", "Type of NvBufSurface memory allocated",
                         "Type of NvBufSurface memory allocated", 0, 4, 0, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_COMPUTE_HW,
        g_param_spec_int("compute-hw", "compute-hw", "Compute hardware", 0, 4, 0, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_INTERPOLATION_METHOD,
                                    g_param_spec_int("interpolation-method", "Interpolation-method",
                                                     "Set interpolation methods", 0, 6, 1, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_FRAME_NUM_RESET_ON_EOS,
        g_param_spec_boolean("frame-num-reset-on-eos", "Frame Number Reset on EOS",
                             "Reset frame numbers to 0 on EOS", FALSE, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_FRAME_NUM_RESET_ON_STREAM_RESET,
                                    g_param_spec_boolean("frame-num-reset-on-stream-reset",
                                                         "Frame Number Reset on stream reset",
                                                         "Reset frame numbers to 0 on stream reset",
                                                         FALSE, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_FRAME_DURATION,
                                    g_param_spec_int("frame-duration", "Frame duration",
                                                     "Duration of input frames in milliseconds", -1,
                                                     G_MAXINT, 0, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_ASYNC_PROCESS,
                                    g_param_spec_boolean("async-process",
                                                         "(nvstreammux) Asynchronous Process",
                                                         "Asynchronous processing of input frames",
                                                         DEFAULT_ASYNC_PROCESS, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_NO_PIPELINE_EOS,
        g_param_spec_boolean("drop-pipeline-eos", "(nvstreammux) No Pipeline EOS",
                             "Do not propagate EOS when all source pads are at EOS",
                             DEFAULT_NO_PIPELINE_EOS, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_EXTRACT_SEI_TYPE5_DATA_MUX,
        g_param_spec_boolean("extract-sei-type5-data", "Extract SEI data for Muxer",
                             "Extract SEI type5 on mux", DEFAULT_SEI_EXTRACT_DATA, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_SORT_BATCH_BUFFERS,
        g_param_spec_boolean("sort-batch", "Sort Batch Buffer in ascending order of pad-ids",
                             "Sort batch buffers", FALSE, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_CACHE_BUFFERS,
        g_param_spec_boolean("cache-buffer", "Render previous frame in case new frame is delayed",
                             "Cache previous frame", FALSE, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_CACHE_BUFFERS_TIMEOUT,
        g_param_spec_int("cache-buffer-timeout", "Cache Batch Buffer Timeout",
                         "Timeout in microseconds to reuse previous buffer", -1, G_MAXINT, -1,
                         PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_EXTRACT_SIM_TIME,
        g_param_spec_boolean("extract-sei-sim-time", "extract-sei-sim-time",
                             "Extract simulation time on output buffer", FALSE, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_ALIGN_FIRST_BUFFER,
                                    g_param_spec_boolean("align-first-buffer", "Align First Buffer",
                                                         "Align first buffer of all sources", FALSE,
                                                         PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_SYNC_INPUTS_NTP,
        g_param_spec_int("sync-inputs-ntp", "PTS difference between incoming NTP frames",
                         "Time in microseconds to synchronize incoming inputs based on ntp", 0,
                         G_MAXINT, 0, PFLAGS));
    g_object_class_install_property(
        gobject_class, PROP_DROP_BACKWARD_SEI,
        g_param_spec_boolean("drop-backward-sei", "Drop Backward SEI",
                             "Drop SEI messages with timestamps older than current frame", FALSE,
                             PFLAGS));
}

static void gst_nv_multi_uri_src_bin_init(GstNvMultiUriSrcBin *self)
{
    GstPadTemplate *tmpl;

    g_rec_mutex_init(&self->lock);
    g_mutex_init(&self->meta_lock);
    self->meta_table = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    g_mutex_init(&self->wq_lock);
    g_cond_init(&self->wq_cond);
    g_queue_init(&self->wq);
    g_object_set(G_OBJECT(self), "async-handling", TRUE, NULL);
    self->http_ip = g_strdup(DEFAULT_HTTP_IP);
    self->http_port = DEFAULT_HTTP_PORT;
    self->max_batch_size = DEFAULT_MAX_BATCH_SIZE;
    self->num_extra_surfaces = DEFAULT_NUM_EXTRA_SURFACES;
    self->gpu_id = DEFAULT_GPU_DEVICE_ID;
    self->cudadec_memtype = DEFAULT_CUDADEC_MEM_TYPE;
    self->drop_frame_interval = DEFAULT_DROP_FRAME_INTERVAL;
    self->drop_on_latency = DEFAULT_DROP_ON_LATENCY;
    self->dec_skip_frames = DEFAULT_DEC_SKIP_FRAMES;
    self->buffer_mode = DEFAULT_BUFFER_MODE;
    self->rtp_protocol = DEFAULT_RTP_PROTOCOL;
    self->leaky = DEFAULT_LEAKY;
    self->max_size_buffers = DEFAULT_MAX_SIZE_BUFFERS;
    self->file_loop = DEFAULT_FILE_LOOP;
    self->disable_passthrough = DEFAULT_DISABLE_PASSTHROUGH;
    self->disable_audio = DEFAULT_DISABLE_AUDIO;
    self->smart_record = DEFAULT_SMART_RECORD;
    self->smart_rec_file_prefix = g_strdup(DEFAULT_SMART_RECORD_PREFIX);
    self->smart_rec_cache = DEFAULT_SMART_RECORD_CACHE;
    self->smart_rec_container = DEFAULT_SMART_RECORD_CONTAINER;
    self->smart_rec_mode = DEFAULT_SMART_RECORD_MODE;
    self->smart_rec_default_duration = DEFAULT_SMART_RECORD_DEFAULT_DURATION;
    self->rtsp_reconnect_attempts = DEFAULT_RTSP_RECONNECT_ATTEMPTS;
    self->latency = DEFAULT_LATENCY;
    self->udp_buffer_size = DEFAULT_UDP_BUFFER_SIZE;
    self->ipc_connection_attempts = DEFAULT_IPC_CONNECTION_ATTEMPTS;
    self->ipc_connection_interval = DEFAULT_IPC_CONNECTION_INTERVAL;
    self->batched_push_timeout = DEFAULT_BATCHED_PUSH_TIMEOUT;
    self->width = DEFAULT_WIDTH;
    self->height = DEFAULT_HEIGHT;
    self->live_source = DEFAULT_LIVE_SOURCE;
    self->num_surfaces_per_frame = DEFAULT_NUM_SURFACES;
    self->attach_sys_ts = DEFAULT_ATTACH_SYS_TIME_STAMP;
    self->async_process = DEFAULT_ASYNC_PROCESS;
    self->drop_pipeline_eos = DEFAULT_NO_PIPELINE_EOS;
    self->buffer_pool_size = DEFAULT_BUFFER_POOL_SIZE;
    self->cache_buffer_timeout = -1;
    self->interpolation_method = 1;

    tmpl = gst_static_pad_template_get(&src_template);
    self->bin_src_pad = gst_ghost_pad_new_no_target_from_template("src", tmpl);
    gst_object_unref(tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->bin_src_pad);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SOURCE);
}

gboolean gst_nv_multi_uri_src_bin_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvmultiurisrcbin", GST_RANK_PRIMARY,
                                GST_TYPE_NV_MULTI_URI_SRC_BIN);
}
