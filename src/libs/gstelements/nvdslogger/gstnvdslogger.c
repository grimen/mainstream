/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdslogger — pass-through element (public Gst-nvdslogger guide). It counts
 * frames and, when show-fps is set, prints the measured FPS once per
 * fps-measurement-interval-sec: one line per stream when the buffers carry
 * NvDsBatchMeta (one frame meta per stream in the batch), otherwise one line
 * for the buffers. show-latency prints the latency of each frame of a batch
 * from nvds_measure_buffer_latency (nvds_latency_meta.h), which reports only
 * when latency tracking is enabled. silent suppresses every console print.
 * latency holds the initial packet for that many microseconds. Buffers are
 * passed through unchanged. This is the element the samples request; it is
 * not the test3 harness stand-in.
 */
#include "gstnvdslogger.h"

#include "gstnvdsmeta.h"
#include "nvds_audio_meta.h"
#include "nvds_latency_meta.h"
#include "nvdsmeta.h"

#include <gst/base/gstbasetransform.h>

typedef struct {
    guint frames;        /* since the start of the stream */
    guint window_frames; /* in the current interval */
} StreamCount;

typedef struct {
    GstBaseTransform parent;
    guint interval_sec;
    gboolean show_fps;
    gboolean silent;
    gboolean show_latency;
    guint latency_us;
    guint frames;
    guint window_frames;
    gint64 window_start_us;
    GTree *streams; /* source_id -> StreamCount, for buffers with NvDsBatchMeta */
    gboolean held;  /* the initial packet has been through the latency hold */
    gboolean flushing;
    GMutex lock;
    GCond cond;
} GstNvDsLogger;

typedef struct {
    GstBaseTransformClass parent_class;
} GstNvDsLoggerClass;

G_DEFINE_TYPE(GstNvDsLogger, gst_nvds_logger, GST_TYPE_BASE_TRANSFORM);

