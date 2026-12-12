/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvstreammux — contract-faithful v1. Property names/defaults copied from
 * gst-nvmultistream2/gstnvstreammux.cpp g_param_spec_* installs. Batching:
 * emit when batch-size buffers have arrived OR batched-push-timeout µs after
 * the first buffer of a batch. HIP compose into CUDA_DEVICE; host blit fallback.
 * config-file-path is parsed (MuxConfigParser). The file's batch-size wins over
 * the property (re-applied at READY->PAUSED, as configure_module does), and
 * its batching keys select each video batch: max-same-source-frames /
 * max-num-frames-per-batch cap frames per source, algorithm-type + priority
 * order the sources (BatchPolicy::form_batch), and adaptive-batching sizes the
 * batch to the sources still producing. No file and one producer: v1 FIFO.
 * No file and two or more pads that have delivered a buffer: the batch is
 * collected round-robin over those pads in sink-index order (DS: "The muxer
 * uses a round-robin algorithm to collect frames from the sources"), at
 * most ceil(batch-size / video sink pads not at EOS) frames from each. It
 * leaves when that collects batch-size frames or batched-push-timeout
 * expires, as in DS.
 * sync-inputs holds early and drops late frames by running time vs the clock
 * (NvTimeSync); EOS leaves from the batching thread after a final flush, and
 * batch PTS follows the mux timeline (see PORTING-NOTES).
 * Audio (fork gstnvstreammux_audio.cpp): sink_%u also takes audio/x-raw
 * S16LE/F32LE interleaved (raw or NVMM, like the NVIDIA template); the first
 * audio caps flip the mux to audio (audio XOR video on sink_%u) and src emits
 * audio/x-raw(memory:NVMM) NvBufAudio batches with an NvDsBatchMeta of
 * NvDsAudioFrameMeta. NVMM audio input (another mux's batch) is re-batched
 * entry-wise. Extension: sink_audio_%u batches independently onto always-pad
 * src_audio so one element can carry video and audio.
 * mainstream patch (patches/batched-push-timeout.patch): accept -1 as infinite batched push timeout.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvstreammux.h"
#include "gstnvstreamdemux.h"
#include "mux_audio_meta.h"
#include "mux_blit.h"
#include "mux_config.h"
#include "mux_hip.h"

#include "gstnvdsmeta.h"
#include <gst/video/gstvideopool.h>
#include "gst-nvevent.h"
#include "nvbufaudio.h"
#include "nvbufsurface.h"

#include <stdio.h>
#include <string.h>

#define MAX_NVBUFFERS 1024
#define MAX_SURFACES 8
#define DEFAULT_NUM_SURFACES 1
#define DEFAULT_ATTACH_SYS_TIME_STAMP TRUE
#define DEFAULT_NO_PIPELINE_EOS FALSE
#define DEFAULT_FRAME_DURATION GST_CLOCK_TIME_NONE
#define DEFAULT_BATCH_SIZE 0
#define DEFAULT_BATCHED_PUSH_TIMEOUT 33000
#define DEFAULT_WIDTH 1280
#define DEFAULT_HEIGHT 720
#define DEFAULT_LIVE_SOURCE FALSE
#define DEFAULT_ENABLE_PADDING FALSE
#define DEFAULT_GPU_ID 0
#define DEFAULT_NVBUF_MEMORY_TYPE 0
#define DEFAULT_BUFFER_POOL_SIZE 4
#define DEFAULT_COMPUTE_HW 0
#define DEFAULT_INTERPOLATION_METHOD 6

#define FORMATS "NV12, RGBA, I420"

#define AUDIO_NVMM_CAPS                                                                            \
    "audio/x-raw(memory:NVMM), format = (string) { S16LE, F32LE }, "                               \
    "layout = (string) interleaved, rate = (int) [ 1, MAX ], channels = (int) [ 1, MAX ]"
#define AUDIO_CAPS                                                                                 \
    "audio/x-raw, format = (string) { S16LE, F32LE }, "                                            \
    "layout = (string) interleaved, rate = (int) [ 1, MAX ], channels = (int) [ 1, MAX "           \
    "]; " AUDIO_NVMM_CAPS

GST_DEBUG_CATEGORY_STATIC(gst_nvstreammux_debug);
#define GST_CAT_DEFAULT gst_nvstreammux_debug

enum {
    PROP_0,
    PROP_BATCH_SIZE,
    PROP_BATCHED_PUSH_TIMEOUT,
    PROP_NUM_SURFACES_PER_FRAME,
    PROP_CONFIG_FILE_PATH,
    PROP_ATTACH_SYS_TIME_STAMP,
    PROP_MAX_LATENCY,
    PROP_SYNC_INPUTS,
    PROP_FRAME_NUM_RESET_ON_EOS,
    PROP_FRAME_NUM_RESET_ON_STREAM_RESET,
    PROP_FRAME_DURATION,
    PROP_NO_PIPELINE_EOS,
    PROP_WIDTH,
    PROP_HEIGHT,
    PROP_LIVE_SOURCE,
    PROP_ENABLE_PADDING,
    PROP_GPU_ID,
    PROP_NVBUF_MEMORY_TYPE,
    PROP_BUFFER_POOL_SIZE,
    PROP_COMPUTE_HW,
    PROP_INTERPOLATION_METHOD
};

typedef struct {
    GstPad *pad;
    guint index;
    gboolean is_audio;
    gboolean aux; /* sink_audio_%u -> src_audio */
    gboolean anvmm;
    GstVideoInfo info;
    gboolean have_info;
    NvBufAudioFormat aformat;
    NvBufAudioLayout alayout;
    gint rate;
    gint channels;
    guint bpf;
    gboolean have_ainfo;
    gint frame_num;
    gboolean eos;
    gboolean stream_eos_sent; /* per-pad event follows its last queued/in-flight frame */
    gboolean had_buffer;      /* fork SinkPad left SOURCE_STATE_IDLE */
    gboolean announced;       /* PAD_ADDED emitted before the first batched buffer */
    GstSegment segment;       /* for sync-inputs running time (NvTimeSync::SetSegment) */
    gboolean have_segment;
    guint max_queued;            /* SinkPad max_buffer_count: grows to the batch size */
    gboolean released;           /* release_pad in progress: a blocked chain must leave */
    guint inflight;              /* frames of this pad in a batch being composed/pushed */
    GstEventType deferred_event; /* EOS or deletion after its final in-flight batch */
    gint ref;                    /* the pad plus each queued item and in-flight batch */
} GstNvMuxPad;

typedef struct {
    GstBuffer *buf;
    GstNvMuxPad *mpad;
    guint slots;     /* batch entries: 1, or numFilled of an NVMM audio batch */
    GstClockTime rt; /* running time of the PTS in the pad segment */
    guint64 ntp;     /* system time at arrival (attach-sys-ts), 0 otherwise */
    gboolean held;   /* sync-inputs: early (or queued behind an early frame) */
} GstNvMuxItem;

struct _GstNvStreamMux {
    GstElement parent;
    GstPad *srcpad;
    GstPad *src_audio;
    GMutex lock;
    GCond cond;
    GThread *loop_thread;
    GQueue *pending;
    GQueue *pending_audio;
    GList *deferred_events; /* release events serialized by mux_loop */
    GList *sinks;
    gboolean stop;
    gboolean flushing;
    gboolean sent_stream_start;
    gboolean sent_caps;
    gboolean sent_segment;
    gboolean sent_audio_stream_start;
    gboolean sent_audio_caps;
    gboolean sent_audio_segment;
    gboolean all_eos_sent;
    gboolean eos_requested; /* every sink pad is at EOS: flush, then EOS from mux_loop */
    gboolean loop_alive;
    /* Fatal flow that stopped mux_loop; chains return it instead of queuing
     * frames nobody will drain. Guarded by lock. */
    GstFlowReturn flow;
    gboolean error_posted; /* mux_loop only: this failure is already on the bus */
    gboolean main_audio; /* sink_%u carry audio: src emits NvBufAudio */
    guint batch_size;
    gint timeout_usec;
    guint num_surfaces_per_frame;
    gchar *config_file_path;
    gboolean attach_sys_ts;
    guint64 max_latency;
    gboolean sync_inputs;
    gboolean frame_num_reset_on_eos;
    gboolean frame_num_reset_on_stream_reset;
    GstClockTime frame_duration;
    gboolean no_pipeline_eos;
    guint width;
    guint height;
    gboolean width_set;  /* property write, distinct from the 1280 default */
    gboolean height_set; /* property write, distinct from the 720 default */
    gboolean live_source;
    gboolean enable_padding;
    guint gpu_id;
    guint nvbuf_memory_type;
    guint buffer_pool_size;
    guint compute_hw;
    guint interpolation_method;
    GstBufferPool *video_pool;
    GstVideoFormat video_pool_format;
    guint video_pool_width;
    guint video_pool_height;
    guint prop_batch_size;
    gboolean config_pending;
    gboolean policy_active;
    GstNvMuxParsedConfig cfg;
    guint rr_last_source;
    gboolean rr_have_last;
    guint balanced_last_source;
    gboolean balanced_have_last;
    GstVideoInfo out_info;
    gint64 first_us;
    gint64 first_audio_us;
    /* Video batch PTS timeline (fork NvStreamMux::push_batch cur_frame_pts,
     * gstnvstreammux.cpp chain pts_offset, GstBatchBufferWrapper::push). */
    gboolean got_first_buffer;
    GstClockTime pts_offset;
    GstClockTime cur_frame_pts;
    GstClockTime prev_out_pts;
    guint meta_max; /* max_frames_in_batch of the next video batch */
    /* sync-inputs: upstream latency = max-latency + live peer min latency +
     * min_fps_dur (gst_nvstreammux_get_latency_unlocked); queried once. */
    gboolean has_peer_latency;
    gboolean peer_latency_live;
    GstClockTime peer_latency_min;
    gint64 sync_wake_us; /* monotonic time the earliest held frame is due */
};

static GType mux_interpolation_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Nearest", "nearest"},
                                        {1, "Bilinear", "bilinear"},
                                        {2, "Algo-1 (GPU cubic)", "algo1"},
                                        {3, "Algo-2 (GPU area)", "algo2"},
                                        {4, "Algo-3 (GPU Lanczos)", "algo3"},
                                        {5, "Algo-4 (GPU ignored)", "algo4"},
                                        {6, "Default (GPU nearest)", "default"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType type = g_enum_register_static("GstNvStreamMuxInterpolationMethod", values);
        g_once_init_leave(&id, type);
    }
    return (GType)id;
}

static GType mux_compute_hw_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Default (HIP on AMD)", "default"},
                                        {1, "GPU", "gpu"},
                                        {2, "VIC (mapped to HIP/host)", "vic"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType type = g_enum_register_static("GstNvStreamMuxComputeHW", values);
        g_once_init_leave(&id, type);
    }
    return (GType)id;
}

/* Number of sink_%u pads that still count for adaptive batching: every pad
 * except those at EOS with nothing queued (fork get_batch_size: inputs minus
 * num_sources_eos, a source counting as EOS once its queue is drained).
 * Called with mux->lock held. */
static guint adaptive_sources(GstNvStreamMux *mux)
{
    guint n = 0;
    for (GList *l = mux->sinks; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        gboolean queued = FALSE;
        if (p->aux)
            continue;
        if (p->eos)
            for (GList *q = mux->pending->head; q && !queued; q = q->next)
                queued = ((GstNvMuxItem *)q->data)->mpad == p;
        if (!p->eos || queued)
            n++;
    }
    return n;
}

static guint main_sink_count(GstNvStreamMux *mux)
{
    guint n = 0;
    for (GList *l = mux->sinks; l; l = l->next)
        if (!((GstNvMuxPad *)l->data)->aux)
            n++;
    return n;
}

static gboolean adaptive_active(GstNvStreamMux *mux)
{
    return mux->policy_active && mux->cfg.adaptive_batching;
}

/* BatchPolicy::get_batch_size: frames per batch on src. With
 * adaptive-batching (config file; MuxConfigParser default on) it is the
 * number of sources still producing, otherwise batch-size. Without a config
 * file batching stays v1 FIFO on batch-size. num-surfaces-per-frame is not
 * applied: every input buffer is one batch entry here. */
static guint video_batch_size(GstNvStreamMux *mux)
{
    if (adaptive_active(mux)) {
        guint n = adaptive_sources(mux);
        return n ? n : 1;
    }
    return mux->batch_size;
}

/* BatchPolicy::get_config_batch_size: max(batch-size, sources) with
 * adaptive-batching; the batch-size property and max_frames_in_batch. */
static guint config_batch_size(GstNvStreamMux *mux)
{
    if (adaptive_active(mux))
        return MAX(mux->batch_size, main_sink_count(mux));
    return mux->batch_size;
}

/* gstnvstreammux.cpp configure_module: parse with the plugin batch-size as
 * preset (file batch-size wins, else the property). A missing or unparsable
 * file drops back to v1 FIFO batching. */
static gboolean apply_config_file(GstNvStreamMux *mux)
{
    GstNvMuxParsedConfig p;
    gboolean ok = FALSE;
    memset(&p, 0, sizeof(p));
    if (mux->config_file_path && mux->config_file_path[0])
        ok = gst_nv_mux_config_parse(mux->config_file_path, mux->prop_batch_size, &p);
    if (!ok && mux->config_file_path && mux->config_file_path[0])
        GST_WARNING_OBJECT(mux, "cannot parse config-file-path %s", mux->config_file_path);
    g_mutex_lock(&mux->lock);
    gst_nv_mux_config_clear(&mux->cfg);
    mux->policy_active = ok;
    mux->rr_have_last = FALSE;
    mux->balanced_have_last = FALSE;
    if (ok) {
        mux->cfg = p;
        mux->batch_size = p.batch_size;
    }
    else {
        mux->batch_size = mux->prop_batch_size;
    }
    g_cond_broadcast(&mux->cond);
    g_mutex_unlock(&mux->lock);
    return ok;
}

