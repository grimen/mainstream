/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultiurisrcbin — clean-room GstBin matching DS 9.1 gst-nvmultiurisrcbin
 * factory / pad / property names. Inner graph: N × nvurisrcbin → nvstreammux,
 * ghost mux src. REST v1 stream add/remove on ip-address:port when port != 0.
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

struct _GstNvMultiUriSource {
    GstNvMultiUriSrcBin *parent;
    gchar *uri;
    gchar *sensor_id;
    gchar *sensor_name;
    guint source_id;
    GstElement *uribin;
    GstPad *mux_sink;
    gulong pad_added_id;
    gboolean linked;
    gboolean removing;
};

struct _GstNvMultiUriSrcBin {
    GstBin parent;
    GRecMutex lock;
    GstElement *mux;
    GstPad *bin_src_pad;
    GList *sources;
    guint n_sources;
    guint next_source_id;
    GstNvMultiUriRest *rest;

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

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS(GST_VIDEO_CAPS_MAKE_WITH_FEATURES(
        "memory:NVMM", "{ NV12, RGBA, I420 }") ";" GST_VIDEO_CAPS_MAKE("{ NV12, RGBA, I420 }")));

static gboolean add_source(GstNvMultiUriSrcBin *self, const gchar *uri, const gchar *sensor_id,
                           const gchar *sensor_name);
static gboolean remove_source(GstNvMultiUriSrcBin *self, const gchar *uri, const gchar *sensor_id);

