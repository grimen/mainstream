/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Nvstreamdemux contract tests (DS 9.1 parity remainder).
 *
 * Written before the implementation. The expected behaviour comes from the Apache-2.0 fork
 * source src/gst-plugins/gst-nvmultistream2/gstnvstreamdemux.cpp (read as a contract, not
 * copied) and from the open headers includes/nvbufaudio.h, includes/gst-nvevent.h
 * (event type ids), includes/gstnvdsmeta.h and includes/nvds_latency_meta.h:
 *
 *  - element metadata and pad templates (video NVMM + audio/x-raw(memory:NVMM) sink,
 *    audio/x-raw on src_%u)                                    class_init, templates
 *  - one STREAM_START per src pad, "unique-stream-id-<idx>", before CAPS;
 *    upstream STREAM_START is not forwarded                    set_src_pad_caps
 *  - GST_NVEVENT_UPDATE_CAPS ("stream-id", "width-val", "height-val", "stream-id-str")
 *    sets that pad's caps with batch-size=1                    sink_event
 *  - PAD_ADDED / PAD_DELETED / TAG are consumed                sink_event
 *  - caps field num-surfaces-per-frame groups N surfaces       create_shared_mem_buf
 *  - out PTS = frame_meta->buf_pts                             sink_chain_cuda_batch
 *  - a failing branch does not stop the other streams          sink_chain_cuda_batch
 *  - NVDS_BUFFER_GST_AS_FRAME_USER_META moves GstMetas onto the output buffer
 *    and leaves the output frame meta                          move_gst_meta
 *  - NVDS_LATENCY_MEASUREMENT_META with the same (source, frame_num) is copied
 *    through copy_func(user_meta, NULL)                        create_shared_mem_buf
 *  - an NvBufAudio batch is split by sourceId, zero-copy, PTS=bufPts,
 *    DURATION=duration, caps without memory:NVMM               sink_chain_audio_batch
 *
 * The following are mainstream choices, recorded in PORTING-NOTES and needed because our
 * nvstreammux emits no per-stream nvevents:
 *  - a src pad requested after the caps event still gets stream-start/caps/segment before
 *    its first buffer
 *  - a plain EOS reaches every src pad
 */
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include "gstnvstreammux.h"
#include "gstnvstreamdemux.h"
#include "mux_blit.h"
#include "gstnvdsmeta.h"
#include "gst-nvevent.h"
#include "nvbufaudio.h"
#include "nvbufsurface.h"
#include "nvds_latency_meta.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---------------------------------------------------------------- harness */

#define MAX_EVENTS 64

typedef struct {
    GAsyncQueue *q;
    GstFlowReturn ret;
    GstEventType events[MAX_EVENTS];
    gint n_events;
} RecvCtx;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    g_async_queue_push(ctx->q, buf);
    return ctx->ret;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    if (ctx->n_events < MAX_EVENTS)
        ctx->events[ctx->n_events++] = GST_EVENT_TYPE(event);
    gst_event_unref(event);
    return TRUE;
}

/* The receiver stands in for any downstream element: it accepts every caps, including a
 * renegotiation after update-caps. */
static gboolean recv_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    if (GST_QUERY_TYPE(query) == GST_QUERY_ACCEPT_CAPS) {
        gst_query_set_accept_caps_result(query, TRUE);
        return TRUE;
    }
    return gst_pad_query_default(pad, parent, query);
}

static void ctx_init(RecvCtx *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->q = g_async_queue_new();
    ctx->ret = GST_FLOW_OK;
}

static void ctx_clear(RecvCtx *ctx)
{
    GstBuffer *b;
    while ((b = g_async_queue_try_pop(ctx->q)) != NULL)
        gst_buffer_unref(b);
    g_async_queue_unref(ctx->q);
}

static gint ctx_count(const RecvCtx *ctx, GstEventType t)
{
    gint n = 0;
    for (gint i = 0; i < ctx->n_events; i++)
        if (ctx->events[i] == t)
            n++;
    return n;
}

static gint ctx_first(const RecvCtx *ctx, GstEventType t)
{
    for (gint i = 0; i < ctx->n_events; i++)
        if (ctx->events[i] == t)
            return i;
    return -1;
}