/* nvstreammux_batch.cpp update_with_source: allowed repeats of a source are
 * min(max-same-source-frames, max(batch size, max-num-frames-per-batch)),
 * the per-source key defaulting to 1 (MuxConfigParser.h). The public docs
 * describe min(max-same-source-frames, max-num-frames-per-batch); the Apache
 * code is followed. 0 is raised to 1 so a source cannot stall the mux. */
static guint policy_source_cap(GstNvStreamMux *mux, guint source_id)
{
    const GstNvMuxSourceConfig *s = gst_nv_mux_config_get_source(&mux->cfg, source_id);
    guint per = s ? s->max_num_frames_per_batch : 1;
    guint cap = MIN(mux->cfg.max_same_source_frames, MAX(video_batch_size(mux), per));
    return cap ? cap : 1;
}

static guint policy_source_priority(GstNvStreamMux *mux, guint source_id)
{
    const GstNvMuxSourceConfig *s = gst_nv_mux_config_get_source(&mux->cfg, source_id);
    return s ? s->priority : 0;
}

typedef struct {
    guint id;
    guint priority;
    guint avail;
    guint quota;
} GstNvMuxPolicySource;

static gint policy_source_cmp(gconstpointer a, gconstpointer b)
{
    const GstNvMuxPolicySource *x = a, *y = b;
    if (x->priority != y->priority)
        return x->priority < y->priority ? -1 : 1;
    return x->id < y->id ? -1 : (x->id > y->id ? 1 : 0);
}

/* BatchPolicy::form_batch over the queued video frames: sources in ascending
 * priority value (the higher-priority streams are batched first); within a
 * priority, algorithm-type 1 (round-robin) starts after the last source that
 * went into the previous batch, other types start at the lowest source id.
 * Each source is visited once and adds up to its cap. Returns the number of
 * frames the batch would hold; with take, removes them from the queue (in
 * arrival order) and returns them in *out. Called with mux->lock held. */
static guint policy_select(GstNvStreamMux *mux, gboolean take, GList **out)
{
    GArray *srcs = g_array_new(FALSE, TRUE, sizeof(GstNvMuxPolicySource));
    guint remaining = video_batch_size(mux);
    guint total = 0;
    gboolean have_last = FALSE;
    guint last = 0;
    for (GList *l = mux->pending->head; l; l = l->next) {
        GstNvMuxItem *it = l->data;
        guint i;
        if (it->held)
            continue;
        for (i = 0; i < srcs->len; i++)
            if (g_array_index(srcs, GstNvMuxPolicySource, i).id == it->mpad->index)
                break;
        if (i == srcs->len) {
            GstNvMuxPolicySource ns = {it->mpad->index, 0, 0, 0};
            ns.priority = policy_source_priority(mux, ns.id);
            g_array_append_val(srcs, ns);
        }
        g_array_index(srcs, GstNvMuxPolicySource, i).avail++;
    }
    g_array_sort(srcs, policy_source_cmp);
    for (guint g = 0; g < srcs->len && remaining > 0;) {
        guint end = g, start = 0, n;
        while (end < srcs->len && g_array_index(srcs, GstNvMuxPolicySource, end).priority ==
                                      g_array_index(srcs, GstNvMuxPolicySource, g).priority)
            end++;
        n = end - g;
        if (mux->cfg.algorithm_type == 1 && mux->rr_have_last) {
            for (start = 0; start < n; start++)
                if (g_array_index(srcs, GstNvMuxPolicySource, g + start).id > mux->rr_last_source)
                    break;
            if (start == n)
                start = 0;
        }
        for (guint k = 0; k < n && remaining > 0; k++) {
            GstNvMuxPolicySource *ps =
                &g_array_index(srcs, GstNvMuxPolicySource, g + (start + k) % n);
            ps->quota = MIN(MIN(ps->avail, policy_source_cap(mux, ps->id)), remaining);
            if (ps->quota) {
                remaining -= ps->quota;
                total += ps->quota;
                last = ps->id;
                have_last = TRUE;
            }
        }
        g = end;
    }
    if (take && total) {
        GList *l = mux->pending->head;
        while (l) {
            GList *next = l->next;
            GstNvMuxItem *it = l->data;
            for (guint i = 0; i < srcs->len && !it->held; i++) {
                GstNvMuxPolicySource *ps = &g_array_index(srcs, GstNvMuxPolicySource, i);
                if (ps->id == it->mpad->index) {
                    if (ps->quota) {
                        ps->quota--;
                        g_queue_delete_link(mux->pending, l);
                        *out = g_list_append(*out, it);
                    }
                    break;
                }
            }
            l = next;
        }
        mux->rr_last_source = last;
        mux->rr_have_last = have_last;
    }
    g_array_free(srcs, TRUE);
    return total;
}

G_DEFINE_TYPE(GstNvStreamMux, gst_nvstreammux, GST_TYPE_ELEMENT);

/* gstnvstreammux.cpp: one sink_%u template for video or audio; src carries
 * the batched video or audio/x-raw(memory:NVMM). */
static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink_%u", GST_PAD_SINK, GST_PAD_REQUEST,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; " AUDIO_CAPS));

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; " AUDIO_NVMM_CAPS));

static GstStaticPadTemplate sink_audio_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink_audio_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS(AUDIO_CAPS));

static GstStaticPadTemplate src_audio_tmpl =
    GST_STATIC_PAD_TEMPLATE("src_audio", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(AUDIO_CAPS));

static GstNvMuxPad *pad_ref(GstNvMuxPad *mpad)
{
    g_atomic_int_inc(&mpad->ref);
    return mpad;
}

static void pad_unref(GstNvMuxPad *mpad)
{
    if (mpad && g_atomic_int_dec_and_test(&mpad->ref))
        g_free(mpad);
}

static void item_free(GstNvMuxItem *it)
{
    if (!it)
        return;
    if (it->buf)
        gst_buffer_unref(it->buf);
    pad_unref(it->mpad);
    g_free(it);
}

/* Marks a taken batch's pads in flight until mux_loop has pushed it; returns
 * the pads (each with a ref) for inflight_done(). mux->lock held. */
static GList *inflight_begin(GList *items, GList *pads)
{
    for (GList *l = items; l; l = l->next) {
        GstNvMuxPad *p = ((GstNvMuxItem *)l->data)->mpad;
        p->inflight++;
        pads = g_list_prepend(pads, pad_ref(p));
    }
    return pads;
}

static void inflight_done(GList *pads)
{
    for (GList *l = pads; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        p->inflight--;
        pad_unref(p);
    }
    g_list_free(pads);
}

static void pending_clear(GstNvStreamMux *mux)
{
    while (mux->pending && !g_queue_is_empty(mux->pending))
        item_free(g_queue_pop_head(mux->pending));
    while (mux->pending_audio && !g_queue_is_empty(mux->pending_audio))
        item_free(g_queue_pop_head(mux->pending_audio));
}

static void drain_pad_queue(GQueue *q, GstNvMuxPad *mpad)
{
    GList *keep = NULL;
    if (!q)
        return;
    while (!g_queue_is_empty(q)) {
        GstNvMuxItem *it = g_queue_pop_head(q);
        if (it->mpad == mpad)
            item_free(it);
        else
            keep = g_list_append(keep, it);
    }
    for (GList *l = keep; l; l = l->next)
        g_queue_push_tail(q, l->data);
    g_list_free(keep);
}

static gboolean push_src_audio_event(GstNvStreamMux *mux, GstEvent *event)
{
    if (!mux->src_audio || !gst_pad_is_linked(mux->src_audio)) {
        gst_event_unref(event);
        return TRUE;
    }
    return gst_pad_push_event(mux->src_audio, event);
}

static GstNvMuxPad *pad_from_gst(GstPad *pad)
{
    return gst_pad_get_element_private(pad);
}

/* gstnvtimesynch.cpp NvTimeSync::GetCurrentRunningTime: clock time - base
 * time; NONE without a clock; 0 for a non-PLAYING element with base time 0. */
static GstClockTime current_running_time(GstNvStreamMux *mux)
{
    GstElement *el = GST_ELEMENT(mux);
    GstClock *clock = gst_element_get_clock(el);
    GstClockTime base = gst_element_get_base_time(el);
    GstClockTime now;
    if (!clock)
        return GST_CLOCK_TIME_NONE;
    now = gst_clock_get_time(clock);
    gst_object_unref(clock);
    if (!GST_CLOCK_TIME_IS_VALID(base) || !GST_CLOCK_TIME_IS_VALID(now) || now < base)
        return GST_CLOCK_TIME_NONE;
    if (base == 0 && GST_STATE(el) != GST_STATE_PLAYING)
        return 0;
    return now - base;
}

/* Output frame duration from the src caps framerate (fork: set_frame_duration
 * from out_videoinfo, 30/1 when the caps have none). */
static GstClockTime out_frame_duration(GstNvStreamMux *mux)
{
    gint n = mux->out_info.fps_n > 0 ? mux->out_info.fps_n : 30;
    gint d = mux->out_info.fps_d > 0 ? mux->out_info.fps_d : 1;
    return gst_util_uint64_scale_int(GST_SECOND, d, n);
}

/* Next video batch PTS (called with mux->lock held). Classic live-source
 * uses the last copied input PTS. Otherwise, fork GstBatchBufferWrapper::push
 * uses the max running time when sync-inputs is set, or the mux's own stepped
 * timeline. For non-live batches, bump repeated/backward PTS by 0.25 ms to
 * preserve the existing monotonic output contract. */
static GstClockTime next_batch_pts(GstNvStreamMux *mux, GList *items)
{
    GstClockTime pts = mux->pts_offset + mux->cur_frame_pts;
    if (mux->live_source) {
        /* Classic mux: output PTS is the last copied live input PTS. */
        for (GList *l = items; l; l = l->next) {
            GstNvMuxItem *it = l->data;
            if (GST_BUFFER_PTS_IS_VALID(it->buf))
                pts = GST_BUFFER_PTS(it->buf);
        }
    }
    else if (mux->sync_inputs) {
        pts = 0;
        for (GList *l = items; l; l = l->next) {
            GstNvMuxItem *it = l->data;
            if (GST_CLOCK_TIME_IS_VALID(it->rt) && it->rt > pts)
                pts = it->rt;
        }
    }
    mux->cur_frame_pts += out_frame_duration(mux);
    if (!mux->live_source && GST_CLOCK_TIME_IS_VALID(mux->prev_out_pts) && pts <= mux->prev_out_pts)
        pts = mux->prev_out_pts + (GST_MSECOND >> 2);
    mux->prev_out_pts = pts;
    return pts;
}

/* min_fps_dur of the fork's BatchPolicy: the partial-batch deadline, which
 * is batched-push-timeout here (overall-min-fps pacing is deferred). */
static GstClockTime min_fps_duration(GstNvStreamMux *mux)
{
    return mux->timeout_usec < 0 ? GST_CLOCK_TIME_NONE
                                 : (GstClockTime)mux->timeout_usec * GST_USECOND;
}

/* NvTimeSync upstreamLatency: max-latency, plus (live peer min latency +
 * min_fps_dur) once the peer latency is known
 * (gst_nvstreammux_get_latency_unlocked). */
static GstClockTime sync_upstream_latency(GstNvStreamMux *mux)
{
    GstClockTime lat = mux->max_latency;
    if (mux->has_peer_latency && mux->peer_latency_live)
        lat += mux->peer_latency_min + min_fps_duration(mux);
    return lat;
}

/* gst_nvstreammux_query_latency_unlocked: an upstream LATENCY query through
 * the src pad's default handler (all sink pads). Called with mux->lock held;
 * the query runs unlocked. */
static void sync_query_peer_latency(GstNvStreamMux *mux)
{
    GstQuery *q = gst_query_new_latency();
    gboolean ok, live = FALSE;
    GstClockTime min = 0, max = GST_CLOCK_TIME_NONE;
    g_mutex_unlock(&mux->lock);
    ok = gst_pad_query_default(mux->srcpad, GST_OBJECT(mux), q);
    if (ok)
        gst_query_parse_latency(q, &live, &min, &max);
    gst_query_unref(q);
    g_mutex_lock(&mux->lock);
    if (ok && GST_CLOCK_TIME_IS_VALID(min) && !(GST_CLOCK_TIME_IS_VALID(max) && min > max)) {
        mux->has_peer_latency = TRUE;
        mux->peer_latency_live = live;
        mux->peer_latency_min = min;
    }
}

/* sync-inputs pacing (BatchPolicy::synchronize_buffers_in_pad with
 * NvTimeSync::get_synch_info) over the queued video frames, per pad in
 * arrival order: a frame whose running time is after now - min_fps_dur is
 * early and is held, with every frame of that pad queued behind it; a frame
 * whose running time + upstream latency is before now - min_fps_dur is late
 * and is dropped (it never reaches a batch or frame_num). No clock, or
 * running time below min_fps_dur: the pipeline is starting, all on time. A
 * frame with no running time (PTS outside the segment) counts as on time
 * instead of being held forever. Sets sync_wake_us to when the earliest held
 * frame is due. Called with mux->lock held. */
