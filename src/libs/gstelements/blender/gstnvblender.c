/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvblender — clean-room two-sink RGBA alpha blender. libnvblender.so is
 * CLOSED-SET; this does not read that binary. Host mix always; HIP D2D when
 * both inputs carry CUDA_DEVICE NvBufSurface on qdata "nvbufsurface".
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvblender.h"
#include "blender_hip.h"

#include "nvbufsurface.h"

#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_GPU_ID 0
#define DEFAULT_ALPHA 0.5f
#define DEFAULT_NVBUF_MEMORY_TYPE 0
#define MAX_PENDING_FRAMES 64

#define FORMATS "RGBA"

struct _GstNvBlender {
    GstElement parent;
    GstPad *sink0;
    GstPad *sink1;
    GstPad *src;
    GQueue buf0;
    GQueue buf1;
    GstVideoInfo info0;
    GstVideoInfo info1;
    gboolean have_caps0;
    gboolean have_caps1;
    gboolean eos0;
    gboolean eos1;
    gboolean sent_start;
    gboolean sent_caps;
    gboolean sent_segment;
    gboolean flushing0;
    gboolean flushing1;
    gboolean source_flushing;
    GMutex lock;
    GMutex process_lock;
    GMutex flush_lock;
    guint gpu_id;
    gfloat alpha;
    gint nvbuf_memory_type;
};

enum { PROP_0, PROP_GPU_ID, PROP_ALPHA, PROP_NVBUF_MEMORY_TYPE };

static GstStaticPadTemplate sink0_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink_0", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                                            "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                                            "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate sink1_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink_1", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                                            "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                                            "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                                            "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                                            "framerate=(fraction)[ 0/1, MAX ]"));

G_DEFINE_TYPE(GstNvBlender, gst_nvblender, GST_TYPE_ELEMENT);

#define GST_CAT_DEFAULT gst_nvblender_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvblender_debug);

static GType nvbuf_memory_type_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "Default memory (cuda-device on dGPU)", "nvbuf-mem-default"},
        {1, "Pinned/Host CUDA memory", "nvbuf-mem-cuda-pinned"},
        {2, "Device CUDA memory", "nvbuf-mem-cuda-device"},
        {3, "Unified CUDA memory", "nvbuf-mem-cuda-unified"},
        {4, "Surface array memory (Jetson)", "nvbuf-mem-surface-array"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvBlenderBufMemoryType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static NvBufSurface *peek_surf(GstBuffer *buf)
{
    if (!buf)
        return NULL;
    return (NvBufSurface *)gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                     g_quark_from_static_string("nvbufsurface"));
}

static guint8 alpha_u8(gfloat a)
{
    if (a <= 0.0f)
        return 0;
    if (a >= 1.0f)
        return 255;
    return (guint8)(a * 255.0f + 0.5f);
}

static void host_blend(GstVideoFrame *fa, GstVideoFrame *fb, GstVideoFrame *fd, guint8 alpha)
{
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(fd);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(fd);
    gint x, y;
    guint8 ia = (guint8)(255 - alpha);
    guint8 *pa = GST_VIDEO_FRAME_PLANE_DATA(fa, 0);
    guint8 *pb = GST_VIDEO_FRAME_PLANE_DATA(fb, 0);
    guint8 *pd = GST_VIDEO_FRAME_PLANE_DATA(fd, 0);
    gint ap = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(fa, 0);
    gint bp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(fb, 0);
    gint dp = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(fd, 0);
    if (!pa || !pb || !pd)
        return;
    if (w > (gint)GST_VIDEO_FRAME_WIDTH(fa))
        w = (gint)GST_VIDEO_FRAME_WIDTH(fa);
    if (w > (gint)GST_VIDEO_FRAME_WIDTH(fb))
        w = (gint)GST_VIDEO_FRAME_WIDTH(fb);
    if (h > (gint)GST_VIDEO_FRAME_HEIGHT(fa))
        h = (gint)GST_VIDEO_FRAME_HEIGHT(fa);
    if (h > (gint)GST_VIDEO_FRAME_HEIGHT(fb))
        h = (gint)GST_VIDEO_FRAME_HEIGHT(fb);
    for (y = 0; y < h; y++) {
        guint8 *ra = pa + y * ap;
        guint8 *rb = pb + y * bp;
        guint8 *rd = pd + y * dp;
        for (x = 0; x < w; x++) {
            guint8 *a = ra + x * 4;
            guint8 *b = rb + x * 4;
            guint8 *d = rd + x * 4;
            d[0] = (guint8)(((guint)a[0] * alpha + (guint)b[0] * ia) / 255u);
            d[1] = (guint8)(((guint)a[1] * alpha + (guint)b[1] * ia) / 255u);
            d[2] = (guint8)(((guint)a[2] * alpha + (guint)b[2] * ia) / 255u);
            d[3] = (guint8)(((guint)a[3] * alpha + (guint)b[3] * ia) / 255u);
        }
    }
}