static GstPad *make_recv_pad(RecvCtx *ctx)
{
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(pad, ctx);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_query_function(pad, recv_query);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstPad *make_push_pad(void)
{
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static void drop_pad(GstPad *pad)
{
    if (!pad)
        return;
    gst_pad_set_active(pad, FALSE);
    gst_object_unref(pad);
}

typedef struct {
    GstElement *demux;
    GstPad *push;
    GstPad *dsink;
} Rig;

static gboolean rig_init(Rig *r)
{
    memset(r, 0, sizeof(*r));
    r->demux = gst_element_factory_make("nvstreamdemux", NULL);
    CHECK(r->demux != NULL, "factory nvstreamdemux");
    if (!r->demux)
        return FALSE;
    r->push = make_push_pad();
    r->dsink = gst_element_get_static_pad(r->demux, "sink");
    CHECK(gst_pad_link(r->push, r->dsink) == GST_PAD_LINK_OK, "link demux sink");
    CHECK(gst_element_set_state(r->demux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "demux playing");
    return TRUE;
}

/* Request src_<idx> and link it to a fresh receiver. */
static GstPad *rig_output(Rig *r, guint idx, RecvCtx *ctx, GstPad **recv_out)
{
    gchar name[32];
    g_snprintf(name, sizeof(name), "src_%u", idx);
    GstPad *src = gst_element_request_pad_simple(r->demux, name);
    CHECK(src != NULL, "request src pad");
    GstPad *recv = make_recv_pad(ctx);
    if (src)
        CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src pad");
    *recv_out = recv;
    return src;
}

static void rig_clear(Rig *r)
{
    if (r->demux)
        gst_element_set_state(r->demux, GST_STATE_NULL);
    drop_pad(r->push);
    if (r->dsink)
        gst_object_unref(r->dsink);
    if (r->demux)
        gst_object_unref(r->demux);
}

static GstCaps *nv12_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static gboolean push_preamble(GstPad *src, GstCaps *caps)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gboolean ok = gst_pad_push_event(src, gst_event_new_stream_start("upstream-mux-id"));
    ok = gst_pad_push_event(src, gst_event_new_caps(caps)) && ok;
    ok = gst_pad_push_event(src, gst_event_new_segment(&seg)) && ok;
    return ok;
}

static gchar *sticky_stream_id(GstPad *pad)
{
    GstEvent *ev = gst_pad_get_sticky_event(pad, GST_EVENT_STREAM_START, 0);
    const gchar *id = NULL;
    gchar *ret = NULL;
    if (!ev)
        return NULL;
    gst_event_parse_stream_start(ev, &id);
    ret = g_strdup(id);
    gst_event_unref(ev);
    return ret;
}

static void nvbuf_destroy_notify(gpointer p)
{
    NvBufSurface *s = p;
    NvBufSurfaceDestroy(s);
}

typedef struct {
    guint pad_index;
    gint frame_num;
    guint64 buf_pts;
    guint8 luma;
} FrameSpec;

/* A mux-style batch: NvBufSurface SYSTEM (NV12 16x16) with n slots, slot i luma = luma,
 * plus NvDsBatchMeta with one frame meta per slot. */
static GstBuffer *make_batch(const FrameSpec *f, guint n, NvDsBatchMeta **bm_out)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = 16;
    p.height = 16;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *surf = NULL;
    if (NvBufSurfaceCreate(&surf, n, &p) != 0)
        return NULL;
    surf->numFilled = n;
    for (guint i = 0; i < n; i++) {
        if (NvBufSurfaceMap(surf, (int)i, -1, NVBUF_MAP_WRITE) == 0) {
            NvBufSurfaceParams *sp = &surf->surfaceList[i];
            for (guint pl = 0; pl < sp->planeParams.num_planes; pl++)
                memset(sp->mappedAddr.addr[pl], pl == 0 ? f[i].luma : 128,
                       (size_t)sp->planeParams.pitch[pl] * sp->planeParams.height[pl]);
            NvBufSurfaceUnMap(surf, (int)i, -1);
        }
    }
    GstBuffer *buf = gst_buffer_new_wrapped_full(0, surf, sizeof(NvBufSurface), 0,
                                                 sizeof(NvBufSurface), surf, nvbuf_destroy_notify);
    NvDsBatchMeta *bm = nvds_create_batch_meta(n);
    for (guint i = 0; i < n; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->pad_index = f[i].pad_index;
        fm->source_id = f[i].pad_index;
        fm->frame_num = f[i].frame_num;
        fm->buf_pts = f[i].buf_pts;
        fm->batch_id = i;
        nvds_add_frame_meta_to_batch(bm, fm);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    GST_BUFFER_PTS(buf) = 0;
    if (bm_out)
        *bm_out = bm;
    return buf;
}

static guint8 first_luma(GstBuffer *out)
{
    GstMapInfo map = GST_MAP_INFO_INIT;
    guint8 v = 0;
    if (gst_buffer_map(out, &map, GST_MAP_READ)) {
        if (map.size > 0)
            v = map.data[0];
        gst_buffer_unmap(out, &map);
    }
    return v;
}

static gint caps_int(GstCaps *caps, const gchar *field)
{
    gint v = -1;
    guint uv = 0;
    GstStructure *s = caps ? gst_caps_get_structure(caps, 0) : NULL;
    if (!s)
        return -1;
    if (gst_structure_get_int(s, field, &v))
        return v;
    if (gst_structure_get_uint(s, field, &uv))
        return (gint)uv;
    return -1;
}

/* ------------------------------------------------------------------ tests */

static void test_metadata_and_templates(void)
{
    GstElementFactory *f = gst_element_factory_find("nvstreamdemux");
    CHECK(f != NULL, "factory");
    if (!f)
        return;
    CHECK(g_strcmp0(gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_LONGNAME),
                    "Stream demultiplexer 2") == 0,
          "longname");
    CHECK(g_strcmp0(gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_KLASS), "Generic") ==
              0,
          "klass");
    CHECK(g_strcmp0(gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_DESCRIPTION),
                    "1-to-N pipes stream demultiplexing") == 0,
          "description");

    GstCaps *audio_nvmm = gst_caps_from_string(
        "audio/x-raw(memory:NVMM), format=S16LE, layout=interleaved, rate=16000, channels=1");
    GstCaps *audio_f32 = gst_caps_from_string(
        "audio/x-raw(memory:NVMM), format=F32LE, layout=interleaved, rate=48000, channels=2");
    GstCaps *audio_sys = gst_caps_from_string(
        "audio/x-raw, format=S16LE, layout=interleaved, rate=16000, channels=1");
    GstCaps *video_nvmm = gst_caps_from_string(
        "video/x-raw(memory:NVMM), format=NV12, width=16, height=16, framerate=30/1");
    gboolean sink_audio = FALSE, sink_f32 = FALSE, sink_video = FALSE, src_audio = FALSE,
             src_video = FALSE;
    for (const GList *l = gst_element_factory_get_static_pad_templates(f); l; l = l->next) {
        GstStaticPadTemplate *t = l->data;
        GstCaps *tc = gst_static_caps_get(&t->static_caps);
        if (t->direction == GST_PAD_SINK) {
            CHECK(t->presence == GST_PAD_ALWAYS && g_strcmp0(t->name_template, "sink") == 0,
                  "sink template");
            sink_audio = gst_caps_is_subset(audio_nvmm, tc);
            sink_f32 = gst_caps_is_subset(audio_f32, tc);
            sink_video = gst_caps_is_subset(video_nvmm, tc);
        }
        else {
            CHECK(t->presence == GST_PAD_REQUEST && g_strcmp0(t->name_template, "src_%u") == 0,
                  "src template");
            src_audio = gst_caps_is_subset(audio_sys, tc);
            src_video = gst_caps_is_subset(video_nvmm, tc);
        }
        gst_caps_unref(tc);
    }
    CHECK(sink_audio, "sink accepts audio/x-raw(memory:NVMM) S16LE");
    CHECK(sink_f32, "sink accepts audio/x-raw(memory:NVMM) F32LE");
    CHECK(sink_video, "sink accepts video/x-raw(memory:NVMM)");
    CHECK(src_audio, "src_%u offers audio/x-raw");
    CHECK(src_video, "src_%u offers video/x-raw(memory:NVMM)");
    gst_caps_unref(audio_nvmm);
    gst_caps_unref(audio_f32);
    gst_caps_unref(audio_sys);
    gst_caps_unref(video_nvmm);
    gst_object_unref(f);
}