static void sync_prune(GstNvStreamMux *mux)
{
    GstClockTime now, min_fps, upstream;
    GList *blocked = NULL;
    GList *l;
    mux->sync_wake_us = G_MAXINT64;
    for (l = mux->pending->head; l; l = l->next)
        ((GstNvMuxItem *)l->data)->held = FALSE;
    /* EOS flushes what is still queued. Dropping it here empties the queue
     * after mux_loop already decided it was not empty, and the loop then
     * waits forever for a buffer that will not arrive. */
    if (!mux->sync_inputs || mux->eos_requested)
        return;
    now = current_running_time(mux);
    min_fps = min_fps_duration(mux);
    if (!GST_CLOCK_TIME_IS_VALID(now) || now < min_fps)
        return;
    upstream = sync_upstream_latency(mux);
    l = mux->pending->head;
    while (l) {
        GList *next = l->next;
        GstNvMuxItem *it = l->data;
        if (g_list_find(blocked, it->mpad)) {
            it->held = TRUE;
        }
        else if (!GST_CLOCK_TIME_IS_VALID(it->rt)) {
            /* on time */
        }
        else if (it->rt > now - min_fps) {
            gint64 wake = g_get_monotonic_time() + (gint64)((it->rt + min_fps - now) / 1000) + 1;
            it->held = TRUE;
            blocked = g_list_prepend(blocked, it->mpad);
            mux->sync_wake_us = MIN(mux->sync_wake_us, wake);
        }
        else if (it->rt + upstream < now - min_fps) {
            GST_DEBUG_OBJECT(
                mux,
                "sync-inputs: dropping late frame of sink_%u, running time %" GST_TIME_FORMAT
                ", now %" GST_TIME_FORMAT,
                it->mpad->index, GST_TIME_ARGS(it->rt), GST_TIME_ARGS(now));
            g_queue_delete_link(mux->pending, l);
            item_free(it);
            g_cond_broadcast(&mux->cond);
        }
        l = next;
    }
    g_list_free(blocked);
}

static guint64 now_ntp_ns(void)
{
    gint64 us = g_get_real_time();
    if (us < 0)
        return 0;
    return (guint64)us * 1000;
}

/* New nvstreammux (USE_NEW_NVSTREAMMUX=yes) has no output width or height.
 * Apps such as deepstream-can-orientation-app leave the classic 1280x720
 * defaults unset and expect each input frame to keep its own size. An
 * explicit width or height property still wins. Stretching a square frame
 * onto 1280x720 changes a 45 degree axis. */
static void mux_output_size(const GstNvStreamMux *mux, guint in_w, guint in_h, guint *w, guint *h)
{
    const gchar *new_mux = g_getenv("USE_NEW_NVSTREAMMUX");
    gboolean passthrough = new_mux && g_strcmp0(new_mux, "yes") == 0;
    if (passthrough && !mux->width_set)
        *w = in_w ? in_w : 16u;
    else
        *w = mux->width ? mux->width : (in_w ? in_w : 16u);
    if (passthrough && !mux->height_set)
        *h = in_h ? in_h : 16u;
    else
        *h = mux->height ? mux->height : (in_h ? in_h : 16u);
}

static GstCaps *make_src_caps(GstNvStreamMux *mux, const GstVideoInfo *in, gboolean nvmm)
{
    GstVideoFormat fmt = in->finfo ? in->finfo->format : GST_VIDEO_FORMAT_NV12;
    guint ow = 0, oh = 0;
    mux_output_size(mux, (guint)in->width, (guint)in->height, &ow, &oh);
    gint w = (gint)ow;
    gint h = (gint)oh;
    gint fps_n = in->fps_n ? in->fps_n : 30;
    gint fps_d = in->fps_d ? in->fps_d : 1;
    const gchar *fs = gst_video_format_to_string(fmt);
    if (!fs)
        fs = "NV12";
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, fs, "width",
                                        G_TYPE_INT, w, "height", G_TYPE_INT, h, "framerate",
                                        GST_TYPE_FRACTION, fps_n, fps_d, NULL);
    /* Decoder NVMM must survive onto src. Plain system-memory sinks stay plain
     * so CPU mux tests keep video/x-raw without a memory feature. */
    if (nvmm)
        gst_caps_set_features(caps, 0, gst_caps_features_new("memory:NVMM", NULL));
    gst_video_info_from_caps(&mux->out_info, caps);
    return caps;
}

static NvBufAudioFormat mux_audio_format(const gchar *fmt)
{
    if (!fmt)
        return NVBUF_AUDIO_INVALID_FORMAT;
    if (g_strcmp0(fmt, "S16LE") == 0)
        return NVBUF_AUDIO_S16LE;
    if (g_strcmp0(fmt, "F32LE") == 0)
        return NVBUF_AUDIO_F32LE;
    return NVBUF_AUDIO_INVALID_FORMAT;
}

static gboolean parse_audio_caps(GstNvMuxPad *mpad, GstCaps *caps)
{
    GstStructure *st;
    const gchar *fmt, *layout;
    gint rate = 0, channels = 0;
    if (!caps || gst_caps_is_empty(caps) || gst_caps_get_size(caps) < 1)
        return FALSE;
    st = gst_caps_get_structure(caps, 0);
    if (!st || !gst_structure_has_name(st, "audio/x-raw"))
        return FALSE;
    fmt = gst_structure_get_string(st, "format");
    layout = gst_structure_get_string(st, "layout");
    gst_structure_get_int(st, "rate", &rate);
    gst_structure_get_int(st, "channels", &channels);
    mpad->aformat = mux_audio_format(fmt);
    if (mpad->aformat == NVBUF_AUDIO_INVALID_FORMAT || rate <= 0 || channels <= 0)
        return FALSE;
    mpad->alayout = (layout && g_strcmp0(layout, "non-interleaved") == 0)
                        ? NVBUF_AUDIO_NON_INTERLEAVED
                        : NVBUF_AUDIO_INTERLEAVED;
    {
        GstCapsFeatures *f = gst_caps_get_features(caps, 0);
        mpad->anvmm = f && gst_caps_features_contains(f, "memory:NVMM");
    }
    mpad->rate = rate;
    mpad->channels = channels;
    mpad->bpf = (guint)((mpad->aformat == NVBUF_AUDIO_F32LE ? 4 : 2) * channels);
    mpad->have_ainfo = TRUE;
    return TRUE;
}

static GstCaps *make_audio_src_caps(GstCaps *in)
{
    GstCaps *out = gst_caps_copy(in);
    gst_caps_set_features(out, 0, gst_caps_features_from_string("memory:NVMM"));
    return out;
}

static void audio_batch_free(gpointer data)
{
    NvBufAudio *b = data;
    if (!b)
        return;
    if (b->audioBuffers) {
        for (uint32_t i = 0; i < b->numFilled; i++)
            g_free(b->audioBuffers[i].dataPtr);
        g_free(b->audioBuffers);
    }
    g_free(b);
}