static gboolean ensure_src_started(GstNvBlender *self, const GstVideoInfo *vi)
{
    if (!self->sent_start) {
        if (!gst_pad_push_event(self->src, gst_event_new_stream_start("nvblender")))
            return FALSE;
        self->sent_start = TRUE;
    }
    if (!self->sent_caps) {
        GstCaps *caps = gst_video_info_to_caps(vi);
        gboolean ok = gst_pad_push_event(self->src, gst_event_new_caps(caps));
        gst_caps_unref(caps);
        if (!ok)
            return FALSE;
        self->sent_caps = TRUE;
    }
    if (!self->sent_segment) {
        GstSegment seg;
        gst_segment_init(&seg, GST_FORMAT_TIME);
        if (!gst_pad_push_event(self->src, gst_event_new_segment(&seg)))
            return FALSE;
        self->sent_segment = TRUE;
    }
    return TRUE;
}

static GstBuffer *blend_pair(GstBuffer *a, GstBuffer *b, const GstVideoInfo *vi, gfloat alpha_value,
                             guint gpu_id)
{
    GstVideoFrame fa, fb, fd;
    GstBuffer *out;
    NvBufSurface *sa, *sb;
    guint8 alpha = alpha_u8(alpha_value);
    gint w, h;
    gboolean hip = FALSE;

    w = GST_VIDEO_INFO_WIDTH(vi);
    h = GST_VIDEO_INFO_HEIGHT(vi);
    out = gst_buffer_new_allocate(NULL, vi->size, NULL);
    if (!out)
        return NULL;
    gst_buffer_copy_into(out, a, GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
    gst_buffer_add_video_meta(out, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);

    if (!gst_video_frame_map(&fd, vi, out, GST_MAP_WRITE)) {
        gst_buffer_unref(out);
        return NULL;
    }
    sa = peek_surf(a);
    sb = peek_surf(b);
    if ((sa && sa->memType == NVBUF_MEM_CUDA_DEVICE) ||
        (sb && sb->memType == NVBUF_MEM_CUDA_DEVICE)) {
        if (sa && sb && sa->memType == NVBUF_MEM_CUDA_DEVICE &&
            sb->memType == NVBUF_MEM_CUDA_DEVICE)
            hip = gst_nv_blender_hip_blend(sa, sb, GST_VIDEO_FRAME_PLANE_DATA(&fd, 0),
                                           (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&fd, 0), w, h, alpha,
                                           gpu_id);
        if (!hip) {
            /* A CUDA_DEVICE surface's host buffer need not contain pixels.
             * Returning its placeholder as a blend would silently corrupt
             * the output after an unsupported shape or HIP failure. */
            gst_video_frame_unmap(&fd);
            gst_buffer_unref(out);
            return NULL;
        }
    }
    if (!hip) {
        gboolean ma, mb;
        memset(&fa, 0, sizeof(fa));
        memset(&fb, 0, sizeof(fb));
        ma = gst_video_frame_map(&fa, vi, a, GST_MAP_READ);
        mb = ma && gst_video_frame_map(&fb, vi, b, GST_MAP_READ);
        if (!mb) {
            GST_WARNING("cannot map input pair at %dx%d (buffers %zu/%zu bytes)", w, h,
                        gst_buffer_get_size(a), gst_buffer_get_size(b));
            if (ma)
                gst_video_frame_unmap(&fa);
            gst_video_frame_unmap(&fd);
            gst_buffer_unref(out);
            return NULL;
        }
        host_blend(&fa, &fb, &fd, alpha);
        gst_video_frame_unmap(&fa);
        gst_video_frame_unmap(&fb);
    }
    gst_video_frame_unmap(&fd);
    return out;
}

static GstFlowReturn gst_nvblender_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GstNvBlender *self = GST_NVBLENDER(parent);
    GstBuffer *a, *b;
    GstVideoInfo vi;
    gfloat alpha_value;
    guint gpu_id;
    GstBuffer *out;
    GstFlowReturn flow = GST_FLOW_OK;
    GQueue *pending;

    /* A producer may run ahead of the other. Queue frames in input order and
     * serialize output so two streaming threads cannot reverse paired frames. */
    g_mutex_lock(&self->process_lock);
    g_mutex_lock(&self->lock);
    if (self->flushing0 || self->flushing1) {
        g_mutex_unlock(&self->lock);
        g_mutex_unlock(&self->process_lock);
        gst_buffer_unref(buf);
        return GST_FLOW_FLUSHING;
    }
    pending = pad == self->sink0 ? &self->buf0 : &self->buf1;
    if (pending->length >= MAX_PENDING_FRAMES) {
        GST_WARNING_OBJECT(self, "peer stalled with %u pending frames", pending->length);
        g_mutex_unlock(&self->lock);
        g_mutex_unlock(&self->process_lock);
        gst_buffer_unref(buf);
        return GST_FLOW_ERROR;
    }
    g_queue_push_tail(pending, buf);
    while (!g_queue_is_empty(&self->buf0) && !g_queue_is_empty(&self->buf1) && self->have_caps0 &&
           self->have_caps1 &&
           GST_VIDEO_INFO_WIDTH(&self->info0) == GST_VIDEO_INFO_WIDTH(&self->info1) &&
           GST_VIDEO_INFO_HEIGHT(&self->info0) == GST_VIDEO_INFO_HEIGHT(&self->info1)) {
        GstBuffer *head0 = g_queue_peek_head(&self->buf0);
        GstBuffer *head1 = g_queue_peek_head(&self->buf1);
        GstClockTime pts0 = GST_BUFFER_PTS(head0);
        GstClockTime pts1 = GST_BUFFER_PTS(head1);
        if (GST_CLOCK_TIME_IS_VALID(pts0) && GST_CLOCK_TIME_IS_VALID(pts1)) {
            GstClockTime delta = pts0 > pts1 ? pts0 - pts1 : pts1 - pts0;
            GstClockTime tolerance = 0;
            if (GST_CLOCK_TIME_IS_VALID(GST_BUFFER_DURATION(head0)) &&
                GST_CLOCK_TIME_IS_VALID(GST_BUFFER_DURATION(head1)))
                tolerance = MIN(GST_BUFFER_DURATION(head0), GST_BUFFER_DURATION(head1)) / 2;
            else if (GST_VIDEO_INFO_FPS_N(&self->info0) > 0)
                tolerance = gst_util_uint64_scale(GST_SECOND, GST_VIDEO_INFO_FPS_D(&self->info0),
                                                  GST_VIDEO_INFO_FPS_N(&self->info0)) /
                            2;
            if (delta > tolerance) {
                GQueue *older = pts0 < pts1 ? &self->buf0 : &self->buf1;
                GST_DEBUG_OBJECT(self, "dropping unmatched frame at %" GST_TIME_FORMAT,
                                 GST_TIME_ARGS(pts0 < pts1 ? pts0 : pts1));
                gst_buffer_unref(g_queue_pop_head(older));
                continue;
            }
        }
        a = g_queue_pop_head(&self->buf0);
        b = g_queue_pop_head(&self->buf1);
        vi = self->have_caps0 ? self->info0 : self->info1;
        alpha_value = self->alpha;
        gpu_id = self->gpu_id;
        GST_DEBUG_OBJECT(self, "pair at %dx%d (buffers %zu/%zu bytes)", GST_VIDEO_INFO_WIDTH(&vi),
                         GST_VIDEO_INFO_HEIGHT(&vi), gst_buffer_get_size(a),
                         gst_buffer_get_size(b));
        g_mutex_unlock(&self->lock);
        if (!ensure_src_started(self, &vi)) {
            GST_WARNING_OBJECT(self, "failed to send source stream events");
            flow = GST_FLOW_ERROR;
            goto pair_done;
        }
        out = blend_pair(a, b, &vi, alpha_value, gpu_id);
        if (!out) {
            GST_WARNING_OBJECT(self, "blend failed");
            flow = GST_FLOW_ERROR;
            goto pair_done;
        }
        flow = gst_pad_push(self->src, out);
        if (flow != GST_FLOW_OK)
            GST_WARNING_OBJECT(self, "source push returned %s", gst_flow_get_name(flow));
    pair_done:
        gst_buffer_unref(a);
        gst_buffer_unref(b);
        if (flow != GST_FLOW_OK) {
            g_mutex_lock(&self->lock);
            break;
        }
        g_mutex_lock(&self->lock);
    }
    g_mutex_unlock(&self->lock);
    g_mutex_unlock(&self->process_lock);
    return flow;
}

