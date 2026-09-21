/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvstreammux audio pads (issue #268).
 *
 * Derived BEFORE implementation from:
 *   - GitHub #268 / PARITY §4 Audio mux: at least one audio sink pad
 *     (documented name sink_audio_%u) that accepts audio/x-raw; muxes into
 *     the output without dropping video. Fork gstnvstreammux_audio.cpp is
 *     the read-only contract (NvBufAudio batch wrap, S16LE/F32LE
 *     interleaved). Do not rewrite HIP video compose (#181).
 *   - NVIDIA pad templates in gstnvstreammux.cpp: audio/x-raw
 *     format={S16LE,F32LE} layout=interleaved; src audio is
 *     audio/x-raw(memory:NVMM) wrapping NvBufAudio.
 *   - v1 documents sink_audio_%u + always src_audio so video sink_%u/src
 *     keep working on the same element (NVIDIA mux is audio XOR video).
 *
 * PLAYING videotestsrc+audiotestsrc is test_nvstreammux_audio_live.c
 * (SKIP without audiotestsrc).
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvstreammux.h"
#include "nvbufaudio.h"
#include "nvbufsurface.h"
#include "gstnvdsmeta.h"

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

static GstCaps *nv12_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static GstCaps *s16le_caps(void)
{
    return gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout",
                               G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, 48000, "channels",
                               G_TYPE_INT, 1, NULL);
}

static GstBuffer *make_nv12_buffer(gint w, gint h, guint8 yval)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        guint8 *y = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint ys = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        for (gint row = 0; row < h; row++)
            memset(y + row * ys, yval, (size_t)w);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(&f, 1);
        gint uvs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 1);
        for (gint row = 0; row < h / 2; row++)
            memset(uv + row * uvs, 128, (size_t)w);
        gst_video_frame_unmap(&f);
    }
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static GstBuffer *make_s16le_buffer(guint n_samples)
{
    gsize sz = (gsize)n_samples * sizeof(gint16);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, sz, NULL);
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gint16 *s = (gint16 *)map.data;
        for (guint i = 0; i < n_samples; i++)
            s[i] = (gint16)(i & 0x7fff);
        gst_buffer_unmap(buf, &map);
    }
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = gst_util_uint64_scale(n_samples, GST_SECOND, 48000);
    return buf;
}

static gboolean push_preamble(GstPad *src, GstCaps *caps, const char *sid)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start(sid)))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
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

static void test_audio_pad_templates(void)
{
    GstElement *e = gst_element_factory_make("nvstreammux", NULL);
    GstCaps *sink_a, *src_a, *sink_v, *src_v;
    CHECK(e != NULL, "factory nvstreammux");
    if (!e)
        return;
    sink_a = pad_template_caps(e, "sink_audio_%u");
    src_a = pad_template_caps(e, "src_audio");
    sink_v = pad_template_caps(e, "sink_%u");
    src_v = pad_template_caps(e, "src");
    CHECK(sink_a != NULL, "sink_audio_%u template");
    CHECK(src_a != NULL, "src_audio template");
    CHECK(caps_has(sink_a, "audio/x-raw"), "sink_audio accepts audio/x-raw");
    CHECK(caps_has(sink_a, "S16LE"), "sink_audio S16LE");
    CHECK(caps_has(sink_a, "F32LE"), "sink_audio F32LE");
    CHECK(caps_has(src_a, "audio/x-raw"), "src_audio audio/x-raw");
    CHECK(sink_v != NULL && caps_has(sink_v, "video/x-raw"), "video sink_%u still video");
    CHECK(src_v != NULL && caps_has(src_v, "video/x-raw"), "video src still video");
    if (sink_a)
        gst_caps_unref(sink_a);
    if (src_a)
        gst_caps_unref(src_a);
    if (sink_v)
        gst_caps_unref(sink_v);
    if (src_v)
        gst_caps_unref(src_v);
    gst_object_unref(e);
}