static GType mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "Video-only", "video"}, {1, "Audio-only", "audio"}, {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvMultiUriSrcBinMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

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
    if (!v)
        return NULL;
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

static void source_free(GstNvMultiUriSource *src)
{
    if (!src)
        return;
    g_free(src->uri);
    g_free(src->sensor_id);
    g_free(src->sensor_name);
    g_free(src);
}

static void apply_mux_props(GstNvMultiUriSrcBin *self)
{
    gint timeout;
    GObject *mux;

    if (!self->mux)
        return;
    mux = G_OBJECT(self->mux);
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
}

static void on_src_pad_added(GstElement *uribin, GstPad *pad, gpointer data)
{
    GstNvMultiUriSource *src = data;
    GstNvMultiUriSrcBin *self = src->parent;
    gchar *pname;
    GstPadLinkReturn lr;

    (void)uribin;
    if (src->removing || src->linked)
        return;
    if (!g_str_has_prefix(GST_PAD_NAME(pad), "vsrc_"))
        return;
    g_rec_mutex_lock(&self->lock);
    if (src->removing || src->linked || !self->mux) {
        g_rec_mutex_unlock(&self->lock);
        return;
    }
    pname = g_strdup_printf("sink_%u", src->source_id);
    src->mux_sink = gst_element_request_pad_simple(self->mux, pname);
    g_free(pname);
    if (!src->mux_sink) {
        GST_ERROR_OBJECT(self, "mux sink_%u request failed", src->source_id);
        g_rec_mutex_unlock(&self->lock);
        return;
    }
    g_rec_mutex_unlock(&self->lock);
    lr = gst_pad_link(pad, src->mux_sink);
    if (lr != GST_PAD_LINK_OK) {
        GST_ERROR_OBJECT(self, "link vsrc -> mux sink_%u failed (%d)", src->source_id, lr);
        return;
    }
    src->linked = TRUE;
}

static guint alloc_source_id(GstNvMultiUriSrcBin *self, const gchar *sensor_id)
{
    guint id;

    if (self->sensorid_padid_mapping && sensor_id && sensor_id[0]) {
        gchar *end = NULL;
        unsigned long v = strtoul(sensor_id, &end, 10);
        if (end && end != sensor_id && *end == '\0')
            return (guint)v;
    }
    id = self->next_source_id++;
    return id;
}

static void sync_children_async(GstElement *element, gpointer user)
{
    (void)user;
    gst_bin_sync_children_states(GST_BIN(element));
}

static gboolean rest_add_cb(gpointer user, const gchar *uri, const gchar *sensor_id,
                            const gchar *sensor_name)
{
    GstNvMultiUriSrcBin *self = user;
    gboolean ok;

    g_rec_mutex_lock(&self->lock);
    ok = add_source(self, uri, sensor_id, sensor_name);
    g_rec_mutex_unlock(&self->lock);
    if (ok)
        gst_element_call_async(GST_ELEMENT(self), sync_children_async, NULL, NULL);
    return ok;
}

static gboolean rest_remove_cb(gpointer user, const gchar *uri, const gchar *sensor_id)
{
    GstNvMultiUriSrcBin *self = user;
    gboolean ok;

    g_rec_mutex_lock(&self->lock);
    ok = remove_source(self, uri, sensor_id);
    g_rec_mutex_unlock(&self->lock);
    return ok;
}

static gboolean add_source(GstNvMultiUriSrcBin *self, const gchar *uri, const gchar *sensor_id,
                           const gchar *sensor_name)
{
    GstNvMultiUriSource *src;
    gchar *name;
    GstPad *vsrc;

    if (!uri || !uri[0] || !self->mux)
        return FALSE;
    if (self->n_sources >= self->max_batch_size)
        return FALSE;
    if (sensor_id && sensor_id[0] && find_source_by_sensor(self, sensor_id))
        return FALSE;

    src = g_new0(GstNvMultiUriSource, 1);
    src->parent = self;
    src->uri = g_strdup(uri);
    src->sensor_id = sensor_id && sensor_id[0] ? g_strdup(sensor_id) : NULL;
    src->sensor_name = sensor_name && sensor_name[0] ? g_strdup(sensor_name) : NULL;
    src->source_id = alloc_source_id(self, src->sensor_id);
    name = g_strdup_printf("nvurisrcbin_%u", src->source_id);
    src->uribin = gst_element_factory_make("nvurisrcbin", name);
    g_free(name);
    if (!src->uribin) {
        GST_ERROR_OBJECT(self, "gst_element_factory_make(nvurisrcbin) failed");
        source_free(src);
        return FALSE;
    }
    apply_src_props(self, src->uribin, src->uri, (gint)src->source_id);
    gst_bin_add(GST_BIN(self), src->uribin);
    src->pad_added_id =
        g_signal_connect(src->uribin, "pad-added", G_CALLBACK(on_src_pad_added), src);
    vsrc = gst_element_get_static_pad(src->uribin, "vsrc_0");
    if (vsrc) {
        on_src_pad_added(src->uribin, vsrc, src);
        gst_object_unref(vsrc);
    }
    self->sources = g_list_append(self->sources, src);
    self->n_sources++;
    return TRUE;
}

static gboolean remove_source(GstNvMultiUriSrcBin *self, const gchar *uri, const gchar *sensor_id)
{
    GstNvMultiUriSource *src = NULL;
    GList *l;

    for (l = self->sources; l; l = l->next) {
        GstNvMultiUriSource *s = l->data;
        if (sensor_id && s->sensor_id && strcmp(s->sensor_id, sensor_id) == 0) {
            src = s;
            break;
        }
        if (!src && uri && s->uri && strcmp(s->uri, uri) == 0)
            src = s;
    }
    if (!src)
        return FALSE;
    src->removing = TRUE;
    if (src->pad_added_id && src->uribin)
        g_signal_handler_disconnect(src->uribin, src->pad_added_id);
    src->pad_added_id = 0;
    if (src->uribin) {
        GstPad *vsrc = gst_element_get_static_pad(src->uribin, "vsrc_0");
        if (vsrc && src->mux_sink)
            gst_pad_unlink(vsrc, src->mux_sink);
        if (vsrc)
            gst_object_unref(vsrc);
        gst_element_set_state(src->uribin, GST_STATE_NULL);
        gst_bin_remove(GST_BIN(self), src->uribin);
        src->uribin = NULL;
    }
    if (src->mux_sink && self->mux) {
        gst_element_release_request_pad(self->mux, src->mux_sink);
        gst_object_unref(src->mux_sink);
        src->mux_sink = NULL;
    }
    self->sources = g_list_remove(self->sources, src);
    self->n_sources--;
    source_free(src);
    return TRUE;
}

static void teardown_sources(GstNvMultiUriSrcBin *self)
{
    while (self->sources) {
        GstNvMultiUriSource *src = self->sources->data;
        const gchar *sid = src->sensor_id;
        const gchar *uri = src->uri;
        remove_source(self, uri, sid);
    }
}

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
        return FALSE;
    }
    gst_object_unref(muxsrc);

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
        self->rest = gst_nv_multi_uri_rest_start(self->http_ip, self->http_port, self, rest_add_cb,
                                                 rest_remove_cb);
        if (!self->rest) {
            GST_WARNING_OBJECT(self, "REST server start failed on %s:%u",
                               self->http_ip ? self->http_ip : "?", self->http_port);
        }
    }
    return TRUE;
}