static gboolean gst_nvblender_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GstNvBlender *self = GST_NVBLENDER(parent);
    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_CAPS: {
            GstCaps *caps = NULL;
            GstVideoInfo next;
            GstVideoInfo *info = (pad == self->sink0) ? &self->info0 : &self->info1;
            gboolean *have = (pad == self->sink0) ? &self->have_caps0 : &self->have_caps1;
            gst_event_parse_caps(event, &caps);
            if (!caps || !gst_video_info_from_caps(&next, caps) ||
                GST_VIDEO_INFO_FORMAT(&next) != GST_VIDEO_FORMAT_RGBA) {
                gst_event_unref(event);
                return FALSE;
            }
            g_mutex_lock(&self->process_lock);
            g_mutex_lock(&self->lock);
            if (*have && (GST_VIDEO_INFO_WIDTH(info) != GST_VIDEO_INFO_WIDTH(&next) ||
                          GST_VIDEO_INFO_HEIGHT(info) != GST_VIDEO_INFO_HEIGHT(&next) ||
                          GST_VIDEO_INFO_FPS_N(info) != GST_VIDEO_INFO_FPS_N(&next) ||
                          GST_VIDEO_INFO_FPS_D(info) != GST_VIDEO_INFO_FPS_D(&next))) {
                if (self->sent_caps) {
                    g_queue_clear_full(&self->buf0, (GDestroyNotify)gst_buffer_unref);
                    g_queue_clear_full(&self->buf1, (GDestroyNotify)gst_buffer_unref);
                }
                else {
                    GQueue *pending = pad == self->sink0 ? &self->buf0 : &self->buf1;
                    g_queue_clear_full(pending, (GDestroyNotify)gst_buffer_unref);
                }
                self->sent_caps = FALSE;
            }
            *info = next;
            *have = TRUE;
            GST_DEBUG_OBJECT(self, "caps sink_%d %dx%d; pending %u/%u; source caps %s",
                             pad == self->sink0 ? 0 : 1, GST_VIDEO_INFO_WIDTH(&next),
                             GST_VIDEO_INFO_HEIGHT(&next), self->buf0.length, self->buf1.length,
                             self->sent_caps ? "sent" : "pending");
            g_mutex_unlock(&self->lock);
            g_mutex_unlock(&self->process_lock);
            gst_event_unref(event);
            return TRUE;
        }
        case GST_EVENT_EOS: {
            gboolean both;
            g_mutex_lock(&self->lock);
            if (pad == self->sink0)
                self->eos0 = TRUE;
            else
                self->eos1 = TRUE;
            both = self->eos0 && self->eos1;
            g_mutex_unlock(&self->lock);
            gst_event_unref(event);
            if (both)
                return gst_pad_push_event(self->src, gst_event_new_eos());
            return TRUE;
        }
        case GST_EVENT_FLUSH_START: {
            gboolean forward;
            /* START must interrupt an in-flight source push, so it cannot
             * wait for process_lock. Serialize its downstream event with
             * STOP using a separate lock instead. */
            g_mutex_lock(&self->flush_lock);
            g_mutex_lock(&self->lock);
            if (pad == self->sink0)
                self->flushing0 = TRUE;
            else
                self->flushing1 = TRUE;
            forward = !self->source_flushing;
            self->source_flushing = TRUE;
            g_mutex_unlock(&self->lock);
            gst_event_unref(event);
            gboolean ok = !forward || gst_pad_push_event(self->src, gst_event_new_flush_start());
            g_mutex_unlock(&self->flush_lock);
            return ok;
        }
        case GST_EVENT_FLUSH_STOP: {
            gboolean forward;
            g_mutex_lock(&self->process_lock);
            g_mutex_lock(&self->flush_lock);
            g_mutex_lock(&self->lock);
            g_queue_clear_full(&self->buf0, (GDestroyNotify)gst_buffer_unref);
            g_queue_clear_full(&self->buf1, (GDestroyNotify)gst_buffer_unref);
            self->eos0 = self->eos1 = FALSE;
            self->sent_segment = FALSE;
            if (pad == self->sink0)
                self->flushing0 = FALSE;
            else
                self->flushing1 = FALSE;
            forward = self->source_flushing && !self->flushing0 && !self->flushing1;
            if (forward)
                self->source_flushing = FALSE;
            g_mutex_unlock(&self->lock);
            gst_event_unref(event);
            if (forward) {
                gboolean ok = gst_pad_push_event(self->src, gst_event_new_flush_stop(TRUE));
                g_mutex_unlock(&self->flush_lock);
                g_mutex_unlock(&self->process_lock);
                return ok;
            }
            g_mutex_unlock(&self->flush_lock);
            g_mutex_unlock(&self->process_lock);
            return TRUE;
        }
        case GST_EVENT_STREAM_START:
        case GST_EVENT_SEGMENT:
            gst_event_unref(event);
            return TRUE;
        default:
            return gst_pad_event_default(pad, parent, event);
    }
}