static GstBuffer *form_batch(GstNvStreamMux *mux, GList *items, GstClockTime batch_pts)
{
    guint n = g_list_length(items);
    if (n == 0)
        return NULL;
    GstNvMuxItem *first = items->data;
    GstVideoFormat fmt = GST_VIDEO_FORMAT_NV12;
    if (first->mpad->have_info && first->mpad->info.finfo)
        fmt = first->mpad->info.finfo->format;
    NvBufSurfaceColorFormat cfmt;
    if (!gst_nv_mux_format_to_nvbuf(fmt, &cfmt))
        cfmt = NVBUF_COLOR_FORMAT_NV12;
    guint w = 0, h = 0;
    mux_output_size(mux, (guint)first->mpad->info.width, (guint)first->mpad->info.height, &w, &h);
    GstVideoInfo out_info;
    gst_video_info_set_format(&out_info, fmt, (gint)w, (gint)h);
    GstCaps *out_caps = gst_video_info_to_caps(&out_info);
    GstBuffer *out = NULL;
    if (!mux->video_pool && out_caps) {
        GstBufferPool *pool = gst_video_buffer_pool_new();
        GstStructure *config = gst_buffer_pool_get_config(pool);
        gst_buffer_pool_config_set_params(config, out_caps, (guint)out_info.size, 0,
                                          mux->buffer_pool_size);
        gst_buffer_pool_config_add_option(config, GST_BUFFER_POOL_OPTION_VIDEO_META);
        if (gst_buffer_pool_set_config(pool, config) && gst_buffer_pool_set_active(pool, TRUE)) {
            mux->video_pool = pool;
            mux->video_pool_format = fmt;
            mux->video_pool_width = w;
            mux->video_pool_height = h;
        }
        else
            gst_object_unref(pool);
    }
    if (mux->video_pool && mux->video_pool_format == fmt && mux->video_pool_width == w &&
        mux->video_pool_height == h) {
        /* A blocking acquire deadlocks the anomaly app: its queues hold the
         * whole default pool of 4, and the next frame never arrives to release
         * them. Fall through to a private buffer when the pool is busy. */
        GstBufferPoolAcquireParams params = {.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT};
        GstFlowReturn flow = gst_buffer_pool_acquire_buffer(mux->video_pool, &out, &params);
        if (flow != GST_FLOW_OK)
            out = NULL;
    }
    if (!out)
        out = gst_buffer_new_allocate(NULL, out_info.size, NULL);
    if (out_caps)
        gst_caps_unref(out_caps);
    if (!out)
        return NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = cfmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.gpuId = mux->gpu_id;
    /* Classic memory selector: default maps to the device/VA path here;
     * pinned and unified are requested from NvBufSurface, with SYSTEM as
     * the existing no-VA fallback. */
    p.memType = mux->nvbuf_memory_type == NVBUF_MEM_DEFAULT
                    ? NVBUF_MEM_CUDA_DEVICE
                    : (NvBufSurfaceMemType)mux->nvbuf_memory_type;
    /* Device-only input can stay on the device through the mux. Imported
     * decoder buffers with host GstMemory retain their existing host path. */
    gboolean native_device_only = TRUE;
    for (GList *l = items; l; l = l->next) {
        GstNvMuxItem *it = l->data;
        NvBufSurface *source = gst_nv_mux_buffer_device_surface(it->buf);
        if (!source || (source->isImportedBuf && gst_buffer_get_size(it->buf) != 0)) {
            native_device_only = FALSE;
            break;
        }
    }
    native_device_only = native_device_only && p.memType == NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = native_device_only;
    NvBufSurface *surf = NULL;
    if (gst_nv_buffer_surface_matches(out, n, w, h, cfmt, p.memType, p.gpuId))
        surf = gst_nv_buffer_peek_surface(out);
    if (!surf && p.memType != NVBUF_MEM_SYSTEM &&
        gst_nv_buffer_surface_matches(out, n, w, h, cfmt, NVBUF_MEM_SYSTEM, p.gpuId))
        surf = gst_nv_buffer_peek_surface(out);
    if (!surf && NvBufSurfaceCreate(&surf, n, &p) != 0) {
        p.memType = NVBUF_MEM_SYSTEM;
        native_device_only = FALSE;
        if (NvBufSurfaceCreate(&surf, n, &p) != 0) {
            gst_buffer_unref(out);
            return NULL;
        }
    }
    if (surf->memType != NVBUF_MEM_CUDA_DEVICE)
        native_device_only = FALSE;
    surf->numFilled = n;
    if (!gst_nv_buffer_attach_surface_metadata(out, surf, fmt)) {
        gst_buffer_unref(out);
        return NULL;
    }

    NvDsBatchMeta *batch = nvds_create_batch_meta(MAX(n, mux->meta_max));
    guint bi = 0;
    GstClockTime dur = GST_CLOCK_TIME_NONE;
    gboolean hip = gst_nv_mux_hip_available() && surf->memType == NVBUF_MEM_CUDA_DEVICE;
    gboolean all_dev = TRUE;
    gboolean all_hip = TRUE;
    gboolean batch_hip_pending = FALSE;
    for (GList *l = items; l; l = l->next, bi++) {
        GstNvMuxItem *it = l->data;
        GstVideoInfo *vi = it->mpad->have_info ? &it->mpad->info : &mux->out_info;
        gboolean composed = FALSE;
        gboolean device_input = gst_nv_mux_buffer_device_surface(it->buf) != NULL;
        if (!device_input)
            all_dev = FALSE;
        if (hip && device_input) {
            batch_hip_pending = TRUE;
            composed = gst_nv_mux_hip_compose_frame_async(it->buf, vi, surf, bi,
                                                          mux->enable_padding,
                                                          mux->interpolation_method);
        }
        else if (hip) {
            composed = gst_nv_mux_hip_compose_frame(it->buf, vi, surf, bi, mux->enable_padding,
                                                    mux->interpolation_method);
            if (composed)
                batch_hip_pending = FALSE;
        }
        if (mux->compute_hw == 1 && !hip) {
            GST_ELEMENT_ERROR(mux, RESOURCE, NOT_FOUND,
                              ("compute-hw=GPU requested but HIP is unavailable"),
                              ("no HIP device, or the batch surface is not device memory"));
            mux->error_posted = TRUE;
            if (batch_hip_pending)
                (void)gst_nv_mux_hip_synchronize(NULL);
            gst_buffer_unref(out);
            nvds_destroy_batch_meta(batch);
            return NULL;
        }
        if (!composed && native_device_only) {
            GST_ERROR_OBJECT(mux, "device-only frame composition failed");
            if (batch_hip_pending)
                (void)gst_nv_mux_hip_synchronize(NULL);
            gst_buffer_unref(out);
            nvds_destroy_batch_meta(batch);
            return NULL;
        }
        if (!composed && batch_hip_pending) {
            gboolean drained = gst_nv_mux_hip_synchronize(NULL);
            batch_hip_pending = FALSE;
            if (!drained) {
                gst_buffer_unref(out);
                nvds_destroy_batch_meta(batch);
                return NULL;
            }
        }
        if (!composed) {
            GstVideoFrame vf;
            all_hip = FALSE;
            if (gst_video_frame_map(&vf, vi, it->buf, GST_MAP_READ)) {
                composed = gst_nv_mux_blit_frame(&vf, surf, bi, mux->enable_padding,
                                                 mux->interpolation_method);
                gst_video_frame_unmap(&vf);
            }
            if (!composed) {
                /* A device-only input with padding may need a future HIP
                 * path; never emit an uninitialized batch slot. */
                if (batch_hip_pending)
                    (void)gst_nv_mux_hip_synchronize(NULL);
                gst_buffer_unref(out);
                nvds_destroy_batch_meta(batch);
                return NULL;
            }
        }
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->pad_index = it->mpad->index;
        fm->source_id = it->mpad->index;
        fm->batch_id = bi;
        fm->frame_num = it->mpad->frame_num++;
        fm->buf_pts = GST_BUFFER_PTS(it->buf);
        fm->ntp_timestamp = it->ntp;
        fm->num_surfaces_per_frame = (gint)mux->num_surfaces_per_frame;
        fm->source_frame_width = vi->width;
        fm->source_frame_height = vi->height;
        fm->pipeline_width = w;
        fm->pipeline_height = h;
        nvds_copy_gst_meta_to_frame_meta(it->buf, batch, fm);
        nvds_add_frame_meta_to_batch(batch, fm);
        if (GST_BUFFER_DURATION_IS_VALID(it->buf) && !GST_CLOCK_TIME_IS_VALID(dur))
            dur = GST_BUFFER_DURATION(it->buf);
    }
    gboolean batch_hip_completed = batch_hip_pending;
    if (batch_hip_pending && !gst_nv_mux_hip_synchronize(surf)) {
        GST_ERROR_OBJECT(mux, "batched HIP composition synchronization failed");
        gst_buffer_unref(out);
        nvds_destroy_batch_meta(batch);
        return NULL;
    }
    gboolean copy_host = !(hip && all_hip && all_dev);
    if (surf->memType == NVBUF_MEM_CUDA_DEVICE) {
        if (copy_host)
            NvBufSurfaceSyncForCpu(surf, -1, -1);
        else if (!batch_hip_completed)
            NvBufSurfaceSyncForDevice(surf, -1, -1);
    }

    if (!gst_nv_buffer_attach_surface(out, surf, fmt, copy_host)) {
        gst_buffer_unref(out);
        nvds_destroy_batch_meta(batch);
        return NULL;
    }
    while (gst_buffer_get_nvds_meta(out))
        gst_buffer_remove_meta(out, (GstMeta *)gst_buffer_get_nvds_meta(out));
    NvDsMeta *meta = gst_buffer_add_nvds_meta(out, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    if (meta) {
        meta->meta_type = NVDS_BATCH_GST_META;
        batch->base_meta.batch_meta = batch;
        batch->base_meta.copy_func = nvds_batch_meta_copy_func;
        batch->base_meta.release_func = nvds_batch_meta_release_func;
    }
    GST_BUFFER_PTS(out) = batch_pts;
    if (GST_CLOCK_TIME_IS_VALID(dur))
        GST_BUFFER_DURATION(out) = dur;
    if (surf->memType == NVBUF_MEM_CUDA_DEVICE) {
        GstBuffer *view = gst_nv_buffer_surface_view(out);
        gst_buffer_unref(out);
        if (!view)
            return NULL;
        out = view;
    }
    return out;
}

/* GstAudioBatchBufferWrapper::copy_meta, raw input: one NvDsAudioFrameMeta
 * per buffer. num_samples_per_frame is NVSTREAMMUX_BYTES_TO_AUDIOSAMPLESIZE
 * (bytes / (channels * bpf)) as in gstnvstreammux_audio.h. */
static void audio_frame_from_params(NvDsBatchMeta *bm, const NvBufAudioParams *p, guint pad_index,
                                    gint frame_num, guint batch_id, GstBuffer *src)
{
    NvDsAudioFrameMeta *fm = gst_nv_mux_audio_frame_meta_acquire(bm);
    guint denom = p->channels * p->bpf;
    fm->pad_index = pad_index;
    fm->source_id = p->sourceId;
    fm->batch_id = batch_id;
    fm->frame_num = frame_num;
    fm->buf_pts = p->bufPts;
    fm->ntp_timestamp = p->ntpTimestamp;
    fm->num_samples_per_frame = denom ? (gint)(p->dataSize / denom) : 0;
    fm->sample_rate = p->rate;
    fm->num_channels = p->channels;
    fm->format = p->format;
    fm->layout = p->layout;
    gst_nv_mux_audio_frame_meta_add(bm, fm);
    nvds_copy_gst_meta_to_audio_frame_meta(src, bm, fm);
}

/* NVMM input = an NvBufAudio batch from another nvstreammux: append its
 * entries (copy_buf_impl) and copy its frame metas with batch_id rewritten
 * (copy_meta). PCM is deep-copied so the output owns every dataPtr. */
static guint append_nvmm_audio(NvBufAudio *out, NvDsBatchMeta *bm, GstNvMuxItem *it)
{
    GstMapInfo map = GST_MAP_INFO_INIT;
    NvDsBatchMeta *src_bm = gst_buffer_get_nvds_batch_meta(it->buf);
    guint base = out->numFilled, n = 0;
    if (!gst_buffer_map(it->buf, &map, GST_MAP_READ))
        return 0;
    if (map.size >= sizeof(NvBufAudio)) {
        const NvBufAudio *in = (const NvBufAudio *)map.data;
        for (uint32_t i = 0; in->audioBuffers && i < in->numFilled; i++) {
            if (out->numFilled >= out->batchSize)
                break;
            NvBufAudioParams *p = &out->audioBuffers[out->numFilled];
            *p = in->audioBuffers[i];
            p->dataPtr = (p->dataPtr && p->dataSize) ? g_memdup2(p->dataPtr, p->dataSize) : NULL;
            if (!p->dataPtr)
                p->dataSize = 0;
            out->numFilled++;
            n++;
        }
    }
    gst_buffer_unmap(it->buf, &map);
    if (src_bm) {
        guint k = 0;
        for (GList *l = src_bm->frame_meta_list; l; l = l->next, k++) {
            NvDsAudioFrameMeta *fm = gst_nv_mux_audio_frame_meta_acquire(bm);
            gst_nv_mux_audio_frame_meta_copy(l->data, fm);
            fm->batch_id = base + k;
            gst_nv_mux_audio_frame_meta_add(bm, fm);
            nvds_copy_gst_meta_to_audio_frame_meta(it->buf, bm, fm);
        }
    }
    else {
        for (guint k = 0; k < n; k++) {
            const NvBufAudioParams *p = &out->audioBuffers[base + k];
            audio_frame_from_params(bm, p, p->padId, it->mpad->frame_num++, base + k, it->buf);
        }
    }
    return n;
}

static GstBuffer *form_audio_batch(GstNvStreamMux *mux, GList *items)
{
    guint slots = 0;
    NvBufAudio *batch;
    NvDsBatchMeta *bm;
    GstClockTime pts = GST_CLOCK_TIME_NONE;
    GstClockTime dur = GST_CLOCK_TIME_NONE;
    GstBuffer *out;
    for (GList *l = items; l; l = l->next)
        slots += ((GstNvMuxItem *)l->data)->slots;
    if (!items)
        return NULL;
    /* GstAudioBatchBufferWrapper(mux, get_batch_size()): batchSize is the
     * mux batch size, numFilled the entries actually copied. */
    batch = g_new0(NvBufAudio, 1);
    batch->batchSize = MAX(mux->batch_size, slots);
    batch->audioBuffers = g_new0(NvBufAudioParams, batch->batchSize);
    bm = gst_nv_mux_audio_batch_meta_new(mux->batch_size);
    for (GList *l = items; l; l = l->next) {
        GstNvMuxItem *it = l->data;
        GstNvMuxPad *mp = it->mpad;
        if (mp->anvmm) {
            (void)append_nvmm_audio(batch, bm, it);
        }
        else {
            NvBufAudioParams *p = &batch->audioBuffers[batch->numFilled];
            GstMapInfo map = GST_MAP_INFO_INIT;
            p->layout = mp->have_ainfo ? mp->alayout : NVBUF_AUDIO_INTERLEAVED;
            p->format = mp->have_ainfo ? mp->aformat : NVBUF_AUDIO_S16LE;
            p->bpf = mp->have_ainfo ? mp->bpf : 2;
            p->channels = mp->have_ainfo ? (uint32_t)mp->channels : 1;
            p->rate = mp->have_ainfo ? (uint32_t)mp->rate : 48000;
            p->padId = mp->index;
            p->sourceId = mp->index;
            p->ntpTimestamp = it->ntp;
            p->bufPts =
                GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(it->buf)) ? GST_BUFFER_PTS(it->buf) : 0;
            p->duration = GST_BUFFER_DURATION_IS_VALID(it->buf) ? GST_BUFFER_DURATION(it->buf) : 0;
            if (gst_buffer_map(it->buf, &map, GST_MAP_READ)) {
                p->dataSize = (uint32_t)map.size;
                p->dataPtr = g_memdup2(map.data, map.size);
                gst_buffer_unmap(it->buf, &map);
            }
            audio_frame_from_params(bm, p, mp->index, mp->frame_num++, batch->numFilled, it->buf);
            batch->numFilled++;
        }
        if (!GST_CLOCK_TIME_IS_VALID(pts))
            pts = GST_BUFFER_PTS(it->buf);
        if (GST_BUFFER_DURATION_IS_VALID(it->buf) && !GST_CLOCK_TIME_IS_VALID(dur))
            dur = GST_BUFFER_DURATION(it->buf);
    }
    out = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, batch, sizeof(NvBufAudio), 0,
                                      sizeof(NvBufAudio), batch, audio_batch_free);
    if (!gst_nv_mux_audio_batch_meta_attach(out, bm))
        gst_nv_mux_audio_batch_meta_release(bm, NULL);
    if (GST_CLOCK_TIME_IS_VALID(pts))
        GST_BUFFER_PTS(out) = pts;
    if (GST_CLOCK_TIME_IS_VALID(dur))
        GST_BUFFER_DURATION(out) = dur;
    return out;
}

/* Each source is announced once, after stream-start/caps/segment and before its
 * first batch. The demuxer samples create their output branches on this event. */
static void announce_sources(GList *items, GstPad *srcpad)
{
    for (GList *l = items; l; l = l->next) {
        GstNvMuxPad *mpad = ((GstNvMuxItem *)l->data)->mpad;
        if (!mpad->announced) {
            mpad->announced = TRUE;
            (void)gst_pad_push_event(srcpad, gst_nvevent_new_pad_added(mpad->index));
        }
    }
}

static GstFlowReturn push_batch_list(GstNvStreamMux *mux, GList *items, GstClockTime pts)
{
    announce_sources(items, mux->srcpad);
    GstBuffer *out = form_batch(mux, items, pts);
    for (GList *l = items; l; l = l->next)
        item_free(l->data);
    g_list_free(items);
    if (G_UNLIKELY(!out)) {
        if (!mux->error_posted)
            GST_ELEMENT_ERROR(mux, STREAM, FAILED, ("Failed to form the output batch"),
                              ("frame composition or batch surface setup failed"));
        mux->error_posted = TRUE;
        return GST_FLOW_ERROR;
    }
    return gst_pad_push(mux->srcpad, out);
}

static GstFlowReturn push_audio_batch_list(GstNvStreamMux *mux, GList *items, GstPad *srcpad)
{
    announce_sources(items, srcpad);
    GstBuffer *out = form_audio_batch(mux, items);
    for (GList *l = items; l; l = l->next)
        item_free(l->data);
    g_list_free(items);
    if (!out)
        return GST_FLOW_ERROR;
    if (!srcpad || !gst_pad_is_linked(srcpad)) {
        gst_buffer_unref(out);
        return GST_FLOW_NOT_LINKED;
    }
    return gst_pad_push(srcpad, out);
}

static guint pad_queued(GstNvStreamMux *mux, GstNvMuxPad *mpad);

/* Non-held frames of mpad still waiting. Held sync-inputs frames do not make
 * a batch ready. Called with mux->lock held. */
static guint pad_ready_frames(GstNvStreamMux *mux, GstNvMuxPad *mpad)
{
    GQueue *q = mpad->aux ? mux->pending_audio : mux->pending;
    guint n = 0;
    for (GList *l = q->head; l; l = l->next) {
        GstNvMuxItem *it = l->data;
        if (it->mpad == mpad && !it->held)
            n += it->slots;
    }
    return n;
}

/* Pads that have delivered a buffer. A linked pad still in SOURCE_STATE_IDLE
 * is not one of them: the sequential-source test (and a file source) finishes
 * one pad before the next has chained. */
static guint video_seen_pads(GstNvStreamMux *mux)
{
    guint n = 0;
    for (GList *l = mux->sinks; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        if (!p->aux && p->had_buffer)
            n++;
    }
    return n;
}

/* Frames one source may put in a balanced batch: batch-size over the
 * producing sources, rounded up. DS_plugin_gst-nvstreammux: "It tries to
 * collect an average of (batch-size/num-source) frames per batch from each
 * source". num-source is the linked video sink pads, so a source that has
 * not produced yet still holds its share; a source at EOS no longer counts.
 * Called with mux->lock held. */
static guint video_source_cap(GstNvStreamMux *mux, guint batch_size)
{
    guint n = 0;
    for (GList *l = mux->sinks; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        if (!p->aux && !p->eos)
            n++;
    }
    if (n == 0 || batch_size == 0)
        return batch_size ? batch_size : G_MAXUINT;
    return (batch_size + n - 1) / n;
}

