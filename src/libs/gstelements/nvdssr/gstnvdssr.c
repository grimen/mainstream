/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Smart record (gst-nvdssr) — cache encoded AUs, NvDsSRStart/Stop writes
 * an MP4/MKV clip. Contract: frozen includes/gst-nvdssr.h. GREEN
 * src/gst-utils/gst-nvdssr is Apache/CPU and is left read-only.
 *
 * History (startTime): upstream holds the last cacheSize seconds in the cache
 * queue via min-threshold-time and shrinks max-size-time to startTime on
 * Start. min-threshold-time deadlocks serialized queries (GNOME#762875), so
 * here the cache is a GQueue of buffer refs filled by the queue src probes.
 * Start snapshots the cache from the first key frame at or after
 * t1 - startTime (and the audio from that point); the next buffer on each
 * pad pushes the snapshot downstream ahead of itself.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gst-nvdssr.h"
#include "sr_mux.h"

#include <gst/pbutils/pbutils.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

GST_DEBUG_CATEGORY_STATIC(gst_nvdssr_debug);
#define GST_CAT_DEFAULT gst_nvdssr_debug

#define NVDSSR_MAX_RECORD_DURATION 300
#define NVDSSR_DEFAULT_RECORD_DURATION 10
#define NVDSSR_DEFAULT_CACHE_DURATION 30

typedef struct {
    GstBin parent;
    NvDsSRContext *ctx;
} GstNvDsSRBin;

typedef struct {
    GstBinClass parent_class;
} GstNvDsSRBinClass;

#define GST_TYPE_NVDS_SR_BIN (gst_nvds_sr_bin_get_type())
#define GST_NVDS_SR_BIN(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDS_SR_BIN, GstNvDsSRBin))

static GType gst_nvds_sr_bin_get_type(void);

typedef struct {
    GstClockTime rt; /* running time: puts audio and video on one timeline */
    GstBuffer *buf;
} SrCached;

typedef struct {
    guint timeout_src_id;
    GThread *user_callback_thread;
    GCond reset_cond;
    GstElement *muxer;
    GstElement *enc_que;
    GstElement *enc_audio_que;
    GstElement *record_audio_que;
    gboolean have_video;
    gboolean have_audio;
    GstClockTime last_pts;
    GstClockTime last_pts_audio;
    gboolean have_invalid_pts;
    gulong video_probe_id;
    gulong audio_probe_id;
    gint session_id;
    gboolean completing;
    gint stream_eos;
    guint64 video_seen;
    guint64 video_non_delta;
    guint64 video_recorded;
    GQueue video_cache;
    GQueue audio_cache;
    /* Snapshot of the cache taken by Start, pushed by the next buffer. */
    GQueue video_replay;
    GQueue audio_replay;
    /* Set only by the pad's own streaming thread while it replays. */
    gboolean video_replaying;
    gboolean audio_replaying;
    GstSegment video_segment;
    GstSegment audio_segment;
} NvDsSRContextPriv;

static void gst_nvds_sr_bin_init(GstNvDsSRBin *self)
{
    self->ctx = NULL;
}

static void on_encode_complete(NvDsSRContext *ctx);

static void gst_nvds_sr_bin_handle_message(GstBin *bin, GstMessage *message)
{
    GstNvDsSRBin *self = GST_NVDS_SR_BIN(bin);
    NvDsSRContext *ctx = self->ctx;
    GstBinClass *parent_class = GST_BIN_CLASS(g_type_class_peek_parent(GST_BIN_GET_CLASS(bin)));

    if (ctx && ctx->encodebin && GST_MESSAGE_SRC(message) == GST_OBJECT(ctx->encodebin)) {
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
            /* A recording-stop EOS is private to this bin. Once reset has
             * completed, EOS came from the upstream stream and must reach the
             * parent pipeline, including when no recording is active. */
            if (!ctx->resetDone) {
                on_encode_complete(ctx);
                gst_message_unref(message);
                return;
            }
        }
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ELEMENT) {
            const GstStructure *structure = gst_message_get_structure(message);
            if (structure && gst_structure_has_name(structure, "GstBinForwarded") &&
                gst_structure_has_field(structure, "message")) {
                const GValue *val = gst_structure_get_value(structure, "message");
                if (val && G_VALUE_TYPE(val) == GST_TYPE_MESSAGE) {
                    GstMessage *child = g_value_get_boxed(val);
                    /* A queue can forward EOS before the muxer/filesink has
                     * finalized the MP4.  Complete only when the filesink
                     * itself reports EOS. */
                    if (child && GST_MESSAGE_TYPE(child) == GST_MESSAGE_EOS &&
                        GST_MESSAGE_SRC(child) == GST_OBJECT(ctx->filesink)) {
                        on_encode_complete(ctx);
                        gst_message_unref(message);
                        return;
                    }
                }
            }
        }
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_STATE_CHANGED) {
            GstState old_s = GST_STATE_NULL, new_s = GST_STATE_NULL;
            gst_message_parse_state_changed(message, &old_s, &new_s, NULL);
            g_mutex_lock(&ctx->flowLock);
            ctx->isPlaying = (new_s == GST_STATE_PLAYING);
            g_mutex_unlock(&ctx->flowLock);
        }
    }

    if (parent_class && parent_class->handle_message)
        parent_class->handle_message(bin, message);
    else
        gst_message_unref(message);
}