static gboolean gst_nvblender_sink_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    if (GST_QUERY_TYPE(query) == GST_QUERY_CAPS) {
        GstCaps *caps = gst_pad_get_pad_template_caps(pad);
        gst_query_set_caps_result(query, caps);
        gst_caps_unref(caps);
        return TRUE;
    }
    return gst_pad_query_default(pad, parent, query);
}

static gboolean gst_nvblender_src_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    if (GST_QUERY_TYPE(query) == GST_QUERY_CAPS) {
        GstCaps *caps = gst_pad_get_pad_template_caps(pad);
        gst_query_set_caps_result(query, caps);
        gst_caps_unref(caps);
        return TRUE;
    }
    return gst_pad_query_default(pad, parent, query);
}

static void gst_nvblender_set_property(GObject *object, guint prop_id, const GValue *value,
                                       GParamSpec *pspec)
{
    GstNvBlender *self = GST_NVBLENDER(object);
    g_mutex_lock(&self->lock);
    switch (prop_id) {
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_ALPHA:
            self->alpha = g_value_get_float(value);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            self->nvbuf_memory_type = g_value_get_enum(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
    g_mutex_unlock(&self->lock);
}

static void gst_nvblender_get_property(GObject *object, guint prop_id, GValue *value,
                                       GParamSpec *pspec)
{
    GstNvBlender *self = GST_NVBLENDER(object);
    g_mutex_lock(&self->lock);
    switch (prop_id) {
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_ALPHA:
            g_value_set_float(value, self->alpha);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            g_value_set_enum(value, self->nvbuf_memory_type);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
    g_mutex_unlock(&self->lock);
}

static void gst_nvblender_finalize(GObject *object)
{
    GstNvBlender *self = GST_NVBLENDER(object);
    g_queue_clear_full(&self->buf0, (GDestroyNotify)gst_buffer_unref);
    g_queue_clear_full(&self->buf1, (GDestroyNotify)gst_buffer_unref);
    g_mutex_clear(&self->lock);
    g_mutex_clear(&self->process_lock);
    g_mutex_clear(&self->flush_lock);
    G_OBJECT_CLASS(gst_nvblender_parent_class)->finalize(object);
}

static GstStateChangeReturn gst_nvblender_change_state(GstElement *element,
                                                       GstStateChange transition)
{
    GstNvBlender *self = GST_NVBLENDER(element);
    GstStateChangeReturn result =
        GST_ELEMENT_CLASS(gst_nvblender_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_PAUSED_TO_READY) {
        g_mutex_lock(&self->process_lock);
        g_mutex_lock(&self->flush_lock);
        g_mutex_lock(&self->lock);
        g_queue_clear_full(&self->buf0, (GDestroyNotify)gst_buffer_unref);
        g_queue_clear_full(&self->buf1, (GDestroyNotify)gst_buffer_unref);
        self->have_caps0 = self->have_caps1 = FALSE;
        self->eos0 = self->eos1 = FALSE;
        self->sent_start = self->sent_caps = self->sent_segment = FALSE;
        self->flushing0 = self->flushing1 = self->source_flushing = FALSE;
        gst_video_info_init(&self->info0);
        gst_video_info_init(&self->info1);
        g_mutex_unlock(&self->lock);
        g_mutex_unlock(&self->flush_lock);
        g_mutex_unlock(&self->process_lock);
    }
    return result;
}

static void gst_nvblender_class_init(GstNvBlenderClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvblender_debug, "nvblender", 0, "nvblender");

    gobject_class->set_property = gst_nvblender_set_property;
    gobject_class->get_property = gst_nvblender_get_property;
    gobject_class->finalize = gst_nvblender_finalize;
    element_class->change_state = gst_nvblender_change_state;

    g_object_class_install_property(gobject_class, PROP_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU device ID", 0,
                                                      G_MAXUINT, DEFAULT_GPU_ID,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ALPHA,
        g_param_spec_float("alpha", "alpha", "Blend weight of sink_0 in [0,1]; sink_1 gets 1-alpha",
                           0.0f, 1.0f, DEFAULT_ALPHA, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_NVBUF_MEMORY_TYPE,
        g_param_spec_enum("nvbuf-memory-type", "nvbuf-memory-type",
                          "Type of NvBufSurface allocated (stored; host path ignores)",
                          nvbuf_memory_type_get_type(), DEFAULT_NVBUF_MEMORY_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_set_static_metadata(element_class, "NvBlender", "Filter/Video/Compositor",
                                          "DeepStream-compatible two-input RGBA alpha blender",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink0_tmpl);
    gst_element_class_add_static_pad_template(element_class, &sink1_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);
}

static void gst_nvblender_init(GstNvBlender *self)
{
    self->gpu_id = DEFAULT_GPU_ID;
    self->alpha = DEFAULT_ALPHA;
    self->nvbuf_memory_type = DEFAULT_NVBUF_MEMORY_TYPE;
    gst_video_info_init(&self->info0);
    gst_video_info_init(&self->info1);
    g_mutex_init(&self->lock);
    g_mutex_init(&self->process_lock);
    g_mutex_init(&self->flush_lock);
    g_queue_init(&self->buf0);
    g_queue_init(&self->buf1);

    self->sink0 = gst_pad_new_from_static_template(&sink0_tmpl, "sink_0");
    gst_pad_set_chain_function(self->sink0, GST_DEBUG_FUNCPTR(gst_nvblender_chain));
    gst_pad_set_event_function(self->sink0, GST_DEBUG_FUNCPTR(gst_nvblender_sink_event));
    gst_pad_set_query_function(self->sink0, GST_DEBUG_FUNCPTR(gst_nvblender_sink_query));
    gst_element_add_pad(GST_ELEMENT(self), self->sink0);

    self->sink1 = gst_pad_new_from_static_template(&sink1_tmpl, "sink_1");
    gst_pad_set_chain_function(self->sink1, GST_DEBUG_FUNCPTR(gst_nvblender_chain));
    gst_pad_set_event_function(self->sink1, GST_DEBUG_FUNCPTR(gst_nvblender_sink_event));
    gst_pad_set_query_function(self->sink1, GST_DEBUG_FUNCPTR(gst_nvblender_sink_query));
    gst_element_add_pad(GST_ELEMENT(self), self->sink1);

    self->src = gst_pad_new_from_static_template(&src_tmpl, "src");
    gst_pad_set_query_function(self->src, GST_DEBUG_FUNCPTR(gst_nvblender_src_query));
    gst_element_add_pad(GST_ELEMENT(self), self->src);
}

gboolean gst_nvblender_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvblender", GST_RANK_PRIMARY, GST_TYPE_NVBLENDER);
}