static void test_request_sink_audio(void)
{
    GstElement *e = gst_element_factory_make("nvstreammux", NULL);
    GstPad *a0, *src_a, *v0, *src;
    if (!e)
        return;
    a0 = gst_element_request_pad_simple(e, "sink_audio_0");
    CHECK(a0 != NULL, "request sink_audio_0");
    if (a0)
        CHECK(g_strcmp0(GST_PAD_NAME(a0), "sink_audio_0") == 0, "sink_audio_0 name");
    src_a = gst_element_get_static_pad(e, "src_audio");
    CHECK(src_a != NULL, "always src_audio");
    v0 = gst_element_request_pad_simple(e, "sink_0");
    CHECK(v0 != NULL, "video sink_0 still requestable with audio pad");
    src = gst_element_get_static_pad(e, "src");
    CHECK(src != NULL, "video src still present");
    if (a0)
        gst_object_unref(a0);
    if (src_a)
        gst_object_unref(src_a);
    if (v0)
        gst_object_unref(v0);
    if (src)
        gst_object_unref(src);
    gst_object_unref(e);
}

static void test_audio_batch_push_pull(void)
{
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    GstPad *asink, *asrc, *push, *recv;
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstCaps *caps;
    GstBuffer *in, *out;
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1, "batched-push-timeout", 33000, NULL);
    asink = gst_element_request_pad_simple(mux, "sink_audio_0");
    asrc = gst_element_get_static_pad(mux, "src_audio");
    CHECK(asink && asrc, "audio pads");
    push = make_push_pad("src");
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, asink) == GST_PAD_LINK_OK, "link into sink_audio_0");
    CHECK(gst_pad_link(asrc, recv) == GST_PAD_LINK_OK, "link src_audio");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = s16le_caps();
    CHECK(push_preamble(push, caps, "mux-audio"), "audio preamble");
    in = make_s16le_buffer(480);
    CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push S16LE");
    out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "pulled audio batch");
    if (out) {
        GstMapInfo map;
        if (gst_buffer_map(out, &map, GST_MAP_READ)) {
            NvBufAudio *ab;
            CHECK(map.size >= sizeof(NvBufAudio), "payload is NvBufAudio");
            ab = (NvBufAudio *)map.data;
            CHECK(ab->numFilled >= 1, "NvBufAudio.numFilled >= 1");
            CHECK(ab->audioBuffers != NULL, "audioBuffers");
            if (ab->audioBuffers && ab->numFilled >= 1) {
                CHECK(ab->audioBuffers[0].format == NVBUF_AUDIO_S16LE, "S16LE format");
                CHECK(ab->audioBuffers[0].rate == 48000, "rate 48000");
                CHECK(ab->audioBuffers[0].channels == 1, "channels 1");
                CHECK(ab->audioBuffers[0].layout == NVBUF_AUDIO_INTERLEAVED, "interleaved");
                CHECK(ab->audioBuffers[0].dataPtr != NULL, "dataPtr");
                CHECK(ab->audioBuffers[0].dataSize >= 480 * sizeof(gint16), "dataSize");
                if (ab->audioBuffers[0].dataPtr &&
                    ab->audioBuffers[0].dataSize >= sizeof(gint16) * 2) {
                    const gint16 *s = (const gint16 *)ab->audioBuffers[0].dataPtr;
                    CHECK(s[0] == 0 && s[1] == 1, "PCM copied into NvBufAudio");
                }
                CHECK(ab->audioBuffers[0].padId == 0, "padId from sink_audio_0");
                CHECK(ab->audioBuffers[0].sourceId == 0, "sourceId from sink_audio_0");
            }
            gst_buffer_unmap(out, &map);
        }
        else {
            CHECK(0, "map audio output");
        }
        gst_buffer_unref(out);
    }
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_element_set_state(mux, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    if (asink)
        gst_object_unref(asink);
    if (asrc)
        gst_object_unref(asrc);
    gst_object_unref(mux);
}