static void gst_nvds_sr_bin_class_init(GstNvDsSRBinClass *klass)
{
    GST_BIN_CLASS(klass)->handle_message = gst_nvds_sr_bin_handle_message;
}

G_DEFINE_TYPE(GstNvDsSRBin, gst_nvds_sr_bin, GST_TYPE_BIN);

static void cached_free(gpointer p)
{
    SrCached *c = p;
    if (!c)
        return;
    if (c->buf)
        gst_buffer_unref(c->buf);
    g_free(c);
}

static void cache_clear(GQueue *q)
{
    g_queue_clear_full(q, cached_free);
}

/* Running time of buf in seg; PTS when the segment can't map it. */
static GstClockTime buffer_rt(const GstSegment *seg, GstBuffer *buf)
{
    GstClockTime rt = GST_CLOCK_TIME_NONE;
    if (seg->format == GST_FORMAT_TIME)
        rt = gst_segment_to_running_time(seg, GST_FORMAT_TIME, GST_BUFFER_PTS(buf));
    return GST_CLOCK_TIME_IS_VALID(rt) ? rt : GST_BUFFER_PTS(buf);
}

static void cache_add(GQueue *q, GstBuffer *buf, const GstSegment *seg, GstClockTime window)
{
    SrCached *c = g_new0(SrCached, 1);
    c->buf = gst_buffer_ref(buf);
    c->rt = buffer_rt(seg, buf);
    g_queue_push_tail(q, c);
    if (window == 0 || c->rt == GST_CLOCK_TIME_NONE)
        return;
    while (!g_queue_is_empty(q)) {
        SrCached *head = g_queue_peek_head(q);
        if (head->rt == GST_CLOCK_TIME_NONE || c->rt < head->rt)
            break;
        if (c->rt - head->rt <= window)
            break;
        g_queue_pop_head(q);
        cached_free(head);
    }
}

static void replay_clear(GQueue *q)
{
    g_queue_clear_full(q, (GDestroyNotify)gst_buffer_unref);
}

/* Running time of the newest cached buffer minus window, clamped at 0. */
static GstClockTime cache_window_start(GQueue *q, GstClockTime window)
{
    SrCached *last = g_queue_peek_tail(q);
    if (!last || !GST_CLOCK_TIME_IS_VALID(last->rt))
        return GST_CLOCK_TIME_NONE;
    return last->rt > window ? last->rt - window : 0;
}

/*
 * Ref cached buffers with running time >= from into out, starting at the
 * first key frame when need_key. The cache itself is left intact for later
 * Starts. Returns the running time of the first buffer taken, or
 * GST_CLOCK_TIME_NONE.
 */
static GstClockTime cache_snapshot(GQueue *cache, GQueue *out, GstClockTime from, gboolean need_key)
{
    GstClockTime first = GST_CLOCK_TIME_NONE;
    GList *l;

    if (!GST_CLOCK_TIME_IS_VALID(from))
        return first;
    for (l = cache->head; l; l = l->next) {
        SrCached *c = l->data;
        if (!GST_CLOCK_TIME_IS_VALID(first)) {
            if (!GST_CLOCK_TIME_IS_VALID(c->rt) || c->rt < from)
                continue;
            if (need_key && GST_BUFFER_FLAG_IS_SET(c->buf, GST_BUFFER_FLAG_DELTA_UNIT))
                continue;
            first = c->rt;
        }
        g_queue_push_tail(out, gst_buffer_ref(c->buf));
    }
    return first;
}

/*
 * Push a Start snapshot downstream from the pad's streaming thread, ahead of
 * the buffer being probed. Chaining to the peer avoids reentering this source
 * pad's probe, which can hold the stream lock on older GStreamer versions.
 */
static void replay_push(GstPad *pad, GQueue *q, gboolean *replaying)
{
    GstPad *peer = gst_pad_get_peer(pad);
    GstBuffer *buf;
    GstFlowReturn ret = peer ? GST_FLOW_OK : GST_FLOW_NOT_LINKED;

    *replaying = TRUE;
    while ((buf = g_queue_pop_head(q))) {
        if (ret == GST_FLOW_OK)
            ret = gst_pad_chain(peer, buf);
        else
            gst_buffer_unref(buf);
    }
    *replaying = FALSE;
    if (peer)
        gst_object_unref(peer);
}

static void ensure_debug(void)
{
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        GST_DEBUG_CATEGORY_INIT(gst_nvdssr_debug, "nvdssr", 0, "smart record");
        g_once_init_leave(&once, 1);
    }
}