enum { PROP_0, PROP_SILENT, PROP_INTERVAL, PROP_SHOW_FPS, PROP_SHOW_LATENCY, PROP_LATENCY };

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nvds_logger_set_property(GObject *obj, guint id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvDsLogger *self = (GstNvDsLogger *)obj;
    switch (id) {
        case PROP_INTERVAL:
            self->interval_sec = g_value_get_uint(value);
            break;
        case PROP_SHOW_FPS:
            self->show_fps = g_value_get_boolean(value);
            break;
        case PROP_SILENT:
            self->silent = g_value_get_boolean(value);
            break;
        case PROP_SHOW_LATENCY:
            self->show_latency = g_value_get_boolean(value);
            break;
        case PROP_LATENCY:
            self->latency_us = g_value_get_uint(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nvds_logger_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec)
{
    GstNvDsLogger *self = (GstNvDsLogger *)obj;
    switch (id) {
        case PROP_INTERVAL:
            g_value_set_uint(value, self->interval_sec);
            break;
        case PROP_SHOW_FPS:
            g_value_set_boolean(value, self->show_fps);
            break;
        case PROP_SILENT:
            g_value_set_boolean(value, self->silent);
            break;
        case PROP_SHOW_LATENCY:
            g_value_set_boolean(value, self->show_latency);
            break;
        case PROP_LATENCY:
            g_value_set_uint(value, self->latency_us);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static GstCaps *gst_nvds_logger_transform_caps(GstBaseTransform *base, GstPadDirection direction,
                                               GstCaps *caps, GstCaps *filter)
{
    GstCaps *out = gst_caps_ref(caps);
    (void)base;
    (void)direction;
    if (filter) {
        GstCaps *hit = gst_caps_intersect_full(filter, out, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(out);
        out = hit;
    }
    return out;
}

static gint compare_source(gconstpointer a, gconstpointer b, gpointer data)
{
    guint x = GPOINTER_TO_UINT(a), y = GPOINTER_TO_UINT(b);
    (void)data;
    return x < y ? -1 : x > y;
}

/* Count the frames of a batch per stream: video and audio frame metas (an
 * audio batch keeps its frames in the same list). frame_meta_list is a public
 * field, so anything else in it is not a frame. Returns FALSE without batch
 * meta. */
static gboolean count_batch(GstNvDsLogger *self, GstBuffer *buf)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    NvDsFrameMetaList *l;
    if (!batch)
        return FALSE;
    nvds_acquire_meta_lock(batch);
    for (l = batch->frame_meta_list; l; l = l->next) {
        NvDsBaseMeta *base = (NvDsBaseMeta *)l->data;
        gpointer key;
        StreamCount *count;
        if (base && base->meta_type == NVDS_FRAME_META)
            key = GUINT_TO_POINTER(((NvDsFrameMeta *)base)->source_id);
        else if (base && base->meta_type == NVDS_AUDIO_FRAME_META)
            key = GUINT_TO_POINTER(((NvDsAudioFrameMeta *)base)->source_id);
        else
            continue;
        count = g_tree_lookup(self->streams, key);
        if (!count) {
            count = g_new0(StreamCount, 1);
            g_tree_insert(self->streams, key, count);
        }
        count->frames++;
        count->window_frames++;
        self->frames++;
    }
    nvds_release_meta_lock(batch);
    return TRUE;
}

static gboolean print_stream_fps(gpointer key, gpointer value, gpointer data)
{
    StreamCount *count = value;
    gdouble seconds = *(gdouble *)data;
    g_print("nvdslogger: stream=%u fps=%.2f frames=%u\n", GPOINTER_TO_UINT(key),
            (gdouble)count->window_frames / seconds, count->frames);
    count->window_frames = 0;
    return FALSE;
}

static void print_latency(GstBuffer *buf)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    NvDsFrameLatencyInfo *info;
    guint frames, n, i;
    /* One entry per frame in the list: nvds_measure_buffer_latency fills at
     * most that many. */
    nvds_acquire_meta_lock(batch);
    frames = g_list_length(batch->frame_meta_list);
    nvds_release_meta_lock(batch);
    if (!frames)
        return;
    info = g_new0(NvDsFrameLatencyInfo, frames);
    n = nvds_measure_buffer_latency(buf, info);
    for (i = 0; i < n; i++)
        g_print("nvdslogger: latency source=%u frame=%u latency=%.3f ms\n", info[i].source_id,
                info[i].frame_num, info[i].latency);
    g_free(info);
}

/* Hold the initial packet for latency microseconds. A flush or a stop ends
 * the hold early so the streaming thread can be shut down. */
static void hold_initial_packet(GstNvDsLogger *self)
{
    gint64 end;
    g_mutex_lock(&self->lock);
    if (self->held || self->latency_us == 0) {
        self->held = TRUE;
        g_mutex_unlock(&self->lock);
        return;
    }
    self->held = TRUE;
    end = g_get_monotonic_time() + (gint64)self->latency_us;
    while (!self->flushing && g_cond_wait_until(&self->cond, &self->lock, end))
        ;
    g_mutex_unlock(&self->lock);
}

static GstFlowReturn gst_nvds_logger_transform_ip(GstBaseTransform *base, GstBuffer *buf)
{
    GstNvDsLogger *self = (GstNvDsLogger *)base;
    gint64 now;
    gboolean batched;

    hold_initial_packet(self);
    batched = count_batch(self, buf);
    if (!batched) {
        self->frames++;
        self->window_frames++;
    }
    if (self->silent)
        return GST_FLOW_OK;
    if (batched && self->show_latency)
        print_latency(buf);
    if (!self->show_fps || self->interval_sec == 0)
        return GST_FLOW_OK;
    now = g_get_monotonic_time();
    if (self->window_start_us == 0)
        self->window_start_us = now;
    if (now - self->window_start_us >= (gint64)self->interval_sec * G_USEC_PER_SEC) {
        gdouble seconds = (gdouble)(now - self->window_start_us) / (gdouble)G_USEC_PER_SEC;
        if (g_tree_nnodes(self->streams))
            g_tree_foreach(self->streams, print_stream_fps, &seconds);
        if (self->window_frames)
            g_print("nvdslogger: fps=%.2f frames=%u\n", (gdouble)self->window_frames / seconds,
                    self->frames);
        self->window_frames = 0;
        self->window_start_us = now;
    }
    return GST_FLOW_OK;
}

static void set_flushing(GstNvDsLogger *self, gboolean flushing)
{
    g_mutex_lock(&self->lock);
    self->flushing = flushing;
    g_cond_broadcast(&self->cond);
    g_mutex_unlock(&self->lock);
}

static gboolean gst_nvds_logger_sink_event(GstBaseTransform *base, GstEvent *event)
{
    GstNvDsLogger *self = (GstNvDsLogger *)base;
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_START)
        set_flushing(self, TRUE);
    else if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
        set_flushing(self, FALSE);
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS && self->show_fps && !self->silent)
        g_print("nvdslogger: eos frames=%u\n", self->frames);
    return GST_BASE_TRANSFORM_CLASS(gst_nvds_logger_parent_class)->sink_event(base, event);
}

static GstStateChangeReturn gst_nvds_logger_change_state(GstElement *element,
                                                         GstStateChange transition)
{
    GstNvDsLogger *self = (GstNvDsLogger *)element;
    /* Release a held initial packet before the pads deactivate. */
    if (transition == GST_STATE_CHANGE_PAUSED_TO_READY)
        set_flushing(self, TRUE);
    return GST_ELEMENT_CLASS(gst_nvds_logger_parent_class)->change_state(element, transition);
}

/* Each run starts with fresh counts and a new initial packet. */
static gboolean gst_nvds_logger_start(GstBaseTransform *base)
{
    GstNvDsLogger *self = (GstNvDsLogger *)base;
    self->frames = 0;
    self->window_frames = 0;
    self->window_start_us = 0;
    g_tree_remove_all(self->streams);
    g_mutex_lock(&self->lock);
    self->held = FALSE;
    self->flushing = FALSE;
    g_mutex_unlock(&self->lock);
    return TRUE;
}

static void gst_nvds_logger_finalize(GObject *obj)
{
    GstNvDsLogger *self = (GstNvDsLogger *)obj;
    g_tree_unref(self->streams);
    g_mutex_clear(&self->lock);
    g_cond_clear(&self->cond);
    G_OBJECT_CLASS(gst_nvds_logger_parent_class)->finalize(obj);
}

static void gst_nvds_logger_class_init(GstNvDsLoggerClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *transform_class = GST_BASE_TRANSFORM_CLASS(klass);

    object_class->set_property = gst_nvds_logger_set_property;
    object_class->get_property = gst_nvds_logger_get_property;
    object_class->finalize = gst_nvds_logger_finalize;
    g_object_class_install_property(
        object_class, PROP_SILENT,
        g_param_spec_boolean("silent", "Silent", "Suppress console output", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        object_class, PROP_INTERVAL,
        g_param_spec_uint("fps-measurement-interval-sec", "FPS measurement interval",
                          "Seconds between FPS reports", 0, G_MAXUINT, 5,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        object_class, PROP_SHOW_FPS,
        g_param_spec_boolean("show-fps", "Show FPS", "Print the measured frame rate", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        object_class, PROP_SHOW_LATENCY,
        g_param_spec_boolean("show-latency", "Show latency",
                             "Print frame-level latency when latency measurement is enabled", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        object_class, PROP_LATENCY,
        g_param_spec_uint("latency", "Latency", "Microseconds to delay the initial packet", 0,
                          G_MAXUINT, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);
    gst_element_class_set_static_metadata(element_class, "NvDsLogger", "Filter",
                                          "Count frames per stream and print FPS and latency",
                                          "mainstream contributors");
    transform_class->transform_caps = GST_DEBUG_FUNCPTR(gst_nvds_logger_transform_caps);
    transform_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nvds_logger_transform_ip);
    transform_class->sink_event = GST_DEBUG_FUNCPTR(gst_nvds_logger_sink_event);
    transform_class->start = GST_DEBUG_FUNCPTR(gst_nvds_logger_start);
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nvds_logger_change_state);
    /* passthrough would skip transform_ip, so the frame count would stay 0. */
    transform_class->passthrough_on_same_caps = FALSE;
}

static void gst_nvds_logger_init(GstNvDsLogger *self)
{
    self->interval_sec = 5;
    self->streams = g_tree_new_full(compare_source, NULL, NULL, g_free);
    g_mutex_init(&self->lock);
    g_cond_init(&self->cond);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
}

gboolean gst_nvds_logger_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdslogger", GST_RANK_PRIMARY, gst_nvds_logger_get_type());
}