static void test_unique_stream_start_before_caps(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1;
    ctx_init(&c0);
    ctx_init(&c1);
    GstPad *recv0 = NULL, *recv1 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");

    gchar *id0 = sticky_stream_id(recv0);
    gchar *id1 = sticky_stream_id(recv1);
    CHECK(g_strcmp0(id0, "unique-stream-id-0") == 0, "src_0 stream-id unique-stream-id-0");
    CHECK(g_strcmp0(id1, "unique-stream-id-1") == 0, "src_1 stream-id unique-stream-id-1");
    CHECK(ctx_count(&c0, GST_EVENT_STREAM_START) == 1, "one stream-start on src_0");
    CHECK(ctx_first(&c0, GST_EVENT_STREAM_START) >= 0 &&
              ctx_first(&c0, GST_EVENT_STREAM_START) < ctx_first(&c0, GST_EVENT_CAPS),
          "stream-start precedes caps on src_0");
    GstCaps *cur = gst_pad_get_current_caps(recv1);
    CHECK(cur != NULL && caps_int(cur, "width") == 16, "src_1 has caps");
    if (cur)
        gst_caps_unref(cur);

    /* a second upstream STREAM_START is not forwarded */
    gst_pad_push_event(r.push, gst_event_new_stream_start("upstream-2"));
    CHECK(ctx_count(&c0, GST_EVENT_STREAM_START) == 1, "upstream stream-start not forwarded");
    g_free(id0);
    g_free(id1);

    gst_object_unref(s0);
    gst_object_unref(s1);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    ctx_clear(&c0);
    ctx_clear(&c1);
}