static void set_new_file_name(NvDsSRContext *ctx)
{
    gchar *filename = NULL;
    char time_data[16];
    const gchar *ext = "mp4";
    time_t rawtime;
    struct tm tm_log;
    static int counter = 0;

    g_return_if_fail(ctx);
    if (ctx->initParams.containerType == NVDSSR_CONTAINER_MKV)
        ext = "mkv";
    time(&rawtime);
    gmtime_r(&rawtime, &tm_log);
    strftime(time_data, sizeof(time_data), "%Y%m%d-%H%M%S", &tm_log);
    if (ctx->initParams.dirpath) {
        filename = g_strdup_printf("%s/%s_%05d_%s_%ld.%s", ctx->initParams.dirpath,
                                   ctx->initParams.fileNamePrefix, counter++, time_data,
                                   (long)getpid(), ext);
    }
    else {
        filename = g_strdup_printf("%s_%05d_%s_%ld.%s", ctx->initParams.fileNamePrefix, counter++,
                                   time_data, (long)getpid(), ext);
    }
    gst_element_set_state(ctx->filesink, GST_STATE_NULL);
    g_object_set(G_OBJECT(ctx->filesink), "location", filename, "sync", FALSE, "async", FALSE,
                 NULL);
    gst_element_set_locked_state(ctx->filesink, FALSE);
    if (GST_STATE(ctx->recordbin) >= GST_STATE_PAUSED)
        gst_element_set_state(ctx->filesink, GST_STATE_PLAYING);
    else
        gst_element_sync_state_with_parent(ctx->filesink);
    g_free(filename);
}

static gpointer reset_encode_bin(gpointer data)
{
    NvDsSRContext *ctx = data;
    NvDsSRContextPriv *priv;

    g_return_val_if_fail(ctx, NULL);
    priv = ctx->privData;
    g_usleep(10000);
    if (gst_element_set_state(ctx->encodebin, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE)
        GST_ERROR_OBJECT(ctx->encodebin, "Failed in resetting encodebin");
    gst_element_set_state(ctx->filesink, GST_STATE_NULL);
    g_object_set(G_OBJECT(ctx->filesink), "location", "/dev/null", NULL);
    if (!gst_element_sync_state_with_parent(ctx->encodebin))
        GST_ERROR_OBJECT(ctx->encodebin, "Couldn't sync encodebin with parent");
    g_mutex_lock(&ctx->flowLock);
    ctx->resetDone = TRUE;
    priv->completing = FALSE;
    g_cond_signal(&priv->reset_cond);
    g_mutex_unlock(&ctx->flowLock);
    return NULL;
}

static gpointer run_user_callback(gpointer data)
{
    NvDsSRRecordingInfo *info = data;
    NvDsSRContext *ctx;
    NvDsSRContextPriv *priv;
    gchar *file;
    gchar *rpath = NULL;
    gchar *uri;
    GstDiscoverer *discoverer;
    GstDiscovererInfo *dis_info;
    GError *err = NULL;

    g_return_val_if_fail(info, NULL);
    ctx = info->ctx;
    priv = ctx->privData;
    file = info->filename;
    if (!file || !g_strcmp0(file, "/dev/null")) {
        g_free(file);
        g_free(info);
        return NULL;
    }
    {
        gchar *slash = g_strrstr(file, "/");
        if (slash) {
            info->filename = g_strdup(slash + 1);
            g_free(file);
        }
    }
    if (ctx->initParams.dirpath)
        rpath = realpath(ctx->initParams.dirpath, NULL);
    else
        rpath = realpath("./", NULL);
    uri = g_strconcat("file://", rpath ? rpath : "", "/", info->filename, NULL);
    g_free(rpath);

    info->containerType = ctx->initParams.containerType;
    info->dirpath = ctx->initParams.dirpath;
    info->sessionId = (NvDsSRSessionId)priv->session_id;
    info->containsVideo = priv->have_video;
    info->containsAudio = priv->have_audio;
    info->width = ctx->initParams.width;
    info->height = ctx->initParams.height;

    discoverer = gst_discoverer_new(GST_SECOND, &err);
    if (discoverer) {
        dis_info = gst_discoverer_discover_uri(discoverer, uri, &err);
        if (dis_info) {
            GList *vlist = gst_discoverer_info_get_video_streams(dis_info);
            GList *alist = gst_discoverer_info_get_audio_streams(dis_info);
            info->duration = gst_discoverer_info_get_duration(dis_info) / 1000000;
            if (vlist) {
                GstDiscovererVideoInfo *vinfo = vlist->data;
                info->width = gst_discoverer_video_info_get_width(vinfo);
                info->height = gst_discoverer_video_info_get_height(vinfo);
                info->containsVideo = TRUE;
                gst_discoverer_stream_info_list_free(vlist);
            }
            if (alist) {
                GstDiscovererAudioInfo *ainfo = alist->data;
                info->channels = gst_discoverer_audio_info_get_channels(ainfo);
                info->samplingRate = gst_discoverer_audio_info_get_sample_rate(ainfo);
                info->containsAudio = TRUE;
                gst_discoverer_stream_info_list_free(alist);
            }
            gst_object_unref(dis_info);
        }
        g_clear_error(&err);
        gst_object_unref(discoverer);
    }
    g_clear_error(&err);
    g_free(uri);

    if (ctx->initParams.callback)
        ctx->initParams.callback(info, ctx->uData);

    g_free(info->filename);
    g_free(info);
    return NULL;
}

static void on_encode_complete(NvDsSRContext *ctx)
{
    NvDsSRContextPriv *priv = ctx->privData;
    gchar *file = NULL;
    NvDsSRRecordingInfo *info;

    g_mutex_lock(&ctx->flowLock);
    if (ctx->resetDone || priv->completing) {
        g_mutex_unlock(&ctx->flowLock);
        return;
    }
    priv->completing = TRUE;
    g_mutex_unlock(&ctx->flowLock);

    g_object_get(G_OBJECT(ctx->filesink), "location", &file, NULL);
    info = g_new0(NvDsSRRecordingInfo, 1);
    info->ctx = ctx;
    info->filename = file;
    if (priv->user_callback_thread)
        g_thread_unref(priv->user_callback_thread);
    priv->user_callback_thread = g_thread_new("nvdssr-cb", run_user_callback, info);
    /* A finite upstream stream may end while recording is active. The
     * encode-bin EOS finalizes the file, but the parent pipeline still needs
     * an EOS message from this recording sink to finish its own aggregation. */
    if (g_atomic_int_get(&priv->stream_eos))
        gst_element_post_message(ctx->recordbin, gst_message_new_eos(GST_OBJECT(ctx->recordbin)));
    if (ctx->resetThread)
        g_thread_unref(ctx->resetThread);
    ctx->resetThread = g_thread_new("nvdssr-reset", reset_encode_bin, ctx);
}

static GstPadProbeReturn queue_src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer u_data)
{
    NvDsSRContext *ctx = u_data;
    NvDsSRContextPriv *priv = ctx->privData;
    GstBuffer *buf;

    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (ev && GST_EVENT_TYPE(ev) == GST_EVENT_SEGMENT) {
            g_mutex_lock(&ctx->flowLock);
            gst_event_copy_segment(ev, &priv->video_segment);
            g_mutex_unlock(&ctx->flowLock);
        }
        /* Forward stream EOS even when recording is off. Dropping it here
         * leaves the parent pipeline waiting forever for this sink bin. */
        if (ev && GST_EVENT_TYPE(ev) == GST_EVENT_EOS)
            g_atomic_int_set(&priv->stream_eos, TRUE);
        return GST_PAD_PROBE_OK;
    }
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    if (priv->video_replaying)
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    g_mutex_lock(&ctx->flowLock);
    priv->video_seen++;
    if (!GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT))
        priv->video_non_delta++;
    if (GST_BUFFER_PTS(buf) == GST_CLOCK_TIME_NONE) {
        GST_BUFFER_PTS(buf) = priv->last_pts + GST_USECOND;
        priv->have_invalid_pts = TRUE;
    }
    priv->last_pts = GST_BUFFER_PTS(buf);
    if (ctx->recordOn && !g_queue_is_empty(&priv->video_replay)) {
        GQueue replay = priv->video_replay;
        g_queue_init(&priv->video_replay);
        g_mutex_unlock(&ctx->flowLock);
        replay_push(pad, &replay, &priv->video_replaying);
        g_mutex_lock(&ctx->flowLock);
    }
    cache_add(&priv->video_cache, buf, &priv->video_segment,
              ctx->initParams.cacheSize * GST_SECOND);
    /* Drop until recording is on and it has reached a key frame. */
    if (ctx->recordOn && !ctx->gotKeyFrame &&
        !GST_BUFFER_FLAG_IS_SET(buf, GST_BUFFER_FLAG_DELTA_UNIT))
        ctx->gotKeyFrame = TRUE;
    if (ctx->recordOn && ctx->gotKeyFrame) {
        priv->video_recorded++;
        g_mutex_unlock(&ctx->flowLock);
        return GST_PAD_PROBE_OK;
    }
    g_mutex_unlock(&ctx->flowLock);
    return GST_PAD_PROBE_DROP;
}