/* Frames a balanced take would collect now: each source's ready frames up to
 * its cap. Called with mux->lock held. */
static guint video_balanced_avail(GstNvStreamMux *mux, guint batch_size)
{
    guint cap = video_source_cap(mux, batch_size);
    guint n = 0;
    for (GList *l = mux->sinks; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        if (!p->aux)
            n += MIN(pad_ready_frames(mux, p), cap);
    }
    return n;
}

static gint cmp_mux_pad_index(gconstpointer a, gconstpointer b)
{
    const GstNvMuxPad *pa = *(GstNvMuxPad *const *)a;
    const GstNvMuxPad *pb = *(GstNvMuxPad *const *)b;
    if (pa->index < pb->index)
        return -1;
    if (pa->index > pb->index)
        return 1;
    return 0;
}

/* mainstream change: round-robin over the pads that have a non-held frame,
 * sink-index order, one frame per pad per pass, until batch_size and at most
 * video_source_cap passes. DS: "The muxer uses a round-robin algorithm to
 * collect frames from the sources." Called with mux->lock held. */
static GList *queue_take_balanced(GstNvStreamMux *mux, guint batch_size)
{
    GPtrArray *pads = g_ptr_array_new();
    GList *batch = NULL;
    guint used = 0;

    for (GList *l = mux->sinks; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        if (!p->aux && pad_ready_frames(mux, p) > 0)
            g_ptr_array_add(pads, p);
    }
    g_ptr_array_sort(pads, cmp_mux_pad_index);
    guint start = 0;
    if (mux->balanced_have_last) {
        start = pads->len;
        for (guint i = 0; i < pads->len; i++) {
            GstNvMuxPad *p = g_ptr_array_index(pads, i);
            if (p->index > mux->balanced_last_source) {
                start = i;
                break;
            }
        }
        if (start == pads->len)
            start = 0;
    }
    guint cap = video_source_cap(mux, batch_size);
    gboolean took = TRUE;
    for (guint pass = 0; took && pass < cap && !(batch_size && used >= batch_size); pass++) {
        took = FALSE;
        for (guint count = 0; count < pads->len; count++) {
            GstNvMuxPad *p = g_ptr_array_index(pads, (start + count) % pads->len);
            GList *l = mux->pending->head;
            while (l) {
                GList *next = l->next;
                GstNvMuxItem *it = l->data;
                if (it->mpad == p && !it->held) {
                    if (batch && batch_size && used + it->slots > batch_size)
                        goto done;
                    used += it->slots;
                    batch = g_list_append(batch, it);
                    mux->balanced_last_source = p->index;
                    mux->balanced_have_last = TRUE;
                    g_queue_delete_link(mux->pending, l);
                    took = TRUE;
                    break;
                }
                l = next;
            }
            if (batch_size && used >= batch_size)
                break;
        }
    }
done:
    g_ptr_array_free(pads, TRUE);
    if (!g_queue_is_empty(mux->pending))
        mux->first_us = g_get_monotonic_time();
    return batch;
}

/* Batch entries queued: one per video/raw-audio buffer, numFilled per NVMM
 * audio batch (copy_buf_impl counts surfaces, not buffers). */
static guint queue_slots(GQueue *q)
{
    guint n = 0;
    for (GList *l = q->head; l; l = l->next)
        if (!((GstNvMuxItem *)l->data)->held)
            n += ((GstNvMuxItem *)l->data)->slots;
    return n;
}

static gboolean queue_ready(GQueue *q, gint64 first_us, guint batch_size, gint timeout_usec,
                            gint64 now)
{
    guint slots;
    if (!q || g_queue_is_empty(q) || batch_size == 0)
        return FALSE;
    slots = queue_slots(q);
    if (slots == 0)
        return FALSE;
    if (slots >= batch_size)
        return TRUE;
    if (timeout_usec < 0)
        return FALSE;
    return now >= first_us + (gint64)timeout_usec;
}

/* Takes buffers while their entries fit batch_size (an input that does not
 * fit waits for the next batch, as copy_buf returns 0); always at least one.
 * Held (sync-inputs early) frames stay queued. */
static GList *queue_take(GQueue *q, guint batch_size, gint64 *first_us)
{
    guint used = 0;
    GList *batch = NULL;
    GList *l;
    if (!q || g_queue_is_empty(q))
        return NULL;
    l = q->head;
    while (l) {
        GList *next = l->next;
        GstNvMuxItem *it = l->data;
        if (!it->held) {
            if (batch && batch_size && used + it->slots > batch_size)
                break;
            used += it->slots;
            batch = g_list_append(batch, it);
            g_queue_delete_link(q, l);
            if (batch_size && used >= batch_size)
                break;
        }
        l = next;
    }
    if (!g_queue_is_empty(q))
        *first_us = g_get_monotonic_time();
    return batch;
}

/* Every sink pad is at EOS and EOS is not downstream yet: queued frames go out
 * at once as final (possibly partial) batches, then mux_loop sends EOS (fork
 * push_loop / push_events: EOS leaves after the buffers queued before it). */
static gboolean eos_due(GstNvStreamMux *mux)
{
    return mux->eos_requested && !mux->all_eos_sent;
}

static gboolean audio_ready(GstNvStreamMux *mux, gint64 now)
{
    if (eos_due(mux) && !g_queue_is_empty(mux->pending_audio))
        return TRUE;
    return queue_ready(mux->pending_audio, mux->first_audio_us, mux->batch_size, mux->timeout_usec,
                       now);
}

static gboolean video_ready(GstNvStreamMux *mux, gint64 now)
{
    guint bs = video_batch_size(mux);
    guint avail;
    gboolean timed_out;
    if (g_queue_is_empty(mux->pending) || bs == 0)
        return FALSE;
    if (mux->policy_active)
        avail = policy_select(mux, FALSE, NULL);
    else if (video_seen_pads(mux) <= 1)
        avail = queue_slots(mux->pending);
    else
        avail = video_balanced_avail(mux, bs);
    if (avail == 0)
        return FALSE;
    if (eos_due(mux))
        return TRUE;
    /* DS_plugin_gst-nvstreammux: "The muxer pushes the batch downstream when
     * the batch is filled or the batch formation timeout batched-push-timeout
     * is reached." */
    timed_out = mux->timeout_usec >= 0 && now >= mux->first_us + (gint64)mux->timeout_usec;
    return avail >= bs || timed_out;
}

static GList *video_take(GstNvStreamMux *mux)
{
    GList *batch = NULL;
    if (mux->policy_active) {
        (void)policy_select(mux, TRUE, &batch);
        if (!g_queue_is_empty(mux->pending))
            mux->first_us = g_get_monotonic_time();
        return batch;
    }
    if (video_seen_pads(mux) <= 1)
        return queue_take(mux->pending, video_batch_size(mux), &mux->first_us);
    return queue_take_balanced(mux, video_batch_size(mux));
}

/* The open event header fixes both the type and source-id field. Create the
 * small event locally; the closed gst_helper event constructors are not used. */
/* Called under mux->lock. Emit only after this source's queued and in-flight
 * buffers have left the mux, even if other sources are still producing. */
static gboolean next_stream_eos(GstNvStreamMux *mux, guint *id, gboolean *aux)
{
    for (GList *l = mux->sinks; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        if (!p->eos || p->stream_eos_sent || pad_queued(mux, p) || p->inflight)
            continue;
        if (id && aux) {
            p->stream_eos_sent = TRUE;
            *id = p->index;
            *aux = p->aux;
        }
        return TRUE;
    }
    return FALSE;
}

/* All sink pads are at EOS and every queued frame is out: EOS goes downstream
 * from this thread, so it can never overtake a batch still being composed or
 * pushed. Called with mux->lock held; returns with it held. */
static void push_eos_downstream(GstNvStreamMux *mux)
{
    if (mux->batch_size == 0)
        pending_clear(mux);
    g_mutex_unlock(&mux->lock);
    (void)push_src_audio_event(mux, gst_event_new_eos());
    (void)gst_pad_push_event(mux->srcpad, gst_event_new_eos());
    g_mutex_lock(&mux->lock);
    mux->all_eos_sent = TRUE;
    g_cond_broadcast(&mux->cond);
}

/* Called with mux->lock held. The mux thread serializes source retirement
 * after the released pad's final in-flight push, preserving both tracker slot
 * reuse and the static demux branch on natural EOS. */
static void push_deferred_events(GstNvStreamMux *mux)
{
    while (mux->deferred_events) {
        GList *head = mux->deferred_events;
        GstNvMuxPad *p = head->data;
        GstEventType type = p->deferred_event;
        guint id = p->index;
        gboolean aux = p->aux;
        mux->deferred_events = g_list_delete_link(mux->deferred_events, head);
        pad_unref(p);
        if (mux->stop || mux->flushing)
            continue;
        g_mutex_unlock(&mux->lock);
        GstEvent *event = type == (GstEventType)GST_NVEVENT_PAD_DELETED
                              ? gst_nvevent_new_pad_deleted(id)
                              : gst_nvevent_new_stream_eos(id);
        if (aux)
            (void)push_src_audio_event(mux, event);
        else
            (void)gst_pad_push_event(mux->srcpad, event);
        g_mutex_lock(&mux->lock);
    }
}

static void deferred_events_clear(GstNvStreamMux *mux)
{
    g_list_free_full(mux->deferred_events, (GDestroyNotify)pad_unref);
    mux->deferred_events = NULL;
}

static gpointer mux_loop(gpointer data)
{
    GstNvStreamMux *mux = data;
    g_mutex_lock(&mux->lock);
    while (!mux->stop) {
        while (!mux->stop && !mux->flushing && g_queue_is_empty(mux->pending) &&
               g_queue_is_empty(mux->pending_audio) && !mux->deferred_events && !eos_due(mux) &&
               !next_stream_eos(mux, NULL, NULL))
            g_cond_wait(&mux->cond, &mux->lock);
        if (mux->stop)
            break;
        if (mux->flushing) {
            pending_clear(mux);
            g_cond_wait(&mux->cond, &mux->lock);
            continue;
        }
        if (eos_due(mux) && mux->batch_size == 0)
            pending_clear(mux);
        push_deferred_events(mux);
        guint source_id = 0;
        gboolean source_aux = FALSE;
        if (next_stream_eos(mux, &source_id, &source_aux)) {
            g_mutex_unlock(&mux->lock);
            GstEvent *source_eos = gst_nvevent_new_stream_eos(source_id);
            if (source_aux)
                (void)push_src_audio_event(mux, source_eos);
            else
                (void)gst_pad_push_event(mux->srcpad, source_eos);
            g_mutex_lock(&mux->lock);
            continue;
        }
        if (eos_due(mux) && g_queue_is_empty(mux->pending) &&
            g_queue_is_empty(mux->pending_audio)) {
            push_eos_downstream(mux);
            continue;
        }
        if (mux->batch_size == 0) {
            g_cond_wait(&mux->cond, &mux->lock);
            continue;
        }
        if (mux->sync_inputs && !mux->has_peer_latency) {
            sync_query_peer_latency(mux);
            if (mux->stop || mux->flushing)
                continue;
        }
        sync_prune(mux);
        /* sync_prune can drop the last late frame after the empty-queue EOS
         * check above. Send EOS now; waiting would stall the sink thread,
         * which is already blocked until all_eos_sent. */
        if (eos_due(mux) && g_queue_is_empty(mux->pending) &&
            g_queue_is_empty(mux->pending_audio)) {
            push_eos_downstream(mux);
            continue;
        }
        {
            gint64 now = g_get_monotonic_time();
            gboolean v_ready = video_ready(mux, now);
            gboolean a_ready = audio_ready(mux, now);
            if (!v_ready && !a_ready) {
                gint64 dl = mux->sync_wake_us;
                if (queue_slots(mux->pending) > 0 && mux->timeout_usec >= 0)
                    dl = MIN(dl, mux->first_us + (gint64)mux->timeout_usec);
                if (!g_queue_is_empty(mux->pending_audio) && mux->timeout_usec >= 0)
                    dl = MIN(dl, mux->first_audio_us + (gint64)mux->timeout_usec);
                if (dl == G_MAXINT64)
                    g_cond_wait(&mux->cond, &mux->lock);
                else
                    (void)g_cond_wait_until(&mux->cond, &mux->lock, dl);
                continue;
            }
        }
        {
            gint64 now = g_get_monotonic_time();
            GList *vbatch = NULL;
            GList *abatch = NULL;
            GstFlowReturn vflow = GST_FLOW_OK;
            GstFlowReturn aflow = GST_FLOW_OK;
            GstClockTime vpts = GST_CLOCK_TIME_NONE;
            GList *inflight = NULL;
            gboolean main_audio = mux->main_audio;
            if (video_ready(mux, now)) {
                vbatch = video_take(mux);
                if (vbatch && !main_audio)
                    vpts = next_batch_pts(mux, vbatch);
                mux->meta_max = config_batch_size(mux);
            }
            if (audio_ready(mux, now))
                abatch = queue_take(mux->pending_audio, mux->batch_size, &mux->first_audio_us);
            inflight = inflight_begin(abatch, inflight_begin(vbatch, NULL));
            g_cond_broadcast(&mux->cond); /* room for blocked chains */
            g_mutex_unlock(&mux->lock);
            if (vbatch)
                vflow = main_audio ? push_audio_batch_list(mux, vbatch, mux->srcpad)
                                   : push_batch_list(mux, vbatch, vpts);
            if (abatch)
                aflow = push_audio_batch_list(mux, abatch, mux->src_audio);
            g_mutex_lock(&mux->lock);
            inflight_done(inflight);
            g_cond_broadcast(&mux->cond);
            push_deferred_events(mux);
            if (vflow == GST_FLOW_OK || vflow == GST_FLOW_FLUSHING || vflow == GST_FLOW_NOT_LINKED)
                vflow = aflow;
            if (G_UNLIKELY(vflow != GST_FLOW_OK && vflow != GST_FLOW_FLUSHING &&
                           vflow != GST_FLOW_NOT_LINKED)) {
                /* A task-driven element owns its fatal flows: post them and
                 * hand them back to the chains, or the pipeline waits on
                 * frames this stopped loop will never drain. */
                mux->flow = vflow;
                g_mutex_unlock(&mux->lock);
                if (vflow < GST_FLOW_EOS && !mux->error_posted)
                    GST_ELEMENT_FLOW_ERROR(mux, vflow);
                g_mutex_lock(&mux->lock);
                break;
            }
        }
    }
    mux->loop_alive = FALSE;
    g_cond_broadcast(&mux->cond);
    g_mutex_unlock(&mux->lock);
    return NULL;
}