static void test_late_request_gets_sticky_events(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1;
    ctx_init(&c0);
    ctx_init(&c1);
    GstPad *recv0 = NULL, *recv1 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");
    FrameSpec f0[] = {{0, 1, 0, 10}};
    CHECK(gst_pad_push(r.push, make_batch(f0, 1, NULL)) == GST_FLOW_OK, "push first batch");

    /* src_1 requested after caps + segment already went through */
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1);
    FrameSpec f1[] = {{0, 2, 0, 20}, {1, 2, 0, 30}};
    CHECK(gst_pad_push(r.push, make_batch(f1, 2, NULL)) == GST_FLOW_OK, "push second batch");
    GstBuffer *out = g_async_queue_timeout_pop(c1.q, 1000000);
    CHECK(out != NULL, "late src_1 received its frame");
    if (out) {
        CHECK(first_luma(out) == 30, "late src_1 got slot 1 pixels");
        gst_buffer_unref(out);
    }
    gchar *id1 = sticky_stream_id(recv1);
    CHECK(g_strcmp0(id1, "unique-stream-id-1") == 0, "late src_1 stream-start");
    g_free(id1);
    GstCaps *cur = gst_pad_get_current_caps(recv1);
    CHECK(cur != NULL, "late src_1 has caps");
    if (cur)
        gst_caps_unref(cur);
    GstEvent *seg = gst_pad_get_sticky_event(recv1, GST_EVENT_SEGMENT, 0);
    CHECK(seg != NULL, "late src_1 has segment");
    if (seg)
        gst_event_unref(seg);
    gint ss = ctx_first(&c1, GST_EVENT_STREAM_START), cp = ctx_first(&c1, GST_EVENT_CAPS),
         sg = ctx_first(&c1, GST_EVENT_SEGMENT);
    CHECK(ss >= 0 && ss < cp && cp < sg, "late src_1 order stream-start < caps < segment");

    /* release + re-request: the new pad gets a fresh stream-start */
    gst_pad_unlink(s1, recv1);
    gst_element_release_request_pad(r.demux, s1);
    gst_object_unref(s1);
    drop_pad(recv1);
    ctx_clear(&c1);
    ctx_init(&c1);
    s1 = rig_output(&r, 1, &c1, &recv1);
    CHECK(gst_pad_push(r.push, make_batch(f1, 2, NULL)) == GST_FLOW_OK, "push third batch");
    out = g_async_queue_timeout_pop(c1.q, 1000000);
    CHECK(out != NULL, "re-requested src_1 received its frame");
    if (out)
        gst_buffer_unref(out);
    id1 = sticky_stream_id(recv1);
    CHECK(g_strcmp0(id1, "unique-stream-id-1") == 0, "re-requested src_1 stream-start");
    g_free(id1);

    gst_object_unref(s0);
    gst_object_unref(s1);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    ctx_clear(&c0);
    ctx_clear(&c1);
}

static GstEvent *make_update_caps(guint stream, guint w, guint h, const gchar *sid)
{
    GstStructure *s =
        gst_structure_new("update-caps", "stream-id", G_TYPE_UINT, stream, "width-val", G_TYPE_UINT,
                          w, "height-val", G_TYPE_UINT, h, NULL);
    if (sid)
        gst_structure_set(s, "stream-id-str", G_TYPE_STRING, sid, NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_UPDATE_CAPS, s);
}

static void test_update_caps_event(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1, c2;
    ctx_init(&c0);
    ctx_init(&c1);
    ctx_init(&c2);
    GstPad *recv0 = NULL, *recv1 = NULL, *recv2 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1);
    GstCaps *caps = nv12_caps(16, 16);
    gst_caps_set_simple(caps, "batch-size", G_TYPE_INT, 4, NULL);
    CHECK(push_preamble(r.push, caps), "preamble");

    CHECK(gst_pad_push_event(r.push, make_update_caps(1, 320, 240, "orig-1")), "update-caps 1");
    GstCaps *c = gst_pad_get_current_caps(recv1);
    CHECK(c && caps_int(c, "width") == 320 && caps_int(c, "height") == 240,
          "src_1 caps 320x240 from update-caps");
    CHECK(c && caps_int(c, "batch-size") == 1, "src_1 caps batch-size=1");
    if (c)
        gst_caps_unref(c);
    c = gst_pad_get_current_caps(recv0);
    CHECK(c && caps_int(c, "width") == 16, "src_0 caps untouched by update-caps for 1");
    if (c)
        gst_caps_unref(c);
    gchar *id = sticky_stream_id(recv1);
    CHECK(g_strcmp0(id, "unique-stream-id-1") == 0, "stream-start not re-sent by update-caps");
    g_free(id);
    CHECK(ctx_count(&c0, (GstEventType)GST_NVEVENT_UPDATE_CAPS) == 0 &&
              ctx_count(&c1, (GstEventType)GST_NVEVENT_UPDATE_CAPS) == 0,
          "update-caps consumed");

    /* pad requested after sink caps: update-caps brings its original stream-id first */
    GstPad *s2 = rig_output(&r, 2, &c2, &recv2);
    CHECK(gst_pad_push_event(r.push, make_update_caps(2, 64, 48, "orig-2")), "update-caps 2");
    id = sticky_stream_id(recv2);
    CHECK(g_strcmp0(id, "orig-2") == 0, "src_2 stream-start carries stream-id-str");
    g_free(id);
    c = gst_pad_get_current_caps(recv2);
    CHECK(c && caps_int(c, "width") == 64 && caps_int(c, "height") == 48, "src_2 caps 64x48");
    if (c)
        gst_caps_unref(c);
    CHECK(ctx_first(&c2, GST_EVENT_STREAM_START) >= 0 &&
              ctx_first(&c2, GST_EVENT_STREAM_START) < ctx_first(&c2, GST_EVENT_CAPS),
          "src_2 stream-start before caps");

    gst_object_unref(s0);
    gst_object_unref(s1);
    gst_object_unref(s2);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    drop_pad(recv2);
    ctx_clear(&c0);
    ctx_clear(&c1);
    ctx_clear(&c2);
}

