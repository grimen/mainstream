/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for the DS 9.1 audio mux (issue #336). Written BEFORE the
 * implementation. Sources (read-only Apache-2.0 fork + open headers only):
 *
 *   - gst-nvmultistream2/gstnvstreammux.cpp pad templates: the ONE request
 *     template "sink_%u" also takes audio/x-raw {S16LE, F32LE} interleaved
 *     (raw and memory:NVMM); the always "src" template also carries
 *     audio/x-raw(memory:NVMM). On audio caps the mux flips to audio mode
 *     ("we support only audio or only video mux") and sets the sink caps with
 *     the memory:NVMM feature on src.
 *   - gstnvstreammux.cpp audio batch: GstAudioBatchBufferWrapper(mux,
 *     get_batch_size()) + nvds_create_audio_batch_meta(config batch size),
 *     attached as NVDS_BATCH_GST_META, max_frames_in_batch = batch size.
 *   - gstnvstreammux_audio.{h,cpp}: NvBufAudio.batchSize = batch size,
 *     numFilled = entries; raw input -> one NvBufAudioParams + one
 *     NvDsAudioFrameMeta (pad_index, source_id, batch_id, frame_num, buf_pts,
 *     num_samples_per_frame = NVSTREAMMUX_BYTES_TO_AUDIOSAMPLESIZE(bytes,
 *     channels, bpf), sample_rate, num_channels, format, layout).
 *     NVMM input (a batch from another nvstreammux) -> its audioBuffers[]
 *     are appended (counted against batch size) and its frame metas copied
 *     with batch_id rewritten.
 *   - pyservicemaker deepstream_audio_test.py: audioconvert ! audioresample
 *     linked to nvstreammux "sink_%u", mux src -> NVMM audio capsfilter.
 *   - includes/nvbufaudio.h, includes/nvds_audio_meta.h (struct layouts).
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvstreammux.h"
#include "nvbufaudio.h"
#include "nvds_audio_meta.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    GAsyncQueue *q;
} RecvCtx;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    g_async_queue_push(ctx->q, buf);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

static GstPad *make_recv_pad(RecvCtx *ctx)
{
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(pad, ctx);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstPad *make_push_pad(const char *name)
{
    GstPad *pad = gst_pad_new(name, GST_PAD_SRC);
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

static GstCaps *s16le_caps(gboolean nvmm)
{
    GstCaps *c = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout",
                                     G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, 48000,
                                     "channels", G_TYPE_INT, 1, NULL);
    if (nvmm)
        gst_caps_set_features(c, 0, gst_caps_features_from_string("memory:NVMM"));
    return c;
}

static GstCaps *nv12_caps(void)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               16, "height", G_TYPE_INT, 16, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

/* n mono S16LE samples, sample i = base + i. */
static GstBuffer *make_pcm(guint n, gint16 base, GstClockTime pts)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)n * sizeof(gint16), NULL);
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gint16 *s = (gint16 *)map.data;
        for (guint i = 0; i < n; i++)
            s[i] = (gint16)(base + (gint16)i);
        gst_buffer_unmap(buf, &map);
    }
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = gst_util_uint64_scale(n, GST_SECOND, 48000);
    return buf;
}

static gboolean push_preamble(GstPad *src, GstCaps *caps, const char *sid)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start(sid)))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(caps)))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static GstBuffer *wait_buf(GAsyncQueue *q, guint timeout_ms)
{
    return g_async_queue_timeout_pop(q, (guint64)timeout_ms * 1000);
}

static gboolean caps_has(const GstCaps *caps, const char *needle)
{
    gchar *s;
    gboolean ok;
    if (!caps)
        return FALSE;
    s = gst_caps_to_string(caps);
    ok = s && strstr(s, needle) != NULL;
    g_free(s);
    return ok;
}

static GstCaps *pad_template_caps(GstElement *e, const char *tmpl_name)
{
    GstPadTemplate *t = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(e), tmpl_name);
    return t ? gst_pad_template_get_caps(t) : NULL;
}

/* Copies the NvBufAudio out of a batch buffer (NULL if not mappable). */
static gboolean map_audio(GstBuffer *out, NvBufAudio *copy)
{
    GstMapInfo map;
    gboolean ok = FALSE;
    if (gst_buffer_map(out, &map, GST_MAP_READ)) {
        if (map.size >= sizeof(NvBufAudio)) {
            *copy = *(NvBufAudio *)map.data;
            ok = TRUE;
        }
        gst_buffer_unmap(out, &map);
    }
    return ok;
}