static void teardown_bin(GstNvMultiUriSrcBin *self)
{
    gst_nv_multi_uri_rest_stop(self->rest);
    self->rest = NULL;
    teardown_sources(self);
    if (self->bin_src_pad)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->bin_src_pad), NULL);
    if (self->mux) {
        gst_element_set_state(self->mux, GST_STATE_NULL);
        gst_bin_remove(GST_BIN(self), self->mux);
        self->mux = NULL;
    }
    self->next_source_id = 0;
}

static GstStateChangeReturn gst_nv_multi_uri_src_bin_change_state(GstElement *element,
                                                                  GstStateChange transition)
{
    GstNvMultiUriSrcBin *self = GST_NV_MULTI_URI_SRC_BIN(element);
    GstStateChangeReturn ret;

    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        g_rec_mutex_lock(&self->lock);
        if (!setup_bin(self)) {
            g_rec_mutex_unlock(&self->lock);
            return GST_STATE_CHANGE_FAILURE;
        }
        g_rec_mutex_unlock(&self->lock);
    }
    if (transition == GST_STATE_CHANGE_READY_TO_NULL) {
        GstNvMultiUriRest *rest;
        g_rec_mutex_lock(&self->lock);
        rest = self->rest;
        self->rest = NULL;
        g_rec_mutex_unlock(&self->lock);
        gst_nv_multi_uri_rest_stop(rest);
    }
    ret =
        GST_ELEMENT_CLASS(gst_nv_multi_uri_src_bin_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL) {
        g_rec_mutex_lock(&self->lock);
        teardown_bin(self);
        g_rec_mutex_unlock(&self->lock);
    }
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
            self->cudadec_memtype = g_value_get_int(value);
            break;
        case PROP_DROP_FRAME_INTERVAL:
            self->drop_frame_interval = g_value_get_uint(value);
            break;
        case PROP_DROP_ON_LATENCY:
            self->drop_on_latency = g_value_get_boolean(value);
            break;
        case PROP_DEC_SKIP_FRAMES:
            self->dec_skip_frames = g_value_get_int(value);
            break;
        case PROP_BUFFER_MODE:
            self->buffer_mode = g_value_get_int(value);
            break;
        case PROP_RTP_PROTOCOL:
            self->rtp_protocol = g_value_get_int(value);
            break;
        case PROP_LEAKY:
            self->leaky = g_value_get_int(value);
            break;
        case PROP_MAX_SIZE_BUFFERS:
            self->max_size_buffers = g_value_get_uint(value);
            break;
        case PROP_FILE_LOOP:
            self->file_loop = g_value_get_boolean(value);
            break;
        case PROP_SMART_RECORD:
            self->smart_record = g_value_get_int(value);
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
            self->smart_rec_container = g_value_get_int(value);
            break;
        case PROP_SMART_RECORD_MODE:
            self->smart_rec_mode = g_value_get_int(value);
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
            g_value_set_int(value, self->cudadec_memtype);
            break;
        case PROP_DROP_FRAME_INTERVAL:
            g_value_set_uint(value, self->drop_frame_interval);
            break;
        case PROP_DROP_ON_LATENCY:
            g_value_set_boolean(value, self->drop_on_latency);
            break;
        case PROP_DEC_SKIP_FRAMES:
            g_value_set_int(value, self->dec_skip_frames);
            break;
        case PROP_BUFFER_MODE:
            g_value_set_int(value, self->buffer_mode);
            break;
        case PROP_RTP_PROTOCOL:
            g_value_set_int(value, self->rtp_protocol);
            break;
        case PROP_LEAKY:
            g_value_set_int(value, self->leaky);
            break;
        case PROP_MAX_SIZE_BUFFERS:
            g_value_set_uint(value, self->max_size_buffers);
            break;
        case PROP_FILE_LOOP:
            g_value_set_boolean(value, self->file_loop);
            break;
        case PROP_SMART_RECORD:
            g_value_set_int(value, self->smart_record);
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
            g_value_set_int(value, self->smart_rec_container);
            break;
        case PROP_SMART_RECORD_MODE:
            g_value_set_int(value, self->smart_rec_mode);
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
                                                        "Alias of ip-address (packet #183)",
                                                        DEFAULT_HTTP_IP, PFLAGS_R));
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
    g_object_class_install_property(gobject_class, PROP_CUDADEC_MEM_TYPE,
                                    g_param_spec_int("cudadec-memtype",
                                                     "Memory type for cuda decoder buffers",
                                                     "Memory type for cuda decoder buffers", 0, 2,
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
    g_object_class_install_property(gobject_class, PROP_DEC_SKIP_FRAMES,
                                    g_param_spec_int("dec-skip-frames",
                                                     "Type of frames to skip during decoding",
                                                     "Type of frames to skip during decoding", 0, 2,
                                                     DEFAULT_DEC_SKIP_FRAMES, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_BUFFER_MODE,
                                    g_param_spec_int("buffer-mode",
                                                     "Control the buffering algorithm in use",
                                                     "Control the buffering algorithm in use", 0, 4,
                                                     DEFAULT_BUFFER_MODE, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_RTP_PROTOCOL,
                                    g_param_spec_int("select-rtp-protocol",
                                                     "Transport Protocol to use for RTP",
                                                     "Transport Protocol to use for RTP", 0, 20,
                                                     DEFAULT_RTP_PROTOCOL, PFLAGS_R));
    g_object_class_install_property(gobject_class, PROP_LEAKY,
                                    g_param_spec_int("leaky", "Where the queue leaks, if at all",
                                                     "Where the queue leaks, if at all", 0, 2,
                                                     DEFAULT_LEAKY, PFLAGS_R));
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
    g_object_class_install_property(gobject_class, PROP_SMART_RECORD,
                                    g_param_spec_int("smart-record", "Enable Smart Record",
                                                     "Enable Smart Record (no-op)", 0, 2,
                                                     DEFAULT_SMART_RECORD, PFLAGS));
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
    g_object_class_install_property(gobject_class, PROP_SMART_RECORD_CONTAINER,
                                    g_param_spec_int("smart-rec-container",
                                                     "Container format of recorded video",
                                                     "Container format of recorded video", 0, 1,
                                                     DEFAULT_SMART_RECORD_CONTAINER, PFLAGS));
    g_object_class_install_property(gobject_class, PROP_SMART_RECORD_MODE,
                                    g_param_spec_int("smart-rec-mode", "Smart record mode",
                                                     "Smart record mode", 0, 2,
                                                     DEFAULT_SMART_RECORD_MODE, PFLAGS));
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