static GstPadProbeReturn audio_queue_src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer u_data)
{
    NvDsSRContext *ctx = u_data;
    NvDsSRContextPriv *priv = ctx->privData;
    GstBuffer *buf;
    gboolean pass;

    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (ev && GST_EVENT_TYPE(ev) == GST_EVENT_SEGMENT) {
            g_mutex_lock(&ctx->flowLock);
            gst_event_copy_segment(ev, &priv->audio_segment);
            g_mutex_unlock(&ctx->flowLock);
        }
        /* Forward stream EOS even when recording is off. Dropping it here
         * leaves the parent pipeline waiting forever for this sink bin. */
        return GST_PAD_PROBE_OK;
    }
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    if (priv->audio_replaying)
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    g_mutex_lock(&ctx->flowLock);
    if (GST_BUFFER_PTS(buf) == GST_CLOCK_TIME_NONE) {
        GST_BUFFER_PTS(buf) = priv->last_pts_audio + GST_USECOND;
        priv->have_invalid_pts = TRUE;
    }
    priv->last_pts_audio = GST_BUFFER_PTS(buf);
    if (ctx->recordOn && !g_queue_is_empty(&priv->audio_replay)) {
        GQueue replay = priv->audio_replay;
        g_queue_init(&priv->audio_replay);
        g_mutex_unlock(&ctx->flowLock);
        replay_push(pad, &replay, &priv->audio_replaying);
        g_mutex_lock(&ctx->flowLock);
    }
    cache_add(&priv->audio_cache, buf, &priv->audio_segment,
              ctx->initParams.cacheSize * GST_SECOND);
    /* With video, audio starts with the clip's first video key frame. */
    pass = ctx->recordOn && (!priv->have_video || ctx->gotKeyFrame);
    g_mutex_unlock(&ctx->flowLock);
    return pass ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
}