static NvDsAudioFrameMeta *nth_audio_frame(NvDsBatchMeta *bm, guint i)
{
    GList *l = g_list_nth(bm->frame_meta_list, i);
    return l ? (NvDsAudioFrameMeta *)l->data : NULL;
}

/* -------------------------------------------------------------- G1 -- */

static void test_sink_template_takes_audio(void)
{
    GstElement *e = gst_element_factory_make("nvstreammux", NULL);
    GstCaps *sink, *src;
    CHECK(e != NULL, "factory nvstreammux");
    if (!e)
        return;
    sink = pad_template_caps(e, "sink_%u");
    src = pad_template_caps(e, "src");
    CHECK(sink && caps_has(sink, "video/x-raw"), "sink_%u keeps video");
    CHECK(sink && caps_has(sink, "audio/x-raw"), "sink_%u takes audio/x-raw (DS template)");
    CHECK(sink && caps_has(sink, "S16LE") && caps_has(sink, "F32LE"), "sink_%u S16LE+F32LE");
    CHECK(src && caps_has(src, "video/x-raw"), "src keeps video");
    CHECK(src && caps_has(src, "audio/x-raw(memory:NVMM)"), "src carries NVMM audio");
    if (sink) {
        GstCaps *raw = s16le_caps(FALSE);
        GstCaps *nvmm = s16le_caps(TRUE);
        CHECK(gst_caps_can_intersect(sink, raw), "sink_%u accepts raw S16LE");
        CHECK(gst_caps_can_intersect(sink, nvmm), "sink_%u accepts NVMM S16LE");
        gst_caps_unref(raw);
        gst_caps_unref(nvmm);
        gst_caps_unref(sink);
    }
    if (src)
        gst_caps_unref(src);
    gst_object_unref(e);
}

typedef struct {
    GstElement *mux;
    GstPad *sinks[2];
    GstPad *push[2];
    GstPad *src;
    GstPad *recv;
    RecvCtx ctx;
} AudioRig;