static guint nvmm_audio_entries(GstBuffer *buf)
{
    GstMapInfo map = GST_MAP_INFO_INIT;
    guint n = 1;
    if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
        if (map.size >= sizeof(NvBufAudio) && ((NvBufAudio *)map.data)->numFilled > 0)
            n = ((NvBufAudio *)map.data)->numFilled;
        gst_buffer_unmap(buf, &map);
    }
    return n;
}

/* "we support only audio or only video mux" (gstnvstreammux.cpp): sink_%u
 * pads are all video or all audio. Called with mux->lock held. */
static gboolean main_carries(GstNvStreamMux *mux, GstNvMuxPad *except, gboolean audio)
{
    for (GList *l = mux->sinks; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        if (p == except || p->aux)
            continue;
        if (audio ? p->is_audio : p->have_info)
            return TRUE;
    }
    return FALSE;
}

static gboolean caps_are_audio(GstCaps *caps)
{
    GstStructure *st;
    if (!caps || gst_caps_is_empty(caps) || gst_caps_get_size(caps) < 1)
        return FALSE;
    st = gst_caps_get_structure(caps, 0);
    return st && gst_structure_has_name(st, "audio/x-raw");
}

/* Frames of mpad still waiting in its queue. Called with mux->lock held. */
static guint pad_queued(GstNvStreamMux *mux, GstNvMuxPad *mpad)
{
    GQueue *q = mpad->aux ? mux->pending_audio : mux->pending;
    guint n = 0;
    for (GList *l = q->head; l; l = l->next)
        if (((GstNvMuxItem *)l->data)->mpad == mpad)
            n++;
    return n;
}

/* NvStreamMux::add_buffer + SinkPad::wait_if_queue_full: the pad's limit
 * grows to the current batch size, and the chain blocks while the pad holds
 * more than that, so a fast source cannot queue without bound. Returns FALSE
 * when the wait was cut short (flushing, stopping, pad released, or this pad
 * flushed / deactivated on its own - see sink_activate_mode). Called with
 * mux->lock held. */
static gboolean wait_pad_room(GstNvStreamMux *mux, GstNvMuxPad *mpad)
{
    guint bs = mpad->aux ? mux->batch_size : video_batch_size(mux);
    if (bs > mpad->max_queued)
        mpad->max_queued = bs;
    while (!mux->flushing && !mux->stop && !mpad->released && !GST_PAD_IS_FLUSHING(mpad->pad) &&
           mux->flow == GST_FLOW_OK && mpad->max_queued && pad_queued(mux, mpad) > mpad->max_queued)
        g_cond_wait(&mux->cond, &mux->lock);
    return !mux->flushing && !mux->stop && !mpad->released && !GST_PAD_IS_FLUSHING(mpad->pad);
}

/* A source bin removing one source on request flushes that sink pad first
 * (gst-nvmultiurisrcbincreator.cpp s_nvmultiurisrcbincreator_remove_source_impl:
 * flush-start on muxSinkPad before the state change). DS's mux takes that
 * flush per pad (gst-nvmultistream2/gstnvstreammux.cpp sink_event swallows
 * FLUSH_START), where a FLUSH_START here would flush every stream, so
 * nvmultiurisrcbin deactivates the pad instead. Core marks the pad FLUSHING
 * before this runs and takes its STREAM_LOCK after it, so wake a chain parked
 * in wait_pad_room: it holds that lock. */
static gboolean sink_activate_mode(GstPad *pad, GstObject *parent, GstPadMode mode,
                                   gboolean active)
{
    (void)pad;
    (void)mode;
    if (!active && parent) {
        GstNvStreamMux *mux = GST_NVSTREAMMUX(parent);
        g_mutex_lock(&mux->lock);
        g_cond_broadcast(&mux->cond);
        g_mutex_unlock(&mux->lock);
    }
    return TRUE;
}

static GstFlowReturn gst_nvstreammux_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GstNvStreamMux *mux = GST_NVSTREAMMUX(parent);
    GstNvMuxPad *mpad = pad_from_gst(pad);
    if (!mpad) {
        gst_buffer_unref(buf);
        return GST_FLOW_ERROR;
    }
    g_mutex_lock(&mux->lock);
    if (!wait_pad_room(mux, mpad)) {
        g_mutex_unlock(&mux->lock);
        gst_buffer_unref(buf);
        return GST_FLOW_FLUSHING;
    }
    if (G_UNLIKELY(mux->flow != GST_FLOW_OK)) {
        GstFlowReturn flow = mux->flow;
        g_mutex_unlock(&mux->lock);
        gst_buffer_unref(buf);
        return flow;
    }
    GstNvMuxItem *it = g_new0(GstNvMuxItem, 1);
    GQueue *q = mpad->aux ? mux->pending_audio : mux->pending;
    it->buf = buf;
    it->mpad = pad_ref(mpad);
    it->slots = mpad->is_audio && mpad->anvmm ? nvmm_audio_entries(buf) : 1;
    /* gstnvstreammux.cpp chain: the NTP timestamp is taken on arrival
     * (GST_NVDS_NTP_CALC_MODE_SYSTEM_TIME). RTCP mode (attach-sys-ts=0)
     * needs the closed gst_nvquery_ntp_sync; it stays 0 here. */
    it->ntp = mux->attach_sys_ts ? now_ntp_ns() : 0;
    it->rt = GST_BUFFER_PTS(buf);
    if (mpad->have_segment && GST_CLOCK_TIME_IS_VALID(it->rt))
        it->rt = gst_segment_to_running_time(&mpad->segment, GST_FORMAT_TIME, it->rt);
    /* gstnvstreammux.cpp chain: the first buffer of the run starts the batch
     * timeline at 0; a pad that becomes active later rebases it to the
     * current running time. */
    if (!mpad->had_buffer && !mpad->aux && !mpad->is_audio) {
        mpad->had_buffer = TRUE;
        if (!mux->got_first_buffer) {
            mux->got_first_buffer = TRUE;
            mux->pts_offset = 0;
            mux->cur_frame_pts = 0;
        }
        else {
            GstClockTime rt = current_running_time(mux);
            if (GST_CLOCK_TIME_IS_VALID(rt)) {
                mux->pts_offset = rt;
                mux->cur_frame_pts = 0;
            }
        }
    }
    if (g_queue_is_empty(q)) {
        if (mpad->aux)
            mux->first_audio_us = g_get_monotonic_time();
        else
            mux->first_us = g_get_monotonic_time();
    }
    g_queue_push_tail(q, it);
    g_cond_signal(&mux->cond);
    g_mutex_unlock(&mux->lock);
    return GST_FLOW_OK;
}

static gboolean gst_nvstreammux_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GstNvStreamMux *mux = GST_NVSTREAMMUX(parent);
    GstNvMuxPad *mpad = pad_from_gst(pad);
    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_STREAM_START:
            if (mpad && mpad->aux) {
                if (!mux->sent_audio_stream_start) {
                    mux->sent_audio_stream_start = TRUE;
                    return push_src_audio_event(mux, event);
                }
                gst_event_unref(event);
                return TRUE;
            }
            if (!mux->sent_stream_start) {
                mux->sent_stream_start = TRUE;
                return gst_pad_push_event(mux->srcpad, event);
            }
            gst_event_unref(event);
            return TRUE;
        case GST_EVENT_CAPS: {
            GstCaps *caps = NULL;
            gst_event_parse_caps(event, &caps);
            if (mpad && !mpad->aux) {
                gboolean audio = caps_are_audio(caps);
                gboolean clash;
                g_mutex_lock(&mux->lock);
                clash = main_carries(mux, mpad, !audio);
                g_mutex_unlock(&mux->lock);
                if (clash) {
                    GST_ELEMENT_WARNING(mux, STREAM, FORMAT, (NULL),
                                        ("%s: nvstreammux batches only audio or only video on "
                                         "sink_%%u",
                                         GST_PAD_NAME(pad)));
                    gst_event_unref(event);
                    return FALSE;
                }
                if (audio) {
                    gboolean ok = TRUE;
                    if (!parse_audio_caps(mpad, caps)) {
                        gst_event_unref(event);
                        return FALSE;
                    }
                    g_mutex_lock(&mux->lock);
                    mpad->is_audio = TRUE;
                    mux->main_audio = TRUE;
                    g_mutex_unlock(&mux->lock);
                    if (!mux->sent_caps) {
                        GstCaps *out = make_audio_src_caps(caps);
                        gst_pad_set_caps(mux->srcpad, out);
                        ok = gst_pad_push_event(mux->srcpad, gst_event_new_caps(out));
                        gst_caps_unref(out);
                        mux->sent_caps = TRUE;
                    }
                    gst_event_unref(event);
                    return ok;
                }
            }
            if (mpad && mpad->aux) {
                (void)parse_audio_caps(mpad, caps);
                if (mpad->have_ainfo && !mux->sent_audio_caps) {
                    GstCaps *out = make_audio_src_caps(caps);
                    gst_pad_set_caps(mux->src_audio, out);
                    gboolean ok = push_src_audio_event(mux, gst_event_new_caps(out));
                    gst_caps_unref(out);
                    mux->sent_audio_caps = TRUE;
                    gst_event_unref(event);
                    return ok;
                }
                gst_event_unref(event);
                return TRUE;
            }
            if (mpad && gst_video_info_from_caps(&mpad->info, caps))
                mpad->have_info = TRUE;
            if (mpad && mpad->have_info && !mux->sent_caps) {
                GstCapsFeatures *feat = caps ? gst_caps_get_features(caps, 0) : NULL;
                gboolean nvmm = feat && gst_caps_features_contains(feat, "memory:NVMM");
                GstCaps *out = make_src_caps(mux, &mpad->info, nvmm);
                gst_pad_set_caps(mux->srcpad, out);
                gboolean ok = gst_pad_push_event(mux->srcpad, gst_event_new_caps(out));
                gst_caps_unref(out);
                mux->sent_caps = TRUE;
                gst_event_unref(event);
                return ok;
            }
            gst_event_unref(event);
            return TRUE;
        }
        case GST_EVENT_SEGMENT:
            if (mpad) {
                const GstSegment *seg = NULL;
                gst_event_parse_segment(event, &seg);
                g_mutex_lock(&mux->lock);
                if (seg && seg->format == GST_FORMAT_TIME) {
                    gst_segment_copy_into(seg, &mpad->segment);
                    mpad->have_segment = TRUE;
                }
                g_mutex_unlock(&mux->lock);
            }
            if (mpad && mpad->aux) {
                if (!mux->sent_audio_segment) {
                    mux->sent_audio_segment = TRUE;
                    return push_src_audio_event(mux, event);
                }
                gst_event_unref(event);
                return TRUE;
            }
            if (!mux->sent_segment) {
                mux->sent_segment = TRUE;
                return gst_pad_push_event(mux->srcpad, event);
            }
            gst_event_unref(event);
            return TRUE;
        case GST_EVENT_EOS: {
            gboolean all;
            gboolean fallback = FALSE;
            gst_event_unref(event);
            g_mutex_lock(&mux->lock);
            if (mpad) {
                mpad->eos = TRUE;
                if (mux->frame_num_reset_on_eos)
                    mpad->frame_num = 0;
            }
            g_cond_broadcast(&mux->cond); /* wake for this pad's stream EOS */
            all = mux->sinks != NULL;
            for (GList *l = mux->sinks; l; l = l->next)
                if (!((GstNvMuxPad *)l->data)->eos)
                    all = FALSE;
            if (all && !mux->no_pipeline_eos && !mux->all_eos_sent) {
                /* mux_loop flushes the queue and sends EOS after the last
                 * batch. Wait for it so EOS stays serialized with this pad's
                 * data, as before; a stopped loop (flow error) falls back to
                 * sending EOS from here. */
                mux->eos_requested = TRUE;
                g_cond_broadcast(&mux->cond);
                while (!mux->stop && !mux->flushing && !mux->all_eos_sent && mux->loop_alive)
                    g_cond_wait(&mux->cond, &mux->lock);
                if (!mux->all_eos_sent && !mux->loop_alive && !mux->stop && !mux->flushing) {
                    mux->all_eos_sent = TRUE;
                    fallback = TRUE;
                }
            }
            g_mutex_unlock(&mux->lock);
            if (fallback) {
                (void)push_src_audio_event(mux, gst_event_new_eos());
                return gst_pad_push_event(mux->srcpad, gst_event_new_eos());
            }
            return TRUE;
        }
        case GST_EVENT_FLUSH_START:
            g_mutex_lock(&mux->lock);
            mux->flushing = TRUE;
            deferred_events_clear(mux);
            g_cond_broadcast(&mux->cond);
            g_mutex_unlock(&mux->lock);
            (void)push_src_audio_event(mux, gst_event_new_flush_start());
            return gst_pad_push_event(mux->srcpad, event);
        case GST_EVENT_FLUSH_STOP:
            g_mutex_lock(&mux->lock);
            if (mpad && !mux->flushing) {
                /* A FLUSH_STOP without our FLUSH_START flushes one stream:
                 * deepstream_rt_src_add_del sends it into the sink pad of a
                 * source it stops. DS keeps it on that stream
                 * (gst-nvmultistream2/gstnvstreammux.cpp sink_event ->
                 * NvStreamMux::handle_flush_stop, event unreffed). Forwarding
                 * it would drop downstream's segment while the other streams
                 * keep batching. */
                drain_pad_queue(mux->pending, mpad);
                drain_pad_queue(mux->pending_audio, mpad);
                mpad->eos = FALSE;
                g_cond_broadcast(&mux->cond);
                g_mutex_unlock(&mux->lock);
                gst_event_unref(event);
                return TRUE;
            }
            pending_clear(mux);
            mux->flushing = FALSE;
            mux->eos_requested = FALSE;
            mux->sent_segment = FALSE;
            mux->sent_audio_segment = FALSE;
            g_cond_broadcast(&mux->cond);
            g_mutex_unlock(&mux->lock);
            (void)push_src_audio_event(mux, gst_event_new_flush_stop(TRUE));
            return gst_pad_push_event(mux->srcpad, event);
        default:
            return gst_pad_event_default(pad, parent, event);
    }
}