static void test_video_not_dropped_with_audio(void)
{
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    GstPad *vsink, *asink, *vsrc, *asrc, *vpush, *apush, *vrecv, *arecv;
    RecvCtx vctx = {.q = g_async_queue_new()};
    RecvCtx actx = {.q = g_async_queue_new()};
    GstCaps *vcaps, *acaps;
    GstBuffer *vout, *aout;
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1, "width", 16, "height", 16, "batched-push-timeout", 33000,
                 NULL);
    vsink = gst_element_request_pad_simple(mux, "sink_0");
    asink = gst_element_request_pad_simple(mux, "sink_audio_0");
    vsrc = gst_element_get_static_pad(mux, "src");
    asrc = gst_element_get_static_pad(mux, "src_audio");
    CHECK(vsink && asink && vsrc && asrc, "video+audio pads");
    vpush = make_push_pad("vsrc");
    apush = make_push_pad("asrc");
    vrecv = make_recv_pad(&vctx);
    arecv = make_recv_pad(&actx);
    CHECK(gst_pad_link(vpush, vsink) == GST_PAD_LINK_OK, "link video");
    CHECK(gst_pad_link(apush, asink) == GST_PAD_LINK_OK, "link audio");
    CHECK(gst_pad_link(vsrc, vrecv) == GST_PAD_LINK_OK, "link video src");
    CHECK(gst_pad_link(asrc, arecv) == GST_PAD_LINK_OK, "link src_audio");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    vcaps = nv12_caps(16, 16);
    acaps = s16le_caps();
    CHECK(push_preamble(vpush, vcaps, "mux-v"), "video preamble");
    CHECK(push_preamble(apush, acaps, "mux-a"), "audio preamble");
    CHECK(gst_pad_push(vpush, make_nv12_buffer(16, 16, 90)) == GST_FLOW_OK, "push video");
    CHECK(gst_pad_push(apush, make_s16le_buffer(160)) == GST_FLOW_OK, "push audio");
    vout = wait_buf(vctx.q, 2000);
    aout = wait_buf(actx.q, 2000);
    CHECK(vout != NULL, "video still emitted with audio pad linked");
    CHECK(aout != NULL, "audio batch emitted alongside video");
    if (vout) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(vout);
        CHECK(bm != NULL && bm->num_frames_in_batch >= 1, "video batch meta");
        gst_buffer_unref(vout);
    }
    if (aout) {
        GstMapInfo map;
        if (gst_buffer_map(aout, &map, GST_MAP_READ) && map.size >= sizeof(NvBufAudio)) {
            NvBufAudio *ab = (NvBufAudio *)map.data;
            CHECK(ab->numFilled >= 1, "audio numFilled with video present");
            gst_buffer_unmap(aout, &map);
        }
        gst_buffer_unref(aout);
    }
    gst_caps_unref(vcaps);
    gst_caps_unref(acaps);
    g_async_queue_unref(vctx.q);
    g_async_queue_unref(actx.q);
    gst_element_set_state(mux, GST_STATE_NULL);
    gst_pad_set_active(vpush, FALSE);
    gst_pad_set_active(apush, FALSE);
    gst_pad_set_active(vrecv, FALSE);
    gst_pad_set_active(arecv, FALSE);
    gst_object_unref(vpush);
    gst_object_unref(apush);
    gst_object_unref(vrecv);
    gst_object_unref(arecv);
    if (vsink)
        gst_object_unref(vsink);
    if (asink)
        gst_object_unref(asink);
    if (vsrc)
        gst_object_unref(vsrc);
    if (asrc)
        gst_object_unref(asrc);
    gst_object_unref(mux);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux");
    test_audio_pad_templates();
    test_request_sink_audio();
    test_audio_batch_push_pull();
    test_video_not_dropped_with_audio();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux_audio: all checks passed\n");
    return 0;
}