static gboolean create_encode_bin(NvDsSRContext *ctx)
{
    static int instance_id = 0;
    gchar elem_name[64];
    GstPad *sink_pad;
    GstElement *muxer, *enc_que, *enc_audio_que, *filesink, *encodebin;
    NvDsSRContextPriv *priv = ctx->privData;

    g_snprintf(elem_name, sizeof(elem_name), "mux_elem%d", instance_id);
    muxer = gst_nvdssr_make_muxer(ctx->initParams.containerType, elem_name);
    if (!muxer)
        return FALSE;

    g_snprintf(elem_name, sizeof(elem_name), "enc_que%d", instance_id);
    enc_que = gst_element_factory_make("queue", elem_name);
    g_snprintf(elem_name, sizeof(elem_name), "enc_audio_que%d", instance_id);
    enc_audio_que = gst_element_factory_make("queue", elem_name);
    g_snprintf(elem_name, sizeof(elem_name), "src_filesink%d", instance_id);
    filesink = gst_element_factory_make("filesink", elem_name);
    g_snprintf(elem_name, sizeof(elem_name), "enc_bin%d", instance_id);
    encodebin = gst_bin_new(elem_name);
    if (!enc_que || !enc_audio_que || !filesink || !encodebin)
        return FALSE;

    g_object_set(G_OBJECT(enc_que), "max-size-bytes", 0, "max-size-time", 0, "max-size-buffers", 0,
                 NULL);
    g_object_set(G_OBJECT(enc_audio_que), "max-size-bytes", 0, "max-size-time", 0,
                 "max-size-buffers", 0, NULL);
    g_object_set(G_OBJECT(filesink), "location", "/dev/null", "async", FALSE, "sync", FALSE, NULL);

    gst_bin_add_many(GST_BIN(encodebin), enc_que, enc_audio_que, muxer, filesink, NULL);

    sink_pad = gst_element_get_static_pad(enc_que, "sink");
    gst_element_add_pad(encodebin, gst_ghost_pad_new("sink", sink_pad));
    gst_object_unref(sink_pad);
    sink_pad = gst_element_get_static_pad(enc_audio_que, "sink");
    gst_element_add_pad(encodebin, gst_ghost_pad_new("asink", sink_pad));
    gst_object_unref(sink_pad);

    if (!gst_element_link(muxer, filesink)) {
        GST_ERROR("failed to link muxer and filesink");
        return FALSE;
    }

    g_object_set(encodebin, "message-forward", TRUE, NULL);
    ctx->encodebin = encodebin;
    ctx->filesink = filesink;
    priv->enc_que = enc_que;
    priv->enc_audio_que = enc_audio_que;
    priv->muxer = muxer;
    instance_id++;
    return TRUE;
}

static GstPadLinkReturn ghost_pad_linked(GstPad *pad, GstObject *parent, GstPad *peer)
{
    NvDsSRContext *ctx = g_object_get_data(G_OBJECT(pad), "nvdssr-context");
    NvDsSRContextPriv *priv;
    GstPad *sink_pad, *src_pad;
    gboolean is_audio;
    (void)parent;
    (void)peer;

    if (!ctx)
        return GST_PAD_LINK_REFUSED;
    priv = ctx->privData;
    is_audio = !g_strcmp0(GST_PAD_NAME(pad), "asink");
    src_pad = gst_element_get_static_pad(is_audio ? priv->enc_audio_que : priv->enc_que, "src");
    /* Linked again after an unlink: the queue still feeds its muxer pad. */
    if (src_pad && gst_pad_is_linked(src_pad)) {
        gst_object_unref(src_pad);
        return GST_PAD_LINK_OK;
    }
    if (is_audio) {
        priv->have_audio = TRUE;
        sink_pad = gst_element_request_pad_simple(priv->muxer, "audio_%u");
    }
    else {
        priv->have_video = TRUE;
        sink_pad = gst_element_request_pad_simple(priv->muxer, "video_%u");
    }
    GST_INFO_OBJECT(ctx->recordbin, "ghost %s linked audio=%d muxer=%s", GST_PAD_NAME(pad),
                    is_audio, GST_ELEMENT_NAME(priv->muxer));
    if (!sink_pad || !src_pad || gst_pad_link(src_pad, sink_pad) != GST_PAD_LINK_OK) {
        if (sink_pad)
            gst_object_unref(sink_pad);
        if (src_pad)
            gst_object_unref(src_pad);
        return GST_PAD_LINK_REFUSED;
    }
    gst_object_unref(sink_pad);
    gst_object_unref(src_pad);
    return GST_PAD_LINK_OK;
}