/* nvstreammux with n sink_%u (or sink_audio_%u) pads fed by push pads. */
static gboolean rig_up(AudioRig *r, guint n, guint batch, gint timeout_us, gboolean aux,
                       gboolean nvmm)
{
    GstCaps *caps = s16le_caps(nvmm);
    gboolean ok = TRUE;
    memset(r, 0, sizeof(*r));
    r->ctx.q = g_async_queue_new();
    r->mux = gst_element_factory_make("nvstreammux", NULL);
    if (!r->mux) {
        gst_caps_unref(caps);
        return FALSE;
    }
    g_object_set(r->mux, "batch-size", batch, "batched-push-timeout", timeout_us, NULL);
    for (guint i = 0; i < n; i++) {
        gchar *name = g_strdup_printf(aux ? "sink_audio_%u" : "sink_%u", i);
        r->sinks[i] = gst_element_request_pad_simple(r->mux, name);
        g_free(name);
        r->push[i] = make_push_pad("push");
        if (!r->sinks[i] || gst_pad_link(r->push[i], r->sinks[i]) != GST_PAD_LINK_OK)
            ok = FALSE;
    }
    r->src = gst_element_get_static_pad(r->mux, aux ? "src_audio" : "src");
    r->recv = make_recv_pad(&r->ctx);
    if (!r->src || gst_pad_link(r->src, r->recv) != GST_PAD_LINK_OK)
        ok = FALSE;
    if (gst_element_set_state(r->mux, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        ok = FALSE;
    for (guint i = 0; ok && i < n; i++) {
        gchar *sid = g_strdup_printf("a%u", i);
        if (!push_preamble(r->push[i], caps, sid))
            ok = FALSE;
        g_free(sid);
    }
    gst_caps_unref(caps);
    return ok;
}

static void rig_down(AudioRig *r)
{
    GstBuffer *b;
    if (r->mux)
        gst_element_set_state(r->mux, GST_STATE_NULL);
    for (guint i = 0; i < 2; i++) {
        drop_pad(r->push[i]);
        if (r->sinks[i])
            gst_object_unref(r->sinks[i]);
    }
    drop_pad(r->recv);
    if (r->src)
        gst_object_unref(r->src);
    while ((b = g_async_queue_try_pop(r->ctx.q)) != NULL)
        gst_buffer_unref(b);
    g_async_queue_unref(r->ctx.q);
    if (r->mux)
        gst_object_unref(r->mux);
}

/* G1 + G2 + G3: two sources on sink_%u -> NvBufAudio + audio batch meta on src. */
static void test_sink_pads_audio_batch_on_src(void)
{
    AudioRig r;
    GstBuffer *out;
    NvBufAudio ab;
    CHECK(rig_up(&r, 2, 2, 4000000, FALSE, FALSE), "rig sink_%u audio x2");
    CHECK(gst_pad_push(r.push[0], make_pcm(480, 0, 1000)) == GST_FLOW_OK, "push src0");
    CHECK(gst_pad_push(r.push[1], make_pcm(480, 100, 2000)) == GST_FLOW_OK, "push src1");
    out = wait_buf(r.ctx.q, 2000);
    CHECK(out != NULL, "audio batch on src from sink_%u pads");
    if (out) {
        GstCaps *caps = gst_pad_get_current_caps(r.recv);
        CHECK(caps && caps_has(caps, "audio/x-raw(memory:NVMM)"), "src caps NVMM audio");
        CHECK(caps && caps_has(caps, "S16LE") && caps_has(caps, "48000"), "src caps keep params");
        if (caps)
            gst_caps_unref(caps);
        CHECK(map_audio(out, &ab), "src payload is NvBufAudio");
        CHECK(ab.numFilled == 2, "numFilled 2");
        CHECK(ab.batchSize == 2, "batchSize = batch-size");
        if (ab.audioBuffers && ab.numFilled == 2) {
            for (guint i = 0; i < 2; i++) {
                NvBufAudioParams *p = &ab.audioBuffers[i];
                CHECK(p->padId == i && p->sourceId == i, "padId/sourceId from sink_%u");
                CHECK(p->format == NVBUF_AUDIO_S16LE && p->rate == 48000 && p->channels == 1,
                      "entry audio params");
                CHECK(p->layout == NVBUF_AUDIO_INTERLEAVED, "entry layout");
                CHECK(p->bpf == 2, "bpf = sample size * channels");
                CHECK(p->dataSize == 960 && p->dataPtr != NULL, "entry data");
                CHECK(p->bufPts == (i == 0 ? 1000u : 2000u), "entry bufPts");
                if (p->dataPtr && p->dataSize >= 4)
                    CHECK(((gint16 *)p->dataPtr)[1] == (gint16)(i * 100 + 1), "entry PCM");
            }
        }
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        CHECK(bm != NULL, "audio batch carries NvDsBatchMeta");
        if (bm) {
            CHECK(bm->max_frames_in_batch == 2, "max_frames_in_batch = batch-size");
            CHECK(bm->num_frames_in_batch == 2, "num_frames_in_batch 2");
            CHECK(g_list_length(bm->frame_meta_list) == 2, "2 audio frame metas");
            for (guint i = 0; i < 2; i++) {
                NvDsAudioFrameMeta *fm = nth_audio_frame(bm, i);
                CHECK(fm != NULL, "audio frame meta");
                if (!fm)
                    continue;
                CHECK(fm->pad_index == i && fm->source_id == i, "frame pad_index/source_id");
                CHECK(fm->batch_id == i, "frame batch_id");
                CHECK(fm->frame_num == 0, "first frame_num 0");
                CHECK(fm->buf_pts == (i == 0 ? 1000u : 2000u), "frame buf_pts");
                CHECK(fm->ntp_timestamp != 0, "attach-sys-ts ntp");
                CHECK(fm->num_samples_per_frame == 480, "num_samples_per_frame");
                CHECK(fm->sample_rate == 48000 && fm->num_channels == 1, "rate/channels");
                CHECK(fm->format == NVBUF_AUDIO_S16LE, "frame format");
                CHECK(fm->layout == NVBUF_AUDIO_INTERLEAVED, "frame layout");
            }
        }
        gst_buffer_unref(out);
    }
    /* per-source frame counter advances on the next batch */
    CHECK(gst_pad_push(r.push[0], make_pcm(480, 0, 3000)) == GST_FLOW_OK, "push src0 #2");
    CHECK(gst_pad_push(r.push[1], make_pcm(480, 0, 4000)) == GST_FLOW_OK, "push src1 #2");
    out = wait_buf(r.ctx.q, 2000);
    CHECK(out != NULL, "second audio batch");
    if (out) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        NvDsAudioFrameMeta *fm = bm ? nth_audio_frame(bm, 0) : NULL;
        CHECK(fm && fm->frame_num == 1, "frame_num 1 on second buffer");
        /* a copied buffer carries an independent copy of the audio batch meta */
        GstBuffer *dup = gst_buffer_copy(out);
        NvDsBatchMeta *dm = gst_buffer_get_nvds_batch_meta(dup);
        CHECK(dm != NULL && dm != bm, "batch meta copied with the buffer");
        if (dm) {
            NvDsAudioFrameMeta *dfm = nth_audio_frame(dm, 1);
            CHECK(dm->num_frames_in_batch == 2, "copied num_frames_in_batch");
            CHECK(dfm && dfm->source_id == 1 && dfm->buf_pts == 4000, "copied audio frame");
        }
        gst_buffer_unref(dup);
        gst_buffer_unref(out);
    }
    rig_down(&r);
}

/* G3: a partial (timeout) batch still reports the configured batchSize. */
static void test_partial_batch_batchsize(void)
{
    AudioRig r;
    GstBuffer *out;
    NvBufAudio ab;
    CHECK(rig_up(&r, 1, 4, 20000, FALSE, FALSE), "rig batch-size 4");
    CHECK(gst_pad_push(r.push[0], make_pcm(160, 0, 0)) == GST_FLOW_OK, "push one");
    out = wait_buf(r.ctx.q, 2000);
    CHECK(out != NULL, "partial batch flushed on timeout");
    if (out) {
        CHECK(map_audio(out, &ab), "NvBufAudio");
        CHECK(ab.numFilled == 1, "partial numFilled 1");
        CHECK(ab.batchSize == 4, "partial batchSize = batch-size 4");
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        CHECK(bm && bm->max_frames_in_batch == 4 && bm->num_frames_in_batch == 1,
              "partial batch meta");
        gst_buffer_unref(out);
    }
    rig_down(&r);
}

/* G2 on the mainstream sink_audio_%u -> src_audio extension. */
static void test_aux_pads_carry_meta(void)
{
    AudioRig r;
    GstBuffer *out;
    CHECK(rig_up(&r, 1, 1, 33000, TRUE, FALSE), "rig sink_audio_0");
    CHECK(gst_pad_push(r.push[0], make_pcm(240, 0, 500)) == GST_FLOW_OK, "push aux");
    out = wait_buf(r.ctx.q, 2000);
    CHECK(out != NULL, "src_audio batch");
    if (out) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        NvDsAudioFrameMeta *fm = bm ? nth_audio_frame(bm, 0) : NULL;
        CHECK(bm != NULL, "src_audio batch carries NvDsBatchMeta");
        CHECK(fm && fm->num_samples_per_frame == 240 && fm->buf_pts == 500, "aux frame meta");
        gst_buffer_unref(out);
    }
    rig_down(&r);
}