static GstPad *gst_nvstreammux_request_new_pad(GstElement *element, GstPadTemplate *templ,
                                               const gchar *name, const GstCaps *caps)
{
    GstNvStreamMux *mux = GST_NVSTREAMMUX(element);
    guint index = 0;
    gboolean is_audio = FALSE;
    (void)caps;
    if (templ && GST_PAD_TEMPLATE_NAME_TEMPLATE(templ) &&
        g_str_has_prefix(GST_PAD_TEMPLATE_NAME_TEMPLATE(templ), "sink_audio_"))
        is_audio = TRUE;
    if (name) {
        if (sscanf(name, "sink_audio_%u", &index) == 1)
            is_audio = TRUE;
        else if (sscanf(name, "sink_%u", &index) == 1)
            is_audio = FALSE;
        else {
            GST_ERROR_OBJECT(element, "Pad should be named 'sink_%%u' or 'sink_audio_%%u'");
            return NULL;
        }
    }
    else {
        for (GList *l = mux->sinks; l; l = l->next) {
            GstNvMuxPad *p = l->data;
            if (p->aux == is_audio && p->index >= index)
                index = p->index + 1;
        }
    }
    for (GList *l = mux->sinks; l; l = l->next) {
        GstNvMuxPad *p = l->data;
        if (p->aux == is_audio && p->index == index) {
            if (is_audio)
                GST_ERROR_OBJECT(element, "sink_audio_%u already requested", index);
            else
                GST_ERROR_OBJECT(element, "sink_%u already requested", index);
            return NULL;
        }
    }
    gchar *pname =
        is_audio ? g_strdup_printf("sink_audio_%u", index) : g_strdup_printf("sink_%u", index);
    GstPad *pad = gst_pad_new_from_template(templ, pname);
    g_free(pname);
    GstNvMuxPad *mpad = g_new0(GstNvMuxPad, 1);
    mpad->ref = 1;
    mpad->pad = pad;
    mpad->index = index;
    mpad->is_audio = is_audio;
    mpad->aux = is_audio;
    gst_video_info_init(&mpad->info);
    gst_segment_init(&mpad->segment, GST_FORMAT_TIME);
    gst_pad_set_element_private(pad, mpad);
    gst_pad_set_chain_function(pad, GST_DEBUG_FUNCPTR(gst_nvstreammux_chain));
    gst_pad_set_event_function(pad, GST_DEBUG_FUNCPTR(gst_nvstreammux_sink_event));
    gst_pad_set_activatemode_function(pad, GST_DEBUG_FUNCPTR(sink_activate_mode));
    gst_pad_set_active(pad, TRUE);
    mux->sinks = g_list_append(mux->sinks, mpad);
    gst_element_add_pad(element, pad);
    return pad;
}

/* Called under mux->lock. An app may allow pipeline EOS only after
 * natural EOS, or the source bin may remove the last ended pad first. */
static void request_eos_if_drained(GstNvStreamMux *mux)
{
    if (mux->stop || mux->flushing || mux->no_pipeline_eos || mux->all_eos_sent ||
        (!mux->sinks && !mux->sent_stream_start && !mux->sent_audio_stream_start))
        return;
    for (GList *l = mux->sinks; l; l = l->next)
        if (!((GstNvMuxPad *)l->data)->eos)
            return;
    mux->eos_requested = TRUE;
    g_cond_broadcast(&mux->cond);
}

static void gst_nvstreammux_release_pad(GstElement *element, GstPad *pad)
{
    GstNvStreamMux *mux = GST_NVSTREAMMUX(element);
    GstNvMuxPad *mpad = pad_from_gst(pad);
    GstEventType source_event = GST_EVENT_UNKNOWN;
    guint source_id = 0;
    gboolean source_aux = FALSE;
    g_mutex_lock(&mux->lock);
    if (mpad) {
        gint64 end = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
        mpad->released = TRUE; /* a chain blocked on a full queue leaves */
        g_cond_broadcast(&mux->cond);
        /* NvStreamMux::remove_pad: let the pad's queued frames be batched
         * first (at most 5 s, as the fork), and let a batch that holds them
         * finish its push, so a source released on its EOS (nvmultiurisrcbin)
         * loses nothing and its frames leave before the app drops per-source
         * state. Not from the batching thread itself. A pad its owner
         * flushed first (removal on request, see sink_activate_mode) drops
         * them, as a flush does. */
        if (g_thread_self() != mux->loop_thread && !GST_PAD_IS_FLUSHING(pad))
            while (!mux->stop && !mux->flushing && mux->loop_alive && mux->batch_size &&
                   (pad_queued(mux, mpad) > 0 || mpad->inflight > 0))
                if (!g_cond_wait_until(&mux->cond, &mux->lock, end))
                    break;
        drain_pad_queue(mux->pending, mpad);
        drain_pad_queue(mux->pending_audio, mpad);
        if (!mpad->stream_eos_sent && !mux->stop && !mux->flushing) {
            /* Natural EOS keeps the static demux branch; explicit removal of
             * an announced video source retires it. A selected in-flight
             * batch may announce its source just after we drop the lock. */
            if (mpad->eos)
                source_event = (GstEventType)GST_NVEVENT_STREAM_EOS;
            else if (!mpad->aux && (mpad->announced || mpad->inflight))
                source_event = (GstEventType)GST_NVEVENT_PAD_DELETED;
            if (source_event != GST_EVENT_UNKNOWN) {
                mpad->stream_eos_sent = TRUE;
                if (mux->loop_alive) {
                    mpad->deferred_event = source_event;
                    mux->deferred_events = g_list_append(mux->deferred_events, pad_ref(mpad));
                    source_event = GST_EVENT_UNKNOWN;
                }
                else {
                    source_id = mpad->index;
                    source_aux = mpad->aux;
                }
            }
        }
        mux->sinks = g_list_remove(mux->sinks, mpad);
        mux->main_audio = main_carries(mux, NULL, TRUE);
        request_eos_if_drained(mux);
        g_cond_broadcast(&mux->cond);
    }
    g_mutex_unlock(&mux->lock);
    if (source_event == (GstEventType)GST_NVEVENT_PAD_DELETED)
        (void)gst_pad_push_event(mux->srcpad, gst_nvevent_new_pad_deleted(source_id));
    else if (source_event == (GstEventType)GST_NVEVENT_STREAM_EOS) {
        GstEvent *eos = gst_nvevent_new_stream_eos(source_id);
        if (source_aux)
            (void)push_src_audio_event(mux, eos);
        else
            (void)gst_pad_push_event(mux->srcpad, eos);
    }
    /* Deactivation waits for a running chain to return, so mpad is freed
     * only once no chain can still use it. */
    gst_pad_set_active(pad, FALSE);
    pad_unref(mpad);
    gst_element_remove_pad(element, pad);
}

static GstStateChangeReturn gst_nvstreammux_change_state(GstElement *element, GstStateChange trans)
{
    GstNvStreamMux *mux = GST_NVSTREAMMUX(element);
    GstStateChangeReturn ret;
    if (trans == GST_STATE_CHANGE_READY_TO_PAUSED) {
        if (mux->config_pending) {
            (void)apply_config_file(mux);
            mux->config_pending = FALSE;
        }
        g_mutex_lock(&mux->lock);
        mux->rr_have_last = FALSE;
        mux->balanced_have_last = FALSE;
        mux->stop = FALSE;
        mux->flushing = FALSE;
        mux->all_eos_sent = FALSE;
        mux->eos_requested = FALSE;
        mux->got_first_buffer = FALSE;
        mux->pts_offset = 0;
        mux->cur_frame_pts = 0;
        mux->prev_out_pts = GST_CLOCK_TIME_NONE;
        mux->has_peer_latency = FALSE;
        for (GList *l = mux->sinks; l; l = l->next) {
            GstNvMuxPad *p = l->data;
            p->eos = FALSE;
            p->stream_eos_sent = FALSE;
            p->had_buffer = FALSE;
            p->max_queued = 0;
        }
        if (!mux->loop_thread) {
            mux->loop_alive = TRUE;
            mux->flow = GST_FLOW_OK;
            mux->error_posted = FALSE;
        }
        g_mutex_unlock(&mux->lock);
        if (!mux->loop_thread)
            mux->loop_thread = g_thread_new("nvstreammux", mux_loop, mux);
    }
    if (trans == GST_STATE_CHANGE_PAUSED_TO_READY) {
        /* Before the pads deactivate: an EOS handler waiting for mux_loop
         * holds its sink pad's stream lock, which deactivation needs. */
        g_mutex_lock(&mux->lock);
        mux->stop = TRUE;
        g_cond_broadcast(&mux->cond);
        g_mutex_unlock(&mux->lock);
    }
    ret = GST_ELEMENT_CLASS(gst_nvstreammux_parent_class)->change_state(element, trans);
    if (ret == GST_STATE_CHANGE_FAILURE)
        return ret;
    if (trans == GST_STATE_CHANGE_PAUSED_TO_READY) {
        g_mutex_lock(&mux->lock);
        mux->stop = TRUE;
        g_cond_broadcast(&mux->cond);
        g_mutex_unlock(&mux->lock);
        if (mux->loop_thread) {
            g_thread_join(mux->loop_thread);
            mux->loop_thread = NULL;
        }
        g_mutex_lock(&mux->lock);
        pending_clear(mux);
        deferred_events_clear(mux);
        mux->sent_stream_start = FALSE;
        mux->sent_caps = FALSE;
        mux->sent_segment = FALSE;
        mux->sent_audio_stream_start = FALSE;
        mux->sent_audio_caps = FALSE;
        mux->sent_audio_segment = FALSE;
        g_mutex_unlock(&mux->lock);
    }
    return ret;
}