static GstElement *create_cache_queue(NvDsSRContext *ctx, int instance_id, gboolean is_audio)
{
    GstElement *queue;
    gchar elem_name[64];
    GstPad *src_pad, *sink_pad, *ghost;
    NvDsSRContextPriv *priv = ctx->privData;
    guint64 cache_ns = ctx->initParams.cacheSize * GST_SECOND;

    g_snprintf(elem_name, sizeof(elem_name), is_audio ? "audio_cache_que%d" : "cache_que%d",
               instance_id);
    queue = gst_element_factory_make("queue", elem_name);
    if (!queue)
        return NULL;
    /* min-threshold-time deadlocks CAPS/ALLOCATION on GStreamer queue (see
     * GNOME#762875). Cache lives in a GQueue; this queue only bounds latency. */
    g_object_set(G_OBJECT(queue), "max-size-buffers", 0, "max-size-bytes", 0, "min-threshold-time",
                 (guint64)0, "max-size-time", cache_ns + 5 * GST_SECOND, "leaky", 2, "silent", TRUE,
                 NULL);
    src_pad = gst_element_get_static_pad(queue, "src");
    if (is_audio)
        priv->audio_probe_id = gst_pad_add_probe(
            src_pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
            audio_queue_src_probe, ctx, NULL);
    else
        priv->video_probe_id = gst_pad_add_probe(
            src_pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
            queue_src_probe, ctx, NULL);
    gst_object_unref(src_pad);

    gst_bin_add(GST_BIN(ctx->recordbin), queue);
    sink_pad = gst_element_get_static_pad(queue, "sink");
    ghost = gst_ghost_pad_new(is_audio ? "asink" : "sink", sink_pad);
    g_object_set_data(G_OBJECT(ghost), "nvdssr-context", ctx);
    gst_pad_set_link_function(ghost, ghost_pad_linked);
    gst_element_add_pad(ctx->recordbin, ghost);
    gst_object_unref(sink_pad);
    return queue;
}

static gboolean default_stop_cb(gpointer u_data)
{
    NvDsSRContext *ctx = u_data;
    NvDsSRContextPriv *priv;
    gboolean record_on;

    g_return_val_if_fail(ctx, FALSE);
    priv = ctx->privData;
    g_mutex_lock(&ctx->flowLock);
    record_on = ctx->recordOn;
    priv->timeout_src_id = 0;
    g_mutex_unlock(&ctx->flowLock);
    if (record_on)
        NvDsSRStop(ctx, 0);
    return FALSE;
}

static void free_ctx(NvDsSRContext *ctx)
{
    if (!ctx)
        return;
    g_free(ctx->initParams.fileNamePrefix);
    g_free(ctx->initParams.dirpath);
    g_free(ctx->privData);
    g_free(ctx);
}