/* G4: NVMM audio input (output of another nvstreammux) is re-batched. */
static void test_nvmm_rebatch(void)
{
    AudioRig up, down;
    GstBuffer *in = NULL, *out;
    NvBufAudio ab;
    CHECK(rig_up(&up, 2, 2, 4000000, FALSE, FALSE), "upstream mux");
    CHECK(gst_pad_push(up.push[0], make_pcm(480, 0, 1000)) == GST_FLOW_OK, "up push 0");
    CHECK(gst_pad_push(up.push[1], make_pcm(480, 100, 2000)) == GST_FLOW_OK, "up push 1");
    in = wait_buf(up.ctx.q, 2000);
    CHECK(in != NULL, "upstream batch");
    /* downstream: batch-size 2 and a long timeout; one 2-entry NVMM input
     * fills the batch (entries count, not buffers). */
    CHECK(rig_up(&down, 1, 2, 4000000, FALSE, TRUE), "downstream mux NVMM input");
    if (in) {
        CHECK(gst_pad_push(down.push[0], in) == GST_FLOW_OK, "push NVMM batch");
        out = wait_buf(down.ctx.q, 2000);
        CHECK(out != NULL, "re-batched output without waiting for timeout");
        if (out) {
            CHECK(map_audio(out, &ab), "NvBufAudio");
            CHECK(ab.numFilled == 2, "input entries appended");
            if (ab.audioBuffers && ab.numFilled == 2) {
                for (guint i = 0; i < 2; i++) {
                    NvBufAudioParams *p = &ab.audioBuffers[i];
                    CHECK(p->sourceId == i, "upstream sourceId kept");
                    CHECK(p->dataSize == 960 && p->dataPtr, "upstream data kept");
                    if (p->dataPtr && p->dataSize >= 4)
                        CHECK(((gint16 *)p->dataPtr)[1] == (gint16)(i * 100 + 1),
                              "upstream PCM kept");
                    CHECK(p->bufPts == (i == 0 ? 1000u : 2000u), "upstream bufPts kept");
                }
            }
            NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
            CHECK(bm && bm->num_frames_in_batch == 2, "input frame metas copied");
            for (guint i = 0; bm && i < 2; i++) {
                NvDsAudioFrameMeta *fm = nth_audio_frame(bm, i);
                CHECK(fm && fm->source_id == i && fm->batch_id == i, "copied frame ids");
                CHECK(fm && fm->num_samples_per_frame == 480, "copied frame samples");
            }
            gst_buffer_unref(out);
        }
    }
    rig_down(&down);
    rig_down(&up);
}