static void test_consumed_events(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0;
    ctx_init(&c0);
    GstPad *recv0 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");
    gst_pad_push_event(r.push, gst_event_new_custom((GstEventType)GST_NVEVENT_PAD_ADDED,
                                                    gst_structure_new_empty("test-pad-added")));
    gst_pad_push_event(r.push, gst_event_new_custom((GstEventType)GST_NVEVENT_PAD_DELETED,
                                                    gst_structure_new_empty("test-pad-deleted")));
    gst_pad_push_event(r.push, gst_event_new_tag(gst_tag_list_new(GST_TAG_TITLE, "t", NULL)));
    CHECK(ctx_count(&c0, (GstEventType)GST_NVEVENT_PAD_ADDED) == 0, "PAD_ADDED consumed");
    CHECK(ctx_count(&c0, (GstEventType)GST_NVEVENT_PAD_DELETED) == 0, "PAD_DELETED consumed");
    CHECK(ctx_count(&c0, GST_EVENT_TAG) == 0, "TAG consumed");
    gst_object_unref(s0);
    rig_clear(&r);
    drop_pad(recv0);
    ctx_clear(&c0);
}

static void test_num_surfaces_per_frame(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1;
    ctx_init(&c0);
    ctx_init(&c1);
    GstPad *recv0 = NULL, *recv1 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1);
    GstCaps *caps = nv12_caps(16, 16);
    gst_caps_set_simple(caps, "num-surfaces-per-frame", G_TYPE_INT, 2, NULL);
    CHECK(push_preamble(r.push, caps), "preamble");
    FrameSpec f[] = {{0, 5, 0, 10}, {0, 5, 0, 11}, {1, 6, 0, 12}, {1, 6, 0, 13}};
    CHECK(gst_pad_push(r.push, make_batch(f, 4, NULL)) == GST_FLOW_OK, "push 2x2 batch");
    GstBuffer *o0 = g_async_queue_timeout_pop(c0.q, 1000000);
    GstBuffer *o1 = g_async_queue_timeout_pop(c1.q, 1000000);
    CHECK(o0 && o1, "both streams emitted");
    CHECK(g_async_queue_length(c0.q) == 0, "src_0 got one buffer for two surfaces");
    if (o0) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(o0);
        CHECK(bm && bm->num_frames_in_batch == 2, "src_0 batch has 2 frames");
        CHECK(bm && bm->max_frames_in_batch == 2, "src_0 max_frames_in_batch 2");
        if (bm && bm->num_frames_in_batch == 2) {
            NvDsFrameMeta *a = nvds_get_nth_frame_meta(bm->frame_meta_list, 0);
            NvDsFrameMeta *b = nvds_get_nth_frame_meta(bm->frame_meta_list, 1);
            CHECK(a && a->batch_id == 0 && b && b->batch_id == 1, "batch_id 0,1");
        }
        NvBufSurface *s = gst_nv_buffer_peek_surface(o0);
        CHECK(s && s->numFilled == 2, "src_0 surface holds 2 surfaces");
        if (s && s->numFilled == 2 && NvBufSurfaceMap(s, 1, 0, NVBUF_MAP_READ) == 0) {
            CHECK(((guint8 *)s->surfaceList[1].mappedAddr.addr[0])[0] == 11,
                  "src_0 surface 1 is batch slot 1");
            NvBufSurfaceUnMap(s, 1, 0);
        }
        CHECK(first_luma(o0) == 10, "src_0 host pixels are slot 0");
        gst_buffer_unref(o0);
    }
    if (o1) {
        CHECK(first_luma(o1) == 12, "src_1 host pixels are slot 2");
        gst_buffer_unref(o1);
    }
    gst_object_unref(s0);
    gst_object_unref(s1);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    ctx_clear(&c0);
    ctx_clear(&c1);
}

static void test_pts_from_frame_meta(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0;
    ctx_init(&c0);
    GstPad *recv0 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");
    FrameSpec f[] = {{0, 3, 5 * GST_SECOND, 10}};
    GstBuffer *in = make_batch(f, 1, NULL);
    GST_BUFFER_PTS(in) = 1 * GST_SECOND;
    CHECK(gst_pad_push(r.push, in) == GST_FLOW_OK, "push");
    GstBuffer *out = g_async_queue_timeout_pop(c0.q, 1000000);
    CHECK(out != NULL, "out");
    if (out) {
        CHECK(GST_BUFFER_PTS(out) == 5 * GST_SECOND, "PTS is frame_meta->buf_pts");
        gst_buffer_unref(out);
    }
    gst_object_unref(s0);
    rig_clear(&r);
    drop_pad(recv0);
    ctx_clear(&c0);
}