NvDsSRStatus NvDsSRCreate(NvDsSRContext **pctx, NvDsSRInitParams *params)
{
    static int instance_id = 0;
    static GMutex pb_lock;
    NvDsSRContext *ctx;
    NvDsSRContextPriv *priv;
    GstElement *tee;
    GstPad *src_pad, *sink_pad;
    gchar elem_name[64];

    g_return_val_if_fail(pctx != NULL, NVDSSR_STATUS_INVALID_VAL);
    g_return_val_if_fail(params != NULL, NVDSSR_STATUS_INVALID_VAL);
    ensure_debug();

    g_mutex_lock(&pb_lock);
    gst_pb_utils_init();
    g_mutex_unlock(&pb_lock);

    ctx = g_new0(NvDsSRContext, 1);
    priv = g_new0(NvDsSRContextPriv, 1);
    ctx->privData = priv;
    ctx->resetDone = TRUE;
    ctx->initParams = *params;
    ctx->initParams.fileNamePrefix =
        g_strdup(params->fileNamePrefix ? params->fileNamePrefix : "Smart_Record");
    ctx->initParams.dirpath = params->dirpath ? g_strdup(params->dirpath) : NULL;
    if (!params->defaultDuration)
        ctx->initParams.defaultDuration = NVDSSR_DEFAULT_RECORD_DURATION;
    if (!params->cacheSize)
        ctx->initParams.cacheSize = NVDSSR_DEFAULT_CACHE_DURATION;

    g_snprintf(elem_name, sizeof(elem_name), "record_bin%d", instance_id);
    ctx->recordbin = g_object_new(GST_TYPE_NVDS_SR_BIN, "name", elem_name, NULL);
    if (!ctx->recordbin) {
        free_ctx(ctx);
        return NVDSSR_STATUS_ERROR;
    }
    GST_NVDS_SR_BIN(ctx->recordbin)->ctx = ctx;
    gst_object_ref_sink(ctx->recordbin);

    ctx->recordQue = create_cache_queue(ctx, instance_id, FALSE);
    if (!ctx->recordQue)
        goto error;

    g_snprintf(elem_name, sizeof(elem_name), "recordbin_tee%d", instance_id);
    tee = gst_element_factory_make("tee", elem_name);
    if (!tee)
        goto error;
    gst_bin_add(GST_BIN(ctx->recordbin), tee);
    if (!gst_element_link(ctx->recordQue, tee))
        goto error;
    if (!create_encode_bin(ctx))
        goto error;
    gst_bin_add(GST_BIN(ctx->recordbin), ctx->encodebin);

    src_pad = gst_element_request_pad_simple(tee, "src_%u");
    sink_pad = gst_element_get_static_pad(ctx->encodebin, "sink");
    if (!src_pad || !sink_pad || gst_pad_link(src_pad, sink_pad) != GST_PAD_LINK_OK) {
        if (src_pad)
            gst_object_unref(src_pad);
        if (sink_pad)
            gst_object_unref(sink_pad);
        goto error;
    }
    gst_object_unref(src_pad);
    gst_object_unref(sink_pad);

    priv->record_audio_que = create_cache_queue(ctx, instance_id, TRUE);
    if (!priv->record_audio_que)
        goto error;
    g_snprintf(elem_name, sizeof(elem_name), "recordbin_audio_tee%d", instance_id);
    tee = gst_element_factory_make("tee", elem_name);
    if (!tee)
        goto error;
    gst_bin_add(GST_BIN(ctx->recordbin), tee);
    if (!gst_element_link(priv->record_audio_que, tee))
        goto error;
    src_pad = gst_element_request_pad_simple(tee, "src_%u");
    sink_pad = gst_element_get_static_pad(ctx->encodebin, "asink");
    if (!src_pad || !sink_pad || gst_pad_link(src_pad, sink_pad) != GST_PAD_LINK_OK) {
        if (src_pad)
            gst_object_unref(src_pad);
        if (sink_pad)
            gst_object_unref(sink_pad);
        goto error;
    }
    gst_object_unref(src_pad);
    gst_object_unref(sink_pad);

    g_mutex_init(&ctx->flowLock);
    g_cond_init(&priv->reset_cond);
    g_queue_init(&priv->video_cache);
    g_queue_init(&priv->audio_cache);
    g_queue_init(&priv->video_replay);
    g_queue_init(&priv->audio_replay);
    gst_segment_init(&priv->video_segment, GST_FORMAT_TIME);
    gst_segment_init(&priv->audio_segment, GST_FORMAT_TIME);
    *pctx = ctx;
    instance_id++;
    return NVDSSR_STATUS_OK;

error:
    if (ctx->recordbin)
        gst_object_unref(ctx->recordbin);
    free_ctx(ctx);
    return NVDSSR_STATUS_ERROR;
}

NvDsSRStatus NvDsSRStart(NvDsSRContext *ctx, NvDsSRSessionId *sessionId, guint startTime,
                         guint duration, gpointer userData)
{
    NvDsSRContextPriv *priv;
    guint timeout;
    GstClockTime window, video_from;

    g_return_val_if_fail(ctx != NULL, NVDSSR_STATUS_INVALID_VAL);
    g_return_val_if_fail(sessionId != NULL, NVDSSR_STATUS_INVALID_VAL);
    priv = ctx->privData;

    g_mutex_lock(&ctx->flowLock);
    if (ctx->recordOn || !ctx->resetDone) {
        g_mutex_unlock(&ctx->flowLock);
        return NVDSSR_STATUS_INVALID_OP;
    }
    priv->have_invalid_pts = FALSE;
    ctx->resetDone = FALSE;
    ctx->uData = userData;
    /* Upstream: 0 still drops the cache down to 1 s ("non-zero to trigger"). */
    if (!startTime)
        startTime = 1;
    g_mutex_unlock(&ctx->flowLock);
    set_new_file_name(ctx);
    g_mutex_lock(&ctx->flowLock);
    /*
     * Snapshot and recordOn under one lock, so no buffer falls between the
     * history and the live stream. History is whatever the cache holds: at
     * most cacheSize seconds.
     */
    window = (GstClockTime)MIN(startTime, ctx->initParams.cacheSize) * GST_SECOND;
    replay_clear(&priv->video_replay);
    replay_clear(&priv->audio_replay);
    video_from = cache_snapshot(&priv->video_cache, &priv->video_replay,
                                cache_window_start(&priv->video_cache, window), TRUE);
    ctx->gotKeyFrame = GST_CLOCK_TIME_IS_VALID(video_from);
    GST_INFO_OBJECT(ctx->recordbin,
                    "start cache=%u replay=%u keyframe=%d seen=%" G_GUINT64_FORMAT
                    " non-delta=%" G_GUINT64_FORMAT,
                    g_queue_get_length(&priv->video_cache), g_queue_get_length(&priv->video_replay),
                    ctx->gotKeyFrame, priv->video_seen, priv->video_non_delta);
    if (ctx->gotKeyFrame)
        cache_snapshot(&priv->audio_cache, &priv->audio_replay, video_from, FALSE);
    else if (!priv->have_video)
        cache_snapshot(&priv->audio_cache, &priv->audio_replay,
                       cache_window_start(&priv->audio_cache, window), FALSE);
    ctx->recordOn = TRUE;
    if (duration && duration < NVDSSR_MAX_RECORD_DURATION)
        timeout = duration * 1000;
    else
        timeout = ctx->initParams.defaultDuration * 1000;
    priv->timeout_src_id = g_timeout_add(timeout, default_stop_cb, ctx);
    *sessionId = 0;
    priv->session_id = 0;
    g_mutex_unlock(&ctx->flowLock);
    return NVDSSR_STATUS_OK;
}