/* G5: one mux is audio XOR video on sink_%u. */
static void test_audio_xor_video(void)
{
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    GstPad *s0, *s1;
    GstSegment seg;
    GstCaps *v = nv12_caps(), *a = s16le_caps(FALSE);
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 2, NULL);
    s0 = gst_element_request_pad_simple(mux, "sink_%u");
    s1 = gst_element_request_pad_simple(mux, "sink_%u");
    CHECK(s0 && s1, "two sink_%u pads");
    gst_element_set_state(mux, GST_STATE_PAUSED);
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (s0 && s1) {
        CHECK(gst_pad_send_event(s0, gst_event_new_stream_start("v")), "stream-start v");
        CHECK(gst_pad_send_event(s0, gst_event_new_caps(v)), "video caps accepted on sink_0");
        CHECK(gst_pad_send_event(s1, gst_event_new_stream_start("a")), "stream-start a");
        CHECK(!gst_pad_send_event(s1, gst_event_new_caps(a)),
              "audio caps refused once the mux carries video");
    }
    gst_caps_unref(v);
    gst_caps_unref(a);
    gst_element_set_state(mux, GST_STATE_NULL);
    if (s0)
        gst_object_unref(s0);
    if (s1)
        gst_object_unref(s1);
    gst_object_unref(mux);
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

/* DS call-site shape (deepstream_audio_test.py): audio branch -> mux sink_%u,
 * mux src -> NVMM audio capsfilter. Runs only with audiotestsrc present. */
static void test_ds_pipeline_shape(void)
{
    const char *desc =
        "audiotestsrc num-buffers=6 samplesperbuffer=441 ! "
        "audio/x-raw,format=S16LE,layout=interleaved,rate=44100,channels=1 ! m.sink_0 "
        "audiotestsrc num-buffers=6 samplesperbuffer=441 ! "
        "audio/x-raw,format=S16LE,layout=interleaved,rate=44100,channels=1 ! m.sink_1 "
        "nvstreammux name=m batch-size=2 ! "
        "capsfilter caps=\"audio/x-raw(memory:NVMM),rate=44100\" ! fakesink name=out";
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;
    if (!have_factory("audiotestsrc") || !have_factory("fakesink")) {
        printf("note: audiotestsrc/fakesink missing; DS pipeline-shape check skipped\n");
        return;
    }
    pipe = gst_parse_launch(desc, &err);
    CHECK(pipe != NULL && err == NULL, "parse DS-shaped audio pipeline");
    if (err)
        g_error_free(err);
    if (!pipe)
        return;
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS,
          "sink_%u audio pipeline reaches EOS without error");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gst_message_parse_error(msg, &e, NULL);
        fprintf(stderr, "pipeline error: %s\n", e ? e->message : "?");
        if (e)
            g_error_free(e);
    }
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux");
    test_sink_template_takes_audio();
    test_sink_pads_audio_batch_on_src();
    test_partial_batch_batchsize();
    test_aux_pads_carry_meta();
    test_nvmm_rebatch();
    test_audio_xor_video();
    test_ds_pipeline_shape();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux_audio_ds: all checks passed\n");
    return 0;
}