static void test_failing_branch_does_not_starve_others(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1;
    ctx_init(&c0);
    ctx_init(&c1);
    c0.ret = GST_FLOW_EOS;
    GstPad *recv0 = NULL, *recv1 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");
    FrameSpec f[] = {{0, 1, 0, 10}, {1, 1, 0, 11}};
    GstFlowReturn fr = gst_pad_push(r.push, make_batch(f, 2, NULL));
    GstBuffer *o1 = g_async_queue_timeout_pop(c1.q, 1000000);
    CHECK(o1 != NULL, "src_1 still received its frame after src_0 returned EOS");
    if (o1)
        gst_buffer_unref(o1);
    CHECK(fr == GST_FLOW_OK, "flow is the last stream's return (DS)");
    gst_object_unref(s0);
    gst_object_unref(s1);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    ctx_clear(&c0);
    ctx_clear(&c1);
}

static void test_gst_meta_moved_to_output(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0;
    ctx_init(&c0);
    GstPad *recv0 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");
    FrameSpec f[] = {{0, 1, 0, 10}};
    NvDsBatchMeta *bm = NULL;
    GstBuffer *in = make_batch(f, 1, &bm);
    /* what nvstreammux does with an input buffer's plain GstMetas */
    GstBuffer *src = gst_buffer_new();
    GstCaps *ref = gst_caps_new_empty_simple("timestamp/x-test-337");
    gst_buffer_add_reference_timestamp_meta(src, ref, 4242, GST_CLOCK_TIME_NONE);
    NvDsFrameMeta *fm = nvds_get_nth_frame_meta(bm->frame_meta_list, 0);
    nvds_copy_gst_meta_to_frame_meta(src, bm, fm);
    gst_buffer_unref(src);
    CHECK(gst_pad_push(r.push, in) == GST_FLOW_OK, "push");
    GstBuffer *out = g_async_queue_timeout_pop(c0.q, 1000000);
    CHECK(out != NULL, "out");
    if (out) {
        GstReferenceTimestampMeta *m = gst_buffer_get_reference_timestamp_meta(out, ref);
        CHECK(m != NULL && m->timestamp == 4242, "GstMeta moved onto output buffer");
        NvDsBatchMeta *ob = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *ofm = ob ? nvds_get_nth_frame_meta(ob->frame_meta_list, 0) : NULL;
        gboolean left = FALSE;
        for (GList *l = ofm ? ofm->frame_user_meta_list : NULL; l; l = l->next) {
            NvDsUserMeta *um = l->data;
            if (um->base_meta.meta_type == (NvDsMetaType)NVDS_BUFFER_GST_AS_FRAME_USER_META)
                left = TRUE;
        }
        CHECK(ofm != NULL && !left, "GST_AS_FRAME_USER_META removed from output frame meta");
        gst_buffer_unref(out);
    }
    gst_caps_unref(ref);
    gst_object_unref(s0);
    rig_clear(&r);
    drop_pad(recv0);
    ctx_clear(&c0);
}

static gpointer lat_copy(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = data;
    (void)user_data;
    return g_memdup2(um->user_meta_data, sizeof(NvDsMetaCompLatency));
}

static void lat_release(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = data;
    (void)user_data;
    g_free(um->user_meta_data);
    um->user_meta_data = NULL;
}

static void add_latency(NvDsBatchMeta *bm, guint source, guint frame_num)
{
    NvDsMetaCompLatency *l = g_new0(NvDsMetaCompLatency, 1);
    g_strlcpy(l->component_name, "test-337", sizeof(l->component_name));
    l->source_id = source;
    l->frame_num = frame_num;
    l->in_system_timestamp = 1.0 + source;
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(bm);
    um->user_meta_data = l;
    um->base_meta.meta_type = NVDS_LATENCY_MEASUREMENT_META;
    um->base_meta.copy_func = lat_copy;
    um->base_meta.release_func = lat_release;
    nvds_add_user_meta_to_batch(bm, um);
}

static gint count_latency(GstBuffer *out, guint source, guint frame_num, gint *other)
{
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
    gint n = 0;
    *other = 0;
    for (GList *l = bm ? bm->batch_user_meta_list : NULL; l; l = l->next) {
        NvDsUserMeta *um = l->data;
        if (um->base_meta.meta_type != NVDS_LATENCY_MEASUREMENT_META)
            continue;
        NvDsMetaCompLatency *lat = um->user_meta_data;
        if (lat && lat->source_id == source && lat->frame_num == frame_num &&
            g_strcmp0(lat->component_name, "test-337") == 0)
            n++;
        else
            (*other)++;
    }
    return n;
}