static void gst_nvstreammux_set_property(GObject *obj, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvStreamMux *mux = GST_NVSTREAMMUX(obj);
    switch (prop_id) {
        case PROP_BATCH_SIZE:
            g_mutex_lock(&mux->lock);
            mux->prop_batch_size = g_value_get_uint(value);
            mux->batch_size = mux->prop_batch_size;
            g_cond_broadcast(&mux->cond);
            g_mutex_unlock(&mux->lock);
            break;
        case PROP_BATCHED_PUSH_TIMEOUT:
            mux->timeout_usec = g_value_get_int(value);
            break;
        case PROP_NUM_SURFACES_PER_FRAME:
            mux->num_surfaces_per_frame = g_value_get_uint(value);
            break;
        case PROP_CONFIG_FILE_PATH:
            g_free(mux->config_file_path);
            mux->config_file_path = g_value_dup_string(value);
            (void)apply_config_file(mux);
            /* configure_module runs again before the first batch, so a
             * batch-size property set after this does not beat the file. */
            mux->config_pending = TRUE;
            break;
        case PROP_ATTACH_SYS_TIME_STAMP:
            mux->attach_sys_ts = g_value_get_boolean(value);
            break;
        case PROP_MAX_LATENCY:
            g_mutex_lock(&mux->lock);
            mux->max_latency = g_value_get_uint64(value);
            g_cond_broadcast(&mux->cond);
            g_mutex_unlock(&mux->lock);
            break;
        case PROP_SYNC_INPUTS:
            g_mutex_lock(&mux->lock);
            mux->sync_inputs = g_value_get_boolean(value);
            g_cond_broadcast(&mux->cond);
            g_mutex_unlock(&mux->lock);
            break;
        case PROP_FRAME_NUM_RESET_ON_EOS:
            mux->frame_num_reset_on_eos = g_value_get_boolean(value);
            break;
        case PROP_FRAME_NUM_RESET_ON_STREAM_RESET:
            mux->frame_num_reset_on_stream_reset = g_value_get_boolean(value);
            break;
        case PROP_FRAME_DURATION: {
            guint64 ms = g_value_get_uint64(value);
            mux->frame_duration =
                (ms == GST_CLOCK_TIME_NONE) ? GST_CLOCK_TIME_NONE : (GstClockTime)ms * GST_MSECOND;
            break;
        }
        case PROP_NO_PIPELINE_EOS:
            g_mutex_lock(&mux->lock);
            mux->no_pipeline_eos = g_value_get_boolean(value);
            request_eos_if_drained(mux);
            g_mutex_unlock(&mux->lock);
            break;
        case PROP_WIDTH:
            mux->width = g_value_get_uint(value);
            mux->width_set = TRUE;
            break;
        case PROP_HEIGHT:
            mux->height = g_value_get_uint(value);
            mux->height_set = TRUE;
            break;
        case PROP_LIVE_SOURCE:
            mux->live_source = g_value_get_boolean(value);
            break;
        case PROP_ENABLE_PADDING:
            mux->enable_padding = g_value_get_boolean(value);
            break;
        case PROP_GPU_ID:
            mux->gpu_id = g_value_get_uint(value);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            mux->nvbuf_memory_type = g_value_get_uint(value);
            break;
        case PROP_BUFFER_POOL_SIZE:
            mux->buffer_pool_size = g_value_get_uint(value);
            break;
        case PROP_COMPUTE_HW:
            mux->compute_hw = g_value_get_enum(value);
            break;
        case PROP_INTERPOLATION_METHOD:
            mux->interpolation_method = g_value_get_enum(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvstreammux_get_property(GObject *obj, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvStreamMux *mux = GST_NVSTREAMMUX(obj);
    switch (prop_id) {
        case PROP_BATCH_SIZE:
            g_mutex_lock(&mux->lock);
            g_value_set_uint(value, config_batch_size(mux));
            g_mutex_unlock(&mux->lock);
            break;
        case PROP_BATCHED_PUSH_TIMEOUT:
            g_value_set_int(value, mux->timeout_usec);
            break;
        case PROP_NUM_SURFACES_PER_FRAME:
            g_value_set_uint(value, mux->num_surfaces_per_frame);
            break;
        case PROP_CONFIG_FILE_PATH:
            g_value_set_string(value, mux->config_file_path);
            break;
        case PROP_ATTACH_SYS_TIME_STAMP:
            g_value_set_boolean(value, mux->attach_sys_ts);
            break;
        case PROP_MAX_LATENCY:
            g_value_set_uint64(value, mux->max_latency);
            break;
        case PROP_SYNC_INPUTS:
            g_value_set_boolean(value, mux->sync_inputs);
            break;
        case PROP_FRAME_NUM_RESET_ON_EOS:
            g_value_set_boolean(value, mux->frame_num_reset_on_eos);
            break;
        case PROP_FRAME_NUM_RESET_ON_STREAM_RESET:
            g_value_set_boolean(value, mux->frame_num_reset_on_stream_reset);
            break;
        case PROP_FRAME_DURATION:
            if (mux->frame_duration == GST_CLOCK_TIME_NONE)
                g_value_set_uint64(value, GST_CLOCK_TIME_NONE);
            else
                g_value_set_uint64(value, mux->frame_duration / GST_MSECOND);
            break;
        case PROP_NO_PIPELINE_EOS:
            g_value_set_boolean(value, mux->no_pipeline_eos);
            break;
        case PROP_WIDTH:
            g_value_set_uint(value, mux->width);
            break;
        case PROP_HEIGHT:
            g_value_set_uint(value, mux->height);
            break;
        case PROP_LIVE_SOURCE:
            g_value_set_boolean(value, mux->live_source);
            break;
        case PROP_ENABLE_PADDING:
            g_value_set_boolean(value, mux->enable_padding);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, mux->gpu_id);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            g_value_set_uint(value, mux->nvbuf_memory_type);
            break;
        case PROP_BUFFER_POOL_SIZE:
            g_value_set_uint(value, mux->buffer_pool_size);
            break;
        case PROP_COMPUTE_HW:
            g_value_set_enum(value, mux->compute_hw);
            break;
        case PROP_INTERPOLATION_METHOD:
            g_value_set_enum(value, mux->interpolation_method);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvstreammux_finalize(GObject *obj)
{
    GstNvStreamMux *mux = GST_NVSTREAMMUX(obj);
    if (mux->loop_thread) {
        g_mutex_lock(&mux->lock);
        mux->stop = TRUE;
        g_cond_broadcast(&mux->cond);
        g_mutex_unlock(&mux->lock);
        g_thread_join(mux->loop_thread);
        mux->loop_thread = NULL;
    }
    pending_clear(mux);
    deferred_events_clear(mux);
    if (mux->pending)
        g_queue_free(mux->pending);
    if (mux->pending_audio)
        g_queue_free(mux->pending_audio);
    for (GList *l = mux->sinks; l; l = l->next)
        pad_unref(l->data);
    g_list_free(mux->sinks);
    g_free(mux->config_file_path);
    if (mux->video_pool) {
        gst_buffer_pool_set_active(mux->video_pool, FALSE);
        gst_object_unref(mux->video_pool);
        mux->video_pool = NULL;
    }
    gst_nv_mux_config_clear(&mux->cfg);
    g_mutex_clear(&mux->lock);
    g_cond_clear(&mux->cond);
    G_OBJECT_CLASS(gst_nvstreammux_parent_class)->finalize(obj);
}

static void gst_nvstreammux_class_init(GstNvStreamMuxClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvstreammux_debug, "nvstreammux", 0, "nvstreammux");

    gobject_class->set_property = gst_nvstreammux_set_property;
    gobject_class->get_property = gst_nvstreammux_get_property;
    gobject_class->finalize = gst_nvstreammux_finalize;

    g_object_class_install_property(gobject_class, PROP_BATCH_SIZE,
                                    g_param_spec_uint("batch-size", "Batch Size",
                                                      "Maximum number of buffers in a batch", 0,
                                                      MAX_NVBUFFERS, DEFAULT_BATCH_SIZE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_BATCHED_PUSH_TIMEOUT,
        g_param_spec_int("batched-push-timeout", "Batched Push Timeout",
                         "Timeout in microseconds to wait for batch formation i.e minimum FPS\n"
                         "\t\t\tto push the batch even if the complete batch is not formed.\n"
                         "\t\t\tSet to 33ms (33fps) by default",
                         -1, G_MAXINT, DEFAULT_BATCHED_PUSH_TIMEOUT,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_NUM_SURFACES_PER_FRAME,
        g_param_spec_uint("num-surfaces-per-frame", "Num Surfaces Per Frame",
                          "Number of Surfaces in a frame", 0, MAX_SURFACES, DEFAULT_NUM_SURFACES,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE_PATH,
        g_param_spec_string("config-file-path", "Config File Path",
                            "Path to the configuration file for this instance of nvmultistream",
                            "NULL",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_ATTACH_SYS_TIME_STAMP,
        g_param_spec_boolean(
            "attach-sys-ts", "Set system timestamp as ntp timestamp",
            "If set to TRUE, system timestamp will be attached as ntp timestamp.\n"
            "\t\t\tIf set to FALSE, ntp timestamp from rtspsrc, if available, will be attached.",
            DEFAULT_ATTACH_SYS_TIME_STAMP, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_MAX_LATENCY,
        g_param_spec_uint64("max-latency", "maximum lantency",
                            "Additional latency in live mode to allow upstream to take longer to "
                            "produce buffers for the current position (in nanoseconds)",
                            0, G_MAXUINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SYNC_INPUTS,
        g_param_spec_boolean("sync-inputs", "Synchronize Inputs",
                             "Boolean property to force sychronization of input frames.", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_FRAME_NUM_RESET_ON_EOS,
        g_param_spec_boolean("frame-num-reset-on-eos", "Frame Number Reset on EOS",
                             "Reset frame numbers to 0 for a source from which EOS is received. "
                             "(For debugging purpose only)",
                             FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_FRAME_NUM_RESET_ON_STREAM_RESET,
        g_param_spec_boolean(
            "frame-num-reset-on-stream-reset", "Frame Number Reset on stream reset",
            "Reset frame numbers to 0 for a source which needs to be reset. (For debugging "
            "purpose only)\n"
            "Needs to be paired with tracking-id-reset-mode=1 in the tracker config.",
            FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_FRAME_DURATION,
        g_param_spec_uint64(
            "frame-duration", "Frame duration",
            "Duration of input frames in milliseconds for use in NTP timestamp correction based "
            "on frame rate.\n"
            "\t\t\tIf set to 0, frame duration is inferred automatically from PTS values.\n"
            "\t\t\tIf set to -1, disables frame rate based NTP timestamp correction (default).",
            0, G_MAXUINT64, DEFAULT_FRAME_DURATION, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_NO_PIPELINE_EOS,
        g_param_spec_boolean("drop-pipeline-eos", "No Pipeline EOS",
                             "Boolean property so that EOS is not propagated downstream when all "
                             "sink pads are at EOS. (Experimental)",
                             DEFAULT_NO_PIPELINE_EOS, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    /* Classic-era / Savant width+height: fields exist on the fork muxer with
     * these defaults but are not installed as GObject props in nvmultistream2. */
    g_object_class_install_property(
        gobject_class, PROP_WIDTH,
        g_param_spec_uint("width", "Width", "Width of batched output frames", 0, G_MAXUINT,
                          DEFAULT_WIDTH, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_HEIGHT,
        g_param_spec_uint("height", "Height", "Height of batched output frames", 0, G_MAXUINT,
                          DEFAULT_HEIGHT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_LIVE_SOURCE,
        g_param_spec_boolean("live-source", "Live Source",
                             "Use the last live input PTS for the output batch",
                             DEFAULT_LIVE_SOURCE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ENABLE_PADDING,
        g_param_spec_boolean("enable-padding", "Enable Padding",
                             "Preserve input aspect ratio with black borders",
                             DEFAULT_ENABLE_PADDING, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_GPU_ID,
        g_param_spec_uint("gpu-id", "GPU ID", "Device for output surface allocation", 0, G_MAXUINT,
                          DEFAULT_GPU_ID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_NVBUF_MEMORY_TYPE,
        g_param_spec_uint("nvbuf-memory-type", "NvBuf Memory Type",
                          "Output NvBufSurface memory type", 0, 4, DEFAULT_NVBUF_MEMORY_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_BUFFER_POOL_SIZE,
        g_param_spec_uint("buffer-pool-size", "Buffer Pool Size",
                          "Maximum number of reusable output surfaces", 1, G_MAXUINT,
                          DEFAULT_BUFFER_POOL_SIZE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_COMPUTE_HW,
        g_param_spec_enum("compute-hw", "Compute Hardware",
                          "Compute backend (VIC is accepted and mapped to HIP/host)",
                          mux_compute_hw_get_type(), DEFAULT_COMPUTE_HW,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_INTERPOLATION_METHOD,
        g_param_spec_enum("interpolation-method", "Interpolation Method",
                          "Scaling interpolation filter", mux_interpolation_get_type(),
                          DEFAULT_INTERPOLATION_METHOD,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));

    gst_element_class_set_static_metadata(element_class, "Stream multiplexer", "Generic",
                                          "N-to-1 pipe stream multiplexing",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);
    gst_element_class_add_static_pad_template(element_class, &sink_audio_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_audio_tmpl);
    element_class->request_new_pad = GST_DEBUG_FUNCPTR(gst_nvstreammux_request_new_pad);
    element_class->release_pad = GST_DEBUG_FUNCPTR(gst_nvstreammux_release_pad);
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nvstreammux_change_state);
}

static void gst_nvstreammux_init(GstNvStreamMux *mux)
{
    g_mutex_init(&mux->lock);
    g_cond_init(&mux->cond);
    mux->pending = g_queue_new();
    mux->pending_audio = g_queue_new();
    mux->batch_size = DEFAULT_BATCH_SIZE;
    mux->prop_batch_size = DEFAULT_BATCH_SIZE;
    mux->timeout_usec = DEFAULT_BATCHED_PUSH_TIMEOUT;
    mux->num_surfaces_per_frame = DEFAULT_NUM_SURFACES;
    mux->attach_sys_ts = DEFAULT_ATTACH_SYS_TIME_STAMP;
    mux->frame_duration = DEFAULT_FRAME_DURATION;
    mux->no_pipeline_eos = DEFAULT_NO_PIPELINE_EOS;
    mux->width = DEFAULT_WIDTH;
    mux->height = DEFAULT_HEIGHT;
    mux->width_set = FALSE;
    mux->height_set = FALSE;
    mux->live_source = DEFAULT_LIVE_SOURCE;
    mux->enable_padding = DEFAULT_ENABLE_PADDING;
    mux->gpu_id = DEFAULT_GPU_ID;
    mux->nvbuf_memory_type = DEFAULT_NVBUF_MEMORY_TYPE;
    mux->buffer_pool_size = DEFAULT_BUFFER_POOL_SIZE;
    mux->compute_hw = DEFAULT_COMPUTE_HW;
    mux->interpolation_method = DEFAULT_INTERPOLATION_METHOD;
    mux->video_pool = NULL;
    mux->video_pool_format = GST_VIDEO_FORMAT_UNKNOWN;
    mux->video_pool_width = 0;
    mux->video_pool_height = 0;
    mux->prev_out_pts = GST_CLOCK_TIME_NONE;
    mux->sync_wake_us = G_MAXINT64;
    gst_video_info_init(&mux->out_info);
    mux->srcpad = gst_pad_new_from_static_template(&src_tmpl, "src");
    gst_pad_use_fixed_caps(mux->srcpad);
    gst_element_add_pad(GST_ELEMENT(mux), mux->srcpad);
    mux->src_audio = gst_pad_new_from_static_template(&src_audio_tmpl, "src_audio");
    gst_pad_use_fixed_caps(mux->src_audio);
    gst_element_add_pad(GST_ELEMENT(mux), mux->src_audio);
}

gboolean gst_nvstreammux_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvstreammux", GST_RANK_PRIMARY, GST_TYPE_NVSTREAMMUX);
}

gboolean gst_nvmultistream_register(GstPlugin *plugin)
{
    return gst_nvstreammux_register(plugin) && gst_nvstreamdemux_register(plugin);
}