NvDsSRStatus NvDsSRStop(NvDsSRContext *ctx, NvDsSRSessionId sessionId)
{
    NvDsSRContextPriv *priv;
    GstPad *pad;
    (void)sessionId;

    g_return_val_if_fail(ctx != NULL, NVDSSR_STATUS_INVALID_VAL);
    priv = ctx->privData;

    g_mutex_lock(&ctx->flowLock);
    if (!ctx->recordOn) {
        g_mutex_unlock(&ctx->flowLock);
        return NVDSSR_STATUS_INVALID_OP;
    }
    GST_INFO_OBJECT(ctx->recordbin,
                    "stop cache=%u keyframe=%d seen=%" G_GUINT64_FORMAT
                    " non-delta=%" G_GUINT64_FORMAT " recorded=%" G_GUINT64_FORMAT,
                    g_queue_get_length(&priv->video_cache), ctx->gotKeyFrame, priv->video_seen,
                    priv->video_non_delta, priv->video_recorded);
    g_object_set(G_OBJECT(ctx->recordQue), "max-size-time",
                 (ctx->initParams.cacheSize + 5) * GST_SECOND, NULL);
    g_object_set(G_OBJECT(priv->record_audio_que), "max-size-time",
                 (ctx->initParams.cacheSize + 5) * GST_SECOND, NULL);
    ctx->gotKeyFrame = FALSE;
    ctx->recordOn = FALSE;
    replay_clear(&priv->video_replay);
    replay_clear(&priv->audio_replay);
    if (priv->timeout_src_id) {
        g_source_remove(priv->timeout_src_id);
        priv->timeout_src_id = 0;
    }
    g_mutex_unlock(&ctx->flowLock);

    if (priv->have_video) {
        pad = gst_element_get_static_pad(ctx->encodebin, "sink");
        if (pad) {
            gst_pad_send_event(pad, gst_event_new_eos());
            gst_object_unref(pad);
        }
    }
    if (priv->have_audio) {
        pad = gst_element_get_static_pad(ctx->encodebin, "asink");
        if (pad) {
            gst_pad_send_event(pad, gst_event_new_eos());
            gst_object_unref(pad);
        }
    }
    return NVDSSR_STATUS_OK;
}

NvDsSRStatus NvDsSRDestroy(NvDsSRContext *ctx)
{
    NvDsSRContextPriv *priv;
    gboolean record_on, is_playing;
    GstPad *vsrc = NULL, *asrc = NULL;

    g_return_val_if_fail(ctx != NULL, NVDSSR_STATUS_INVALID_VAL);
    priv = ctx->privData;

    g_mutex_lock(&ctx->flowLock);
    record_on = ctx->recordOn;
    is_playing = ctx->isPlaying;
    g_mutex_unlock(&ctx->flowLock);

    if (ctx->recordQue) {
        vsrc = gst_element_get_static_pad(ctx->recordQue, "src");
        if (vsrc && priv->video_probe_id) {
            gst_pad_remove_probe(vsrc, priv->video_probe_id);
            priv->video_probe_id = 0;
        }
    }
    if (priv->record_audio_que) {
        asrc = gst_element_get_static_pad(priv->record_audio_que, "src");
        if (asrc && priv->audio_probe_id) {
            gst_pad_remove_probe(asrc, priv->audio_probe_id);
            priv->audio_probe_id = 0;
        }
    }
    if (vsrc)
        gst_object_unref(vsrc);
    if (asrc)
        gst_object_unref(asrc);

    if (record_on && is_playing) {
        NvDsSRStop(ctx, 0);
        g_mutex_lock(&ctx->flowLock);
        while (!ctx->resetDone)
            g_cond_wait(&priv->reset_cond, &ctx->flowLock);
        g_mutex_unlock(&ctx->flowLock);
    }
    if (priv->timeout_src_id) {
        g_source_remove(priv->timeout_src_id);
        priv->timeout_src_id = 0;
    }
    if (ctx->resetThread) {
        g_thread_join(ctx->resetThread);
        ctx->resetThread = NULL;
    }
    if (priv->user_callback_thread) {
        g_thread_join(priv->user_callback_thread);
        priv->user_callback_thread = NULL;
    }

    cache_clear(&priv->video_cache);
    cache_clear(&priv->audio_cache);
    replay_clear(&priv->video_replay);
    replay_clear(&priv->audio_replay);
    GST_NVDS_SR_BIN(ctx->recordbin)->ctx = NULL;
    gst_element_set_state(ctx->recordbin, GST_STATE_NULL);
    gst_object_unref(ctx->recordbin);
    g_mutex_clear(&ctx->flowLock);
    g_cond_clear(&priv->reset_cond);
    free_ctx(ctx);
    return NVDSSR_STATUS_OK;
}