static void test_latency_meta_per_stream(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1;
    ctx_init(&c0);
    ctx_init(&c1);
    GstPad *recv0 = NULL, *recv1 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");
    FrameSpec f[] = {{0, 9, 0, 10}, {1, 9, 0, 11}};
    NvDsBatchMeta *bm = NULL;
    GstBuffer *in = make_batch(f, 2, &bm);
    add_latency(bm, 0, 9);
    add_latency(bm, 1, 9);
    add_latency(bm, 1, 8);
    CHECK(gst_pad_push(r.push, in) == GST_FLOW_OK, "push");
    GstBuffer *o0 = g_async_queue_timeout_pop(c0.q, 1000000);
    GstBuffer *o1 = g_async_queue_timeout_pop(c1.q, 1000000);
    gint other = 0;
    CHECK(o0 && count_latency(o0, 0, 9, &other) == 1 && other == 0,
          "src_0 carries exactly latency (0,9)");
    CHECK(o1 && count_latency(o1, 1, 9, &other) == 1 && other == 0,
          "src_1 carries exactly latency (1,9)");
    if (o0)
        gst_buffer_unref(o0);
    if (o1)
        gst_buffer_unref(o1);
    gst_object_unref(s0);
    gst_object_unref(s1);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    ctx_clear(&c0);
    ctx_clear(&c1);
}

static gint g_audio_batch_freed;

static void audio_batch_free(gpointer p)
{
    NvBufAudio *b = p;
    for (guint i = 0; i < b->numFilled; i++)
        g_free(b->audioBuffers[i].dataPtr);
    g_free(b->audioBuffers);
    g_free(b);
    g_atomic_int_set(&g_audio_batch_freed, 1);
}

static void test_audio_split(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1;
    ctx_init(&c0);
    ctx_init(&c1);
    GstPad *recv0 = NULL, *recv1 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1);
    GstCaps *caps = gst_caps_from_string(
        "audio/x-raw(memory:NVMM), format=S16LE, layout=interleaved, rate=16000, channels=1");
    CHECK(push_preamble(r.push, caps), "audio preamble accepted");

    GstCaps *cur = gst_pad_get_current_caps(recv0);
    CHECK(cur != NULL, "src_0 has audio caps");
    if (cur) {
        GstStructure *st = gst_caps_get_structure(cur, 0);
        GstCapsFeatures *ft = gst_caps_get_features(cur, 0);
        CHECK(gst_structure_has_name(st, "audio/x-raw"), "src caps audio/x-raw");
        CHECK(!ft || !gst_caps_features_contains(ft, "memory:NVMM"), "src caps without NVMM");
        CHECK(caps_int(cur, "rate") == 16000, "rate kept");
        gst_caps_unref(cur);
    }

    NvBufAudio *batch = g_new0(NvBufAudio, 1);
    batch->numFilled = batch->batchSize = 2;
    batch->audioBuffers = g_new0(NvBufAudioParams, 2);
    guint8 *p1 = g_malloc(64), *p0 = g_malloc(32);
    memset(p1, 0x11, 64);
    memset(p0, 0x22, 32);
    batch->audioBuffers[0] = (NvBufAudioParams){.layout = NVBUF_AUDIO_INTERLEAVED,
                                                .format = NVBUF_AUDIO_S16LE,
                                                .bpf = 2,
                                                .channels = 1,
                                                .rate = 16000,
                                                .dataSize = 64,
                                                .dataPtr = p1,
                                                .padId = 1,
                                                .sourceId = 1,
                                                .bufPts = 2 * GST_SECOND,
                                                .duration = 20 * GST_MSECOND};
    batch->audioBuffers[1] = (NvBufAudioParams){.layout = NVBUF_AUDIO_INTERLEAVED,
                                                .format = NVBUF_AUDIO_S16LE,
                                                .bpf = 2,
                                                .channels = 1,
                                                .rate = 16000,
                                                .dataSize = 32,
                                                .dataPtr = p0,
                                                .padId = 0,
                                                .sourceId = 0,
                                                .bufPts = 3 * GST_SECOND,
                                                .duration = 10 * GST_MSECOND};
    g_atomic_int_set(&g_audio_batch_freed, 0);
    GstBuffer *in = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, batch, sizeof(NvBufAudio),
                                                0, sizeof(NvBufAudio), batch, audio_batch_free);
    CHECK(gst_pad_push(r.push, in) == GST_FLOW_OK, "push audio batch");
    GstBuffer *o0 = g_async_queue_timeout_pop(c0.q, 1000000);
    GstBuffer *o1 = g_async_queue_timeout_pop(c1.q, 1000000);
    CHECK(o0 && o1, "both audio streams emitted");
    if (o0) {
        GstMapInfo m = GST_MAP_INFO_INIT;
        if (gst_buffer_map(o0, &m, GST_MAP_READ)) {
            CHECK(m.size == 32 && m.data[0] == 0x22, "src_0 payload is sourceId 0");
            CHECK(m.data == p0, "src_0 payload zero-copy");
            gst_buffer_unmap(o0, &m);
        }
        CHECK(GST_BUFFER_PTS(o0) == 3 * GST_SECOND, "src_0 PTS = bufPts");
        CHECK(GST_BUFFER_DURATION(o0) == 10 * GST_MSECOND, "src_0 DURATION = duration");
    }
    if (o1) {
        GstMapInfo m = GST_MAP_INFO_INIT;
        if (gst_buffer_map(o1, &m, GST_MAP_READ)) {
            CHECK(m.size == 64 && m.data[0] == 0x11, "src_1 payload is sourceId 1");
            gst_buffer_unmap(o1, &m);
        }
        CHECK(GST_BUFFER_PTS(o1) == 2 * GST_SECOND, "src_1 PTS = bufPts");
    }
    CHECK(!g_atomic_int_get(&g_audio_batch_freed), "batch alive while outputs alive");
    if (o0)
        gst_buffer_unref(o0);
    if (o1)
        gst_buffer_unref(o1);
    CHECK(g_atomic_int_get(&g_audio_batch_freed), "batch released with its outputs");

    gst_object_unref(s0);
    gst_object_unref(s1);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    ctx_clear(&c0);
    ctx_clear(&c1);
}

static void test_eos_reaches_every_pad(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1;
    ctx_init(&c0);
    ctx_init(&c1);
    GstPad *recv0 = NULL, *recv1 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1); /* never sees a buffer */
    gst_pad_push_event(r.push, gst_event_new_eos());
    CHECK(ctx_count(&c0, GST_EVENT_EOS) == 1, "EOS on src_0");
    CHECK(ctx_count(&c1, GST_EVENT_EOS) == 1, "EOS on late src_1");
    gint ss = ctx_first(&c1, GST_EVENT_STREAM_START), eos = ctx_first(&c1, GST_EVENT_EOS);
    CHECK(ss >= 0 && ss < eos, "late src_1 stream-start before EOS");
    gst_object_unref(s0);
    gst_object_unref(s1);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    ctx_clear(&c0);
    ctx_clear(&c1);
}

/* gstnvstreamdemux.cpp: GST_NVEVENT_STREAM_EOS for source N pushes a plain EOS on
 * src_N only and is consumed; the other sources keep streaming. A later plain EOS
 * does not repeat EOS on the pad that already ended. */
static void test_stream_eos_ends_one_pad(void)
{
    Rig r;
    if (!rig_init(&r))
        return;
    RecvCtx c0, c1;
    ctx_init(&c0);
    ctx_init(&c1);
    GstPad *recv0 = NULL, *recv1 = NULL;
    GstPad *s0 = rig_output(&r, 0, &c0, &recv0);
    GstPad *s1 = rig_output(&r, 1, &c1, &recv1);
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble");
    CHECK(gst_pad_push_event(r.push, gst_nvevent_new_stream_eos(1)), "stream-eos accepted");
    CHECK(ctx_count(&c1, GST_EVENT_EOS) == 1, "stream-eos(1) ends src_1");
    CHECK(ctx_count(&c0, GST_EVENT_EOS) == 0, "stream-eos(1) leaves src_0 running");
    CHECK(ctx_count(&c0, (GstEventType)GST_NVEVENT_STREAM_EOS) == 0 &&
              ctx_count(&c1, (GstEventType)GST_NVEVENT_STREAM_EOS) == 0,
          "stream-eos is consumed");
    gint ss = ctx_first(&c1, GST_EVENT_STREAM_START), eos = ctx_first(&c1, GST_EVENT_EOS);
    CHECK(ss >= 0 && ss < eos, "src_1 stream-start before EOS");
    CHECK(gst_pad_push_event(r.push, gst_nvevent_new_stream_eos(7)), "stream-eos for no pad");
    gst_pad_push_event(r.push, gst_event_new_eos());
    CHECK(ctx_count(&c0, GST_EVENT_EOS) == 1, "plain EOS ends src_0");
    CHECK(ctx_count(&c1, GST_EVENT_EOS) == 1, "plain EOS not repeated on src_1");
    /* A flush clears the ended state: the next plain EOS reaches src_1 again. */
    gst_pad_push_event(r.push, gst_event_new_flush_start());
    gst_pad_push_event(r.push, gst_event_new_flush_stop(TRUE));
    CHECK(push_preamble(r.push, nv12_caps(16, 16)), "preamble after flush");
    gst_pad_push_event(r.push, gst_event_new_eos());
    CHECK(ctx_count(&c1, GST_EVENT_EOS) == 2, "plain EOS after a flush reaches src_1");
    gst_object_unref(s0);
    gst_object_unref(s1);
    rig_clear(&r);
    drop_pad(recv0);
    drop_pad(recv1);
    ctx_clear(&c0);
    ctx_clear(&c1);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux+nvstreamdemux");
    test_metadata_and_templates();
    test_unique_stream_start_before_caps();
    test_late_request_gets_sticky_events();
    test_update_caps_event();
    test_consumed_events();
    test_num_surfaces_per_frame();
    test_pts_from_frame_meta();
    test_failing_branch_does_not_starve_others();
    test_gst_meta_moved_to_output();
    test_latency_meta_per_stream();
    test_audio_split();
    test_eos_reaches_every_pad();
    test_stream_eos_ends_one_pad();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreamdemux: all checks passed\n");
    return 0;
}
