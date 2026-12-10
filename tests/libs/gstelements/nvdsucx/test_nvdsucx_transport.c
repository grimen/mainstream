/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Loopback transfer contract for the nvdsucx elements, on whichever backend
 * the build has (OSS UCX, or the documented host TCP fallback).
 *
 * Derived from the public DS 9.1 Gst-NvDsUcx page and the Apache
 * deepstream-ucx-test sample: a client sink feeds a server source and a
 * server sink feeds client sources (num-conns of them). Buffers arrive with
 * their bytes, PTS and duration; the sender's caps become the receiver's caps;
 * DeepStream batch metadata and SEI user metadata travel with the frame;
 * buf-type=1 carries NvBufAudio batches; EOS reaches the receiver and the
 * sender. patches/ucx-nvmm-caps.md: a server source adds memory:NVMM only when
 * the downstream rejects the original caps.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvdsseimeta.h"
#include "gstnvdsucx.h"
#include "nvbufaudio.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static guint16 free_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof(addr);
    guint16 port = 0;
    if (fd < 0)
        return 0;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &len) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

typedef struct {
    GstElement *pipe;
    GstAppSrc *appsrc;
    GstAppSink *appsink;
} Side;

static Side launch(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static Side launch(const char *fmt, ...)
{
    Side s = {0};
    GError *err = NULL;
    va_list ap;
    gchar *desc;
    GstElement *e;
    va_start(ap, fmt);
    desc = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    s.pipe = gst_parse_launch(desc, &err);
    if (!s.pipe)
        fprintf(stderr, "parse '%s': %s\n", desc, err ? err->message : "?");
    g_clear_error(&err);
    g_free(desc);
    if (!s.pipe)
        return s;
    e = gst_bin_get_by_name(GST_BIN(s.pipe), "up");
    s.appsrc = e ? GST_APP_SRC(e) : NULL;
    e = gst_bin_get_by_name(GST_BIN(s.pipe), "down");
    s.appsink = e ? GST_APP_SINK(e) : NULL;
    return s;
}

static gboolean play(Side *s)
{
    return s->pipe && gst_element_set_state(s->pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
}

static void side_free(Side *s)
{
    if (s->pipe)
        gst_element_set_state(s->pipe, GST_STATE_NULL);
    if (s->appsrc)
        gst_object_unref(s->appsrc);
    if (s->appsink)
        gst_object_unref(s->appsink);
    if (s->pipe)
        gst_object_unref(s->pipe);
    memset(s, 0, sizeof(*s));
}

/* Returns the type of the first EOS/ERROR message, or 0 on timeout. */
static GstMessageType wait_bus(Side *s, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(s->pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, timeout, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    GstMessageType t = m ? GST_MESSAGE_TYPE(m) : 0;
    if (m && t == GST_MESSAGE_ERROR && g_getenv("NVDSUCX_TEST_VERBOSE")) {
        GError *e = NULL;
        gst_message_parse_error(m, &e, NULL);
        fprintf(stderr, "bus error from %s: %s\n", GST_OBJECT_NAME(GST_MESSAGE_SRC(m)),
                e ? e->message : "?");
        g_clear_error(&e);
    }
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    return t;
}

static gboolean has_error(Side *s)
{
    GstBus *bus = gst_element_get_bus(s->pipe);
    GstMessage *m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    gboolean found = m != NULL;
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    return found;
}

static GstBuffer *host_buffer(const char *bytes, gsize n, GstClockTime pts, GstClockTime dur)
{
    GstBuffer *b = gst_buffer_new_allocate(NULL, n, NULL);
    if (n)
        gst_buffer_fill(b, 0, bytes, n);
    GST_BUFFER_PTS(b) = pts;
    GST_BUFFER_DURATION(b) = dur;
    return b;
}

static gboolean buffer_equals(GstBuffer *b, const char *bytes, gsize n)
{
    GstMapInfo m;
    gboolean ok;
    if (!gst_buffer_map(b, &m, GST_MAP_READ))
        return FALSE;
    ok = m.size == n && (n == 0 || memcmp(m.data, bytes, n) == 0);
    gst_buffer_unmap(b, &m);
    return ok;
}

/* Client sink -> server source (the DS mode-1 direction): bytes, timestamps,
 * caps, and EOS (including the sender-side EOS after the receiver drained). */
static void test_client_to_server_video(void)
{
    static const char *frames[] = {"frame-zero", "frame-one!", "frame-two?"};
    const char *caps_str = "video/x-raw,format=GRAY8,width=5,height=2,framerate=10/1";
    guint16 port = free_port();
    Side rx, tx;
    GstCaps *want = gst_caps_from_string(caps_str);
    const char *backend = gst_nvdsucx_have_ucx() ? "ucx" : "tcp";
    GstElement *ucx;
    rx = launch("nvdsucxserversrc name=ucx addr=127.0.0.1 port=%u ! appsink name=down sync=false",
                port);
    ucx = gst_bin_get_by_name(GST_BIN(rx.pipe), "ucx");
    CHECK(strcmp(gst_nvdsucx_io_backend_name(NULL), "none") == 0, "no element, no backend");
    CHECK(strcmp(gst_nvdsucx_io_backend_name(ucx), "none") == 0, "no backend before start");
    CHECK(play(&rx), "server source starts listening");
    CHECK(strcmp(gst_nvdsucx_io_backend_name(ucx), backend) == 0, "backend reported after start");
    gst_object_unref(ucx);
    tx = launch("appsrc name=up format=time caps=%s ! nvdsucxclientsink addr=127.0.0.1 port=%u",
                caps_str, port);
    CHECK(play(&tx), "client sink connects");
    for (guint i = 0; i < G_N_ELEMENTS(frames); i++)
        gst_app_src_push_buffer(tx.appsrc,
                                host_buffer(frames[i], 10, (i + 1) * GST_SECOND, GST_SECOND / 10));
    gst_app_src_end_of_stream(tx.appsrc);
    for (guint i = 0; i < G_N_ELEMENTS(frames); i++) {
        GstSample *s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
        GstBuffer *b = s ? gst_sample_get_buffer(s) : NULL;
        CHECK(s != NULL, "server source delivered every frame");
        if (!s)
            break;
        CHECK(buffer_equals(b, frames[i], 10), "frame bytes survive in order");
        CHECK(GST_BUFFER_PTS(b) == (i + 1) * GST_SECOND, "PTS preserved");
        CHECK(GST_BUFFER_DURATION(b) == GST_SECOND / 10, "duration preserved");
        CHECK(gst_caps_is_equal(gst_sample_get_caps(s), want), "receiver caps = sender caps");
        gst_sample_unref(s);
    }
    CHECK(gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND) == NULL &&
              gst_app_sink_is_eos(rx.appsink),
          "EOS reaches the server source's downstream");
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "client sink completes EOS");
    gst_caps_unref(want);
    side_free(&tx);
    side_free(&rx);
}

/* Server sink -> client source with buf-type=text, an empty buffer, and no
 * timestamps; the DS mode-0 direction. */
static void test_server_to_client_text(void)
{
    const char *caps_str = "text/x-raw,format=utf8";
    guint16 port = free_port();
    Side rx, tx;
    GstSample *s;
    tx = launch("appsrc name=up format=time caps=%s ! nvdsucxserversink name=ucx addr=127.0.0.1 "
                "port=%u buf-type=text",
                caps_str, port);
    CHECK(play(&tx), "server sink starts listening");
    rx = launch("nvdsucxclientsrc addr=127.0.0.1 port=%u buf-type=text ! appsink name=down "
                "sync=false",
                port);
    CHECK(play(&rx), "client source connects");
    gst_app_src_push_buffer(tx.appsrc,
                            host_buffer("hello", 5, GST_CLOCK_TIME_NONE, GST_CLOCK_TIME_NONE));
    gst_app_src_push_buffer(tx.appsrc, host_buffer(NULL, 0, 7 * GST_SECOND, GST_CLOCK_TIME_NONE));
    gst_app_src_end_of_stream(tx.appsrc);
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s && buffer_equals(gst_sample_get_buffer(s), "hello", 5), "text payload delivered");
    if (s) {
        GstStructure *st = gst_caps_get_structure(gst_sample_get_caps(s), 0);
        CHECK(gst_structure_has_name(st, "text/x-raw"), "text caps delivered");
        gst_sample_unref(s);
    }
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s && buffer_equals(gst_sample_get_buffer(s), NULL, 0) &&
              GST_BUFFER_PTS(gst_sample_get_buffer(s)) == 7 * GST_SECOND,
          "an empty buffer is delivered as an empty buffer with its PTS");
    if (s)
        gst_sample_unref(s);
    CHECK(gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND) == NULL &&
              gst_app_sink_is_eos(rx.appsink),
          "EOS reaches the client source's downstream");
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "server sink completes EOS");
    side_free(&rx);
    side_free(&tx);
}

/* A sender that never negotiated caps still delivers its bytes. */
static void test_sender_without_caps(void)
{
    guint16 port = free_port();
    Side rx, tx;
    GstSample *s;
    rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u ! appsink name=down sync=false", port);
    CHECK(play(&rx), "server source starts listening");
    tx = launch("appsrc name=up format=time ! nvdsucxclientsink addr=127.0.0.1 port=%u", port);
    CHECK(play(&tx), "client sink connects");
    gst_app_src_push_buffer(tx.appsrc, host_buffer("raw!", 4, GST_SECOND, 0));
    gst_app_src_end_of_stream(tx.appsrc);
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s && buffer_equals(gst_sample_get_buffer(s), "raw!", 4), "caps-less bytes delivered");
    if (s)
        gst_sample_unref(s);
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "caps-less sender EOS");
    side_free(&tx);
    side_free(&rx);
}

/* EOS before any frame still completes on both ends. */
static void test_eos_without_frames(void)
{
    guint16 port = free_port();
    Side rx, tx;
    tx = launch("appsrc name=up format=time caps=video/x-raw,format=GRAY8,width=2,height=2 ! "
                "nvdsucxserversink addr=127.0.0.1 port=%u",
                port);
    CHECK(play(&tx), "server sink starts listening");
    rx = launch("nvdsucxclientsrc addr=127.0.0.1 port=%u ! appsink name=down sync=false", port);
    CHECK(play(&rx), "client source connects");
    gst_app_src_end_of_stream(tx.appsrc);
    CHECK(wait_bus(&rx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "receiver reaches EOS with no frames");
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "sender reaches EOS with no frames");
    side_free(&rx);
    side_free(&tx);
}

/* A live receiver paused while waiting for the next frame resumes on PLAYING
 * and still receives the frames that follow. */
static void test_receiver_pause_resume(void)
{
    guint16 port = free_port();
    Side rx, tx;
    GstSample *s;
    tx = launch("appsrc name=up format=time caps=application/x-test ! nvdsucxserversink "
                "addr=127.0.0.1 port=%u",
                port);
    CHECK(play(&tx), "server sink starts listening");
    rx = launch("nvdsucxclientsrc addr=127.0.0.1 port=%u ! appsink name=down sync=false "
                "async=false",
                port);
    CHECK(play(&rx), "client source connects");
    gst_app_src_push_buffer(tx.appsrc, host_buffer("one", 3, 0, 0));
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s && buffer_equals(gst_sample_get_buffer(s), "one", 3), "first frame before pause");
    if (s)
        gst_sample_unref(s);
    g_usleep(200 * 1000);
    CHECK(gst_element_set_state(rx.pipe, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE &&
              gst_element_get_state(rx.pipe, NULL, NULL, 5 * GST_SECOND) !=
                  GST_STATE_CHANGE_FAILURE,
          "receiver pauses while waiting");
    CHECK(play(&rx), "receiver resumes");
    gst_app_src_push_buffer(tx.appsrc, host_buffer("two", 3, 0, 0));
    gst_app_src_end_of_stream(tx.appsrc);
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s && buffer_equals(gst_sample_get_buffer(s), "two", 3), "frame after resume");
    if (s)
        gst_sample_unref(s);
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "sender EOS after resume");
    CHECK(!has_error(&rx), "receiver posted no error across pause");
    side_free(&rx);
    side_free(&tx);
}

/* num-conns=2: the server sink broadcasts every frame and EOS to both clients. */
static void test_num_conns_broadcast(void)
{
    guint16 port = free_port();
    Side tx, rx[2];
    tx = launch("appsrc name=up format=time caps=application/x-test ! nvdsucxserversink "
                "addr=127.0.0.1 port=%u num-conns=2",
                port);
    CHECK(play(&tx), "server sink starts listening");
    for (guint i = 0; i < 2; i++) {
        rx[i] =
            launch("nvdsucxclientsrc addr=127.0.0.1 port=%u ! appsink name=down sync=false", port);
        CHECK(play(&rx[i]), "client source connects");
    }
    gst_app_src_push_buffer(tx.appsrc, host_buffer("both", 4, GST_SECOND, GST_SECOND));
    gst_app_src_end_of_stream(tx.appsrc);
    for (guint i = 0; i < 2; i++) {
        GstSample *s = gst_app_sink_try_pull_sample(rx[i].appsink, 5 * GST_SECOND);
        CHECK(s && buffer_equals(gst_sample_get_buffer(s), "both", 4),
              "each client gets the frame");
        if (s)
            gst_sample_unref(s);
        CHECK(gst_app_sink_try_pull_sample(rx[i].appsink, 5 * GST_SECOND) == NULL &&
                  gst_app_sink_is_eos(rx[i].appsink),
              "each client gets EOS");
    }
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "server sink completes EOS");
    for (guint i = 0; i < 2; i++)
        side_free(&rx[i]);
    side_free(&tx);
}

static NvDsBatchMeta *make_batch_meta(void)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    frame->source_id = 5;
    frame->frame_num = 42;
    nvds_add_frame_meta_to_batch(batch, frame);
    obj->class_id = 2;
    obj->confidence = 0.75f;
    obj->rect_params.left = 10;
    obj->rect_params.top = 20;
    obj->rect_params.width = 30;
    obj->rect_params.height = 40;
    g_strlcpy(obj->obj_label, "person", MAX_LABEL_SIZE);
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    return batch;
}

/* DeepStream batch metadata on a host video frame is serialized with the frame
 * and rebuilt on the receiver; a pre-serialized SEI user payload is forwarded
 * byte for byte. */
static void test_metadata_travels(void)
{
    static const char user_sei[] = "opaque-user-sei-payload";
    guint16 port = free_port();
    Side rx, tx;
    GstBuffer *b;
    GstSample *s;
    GstVideoSEIMeta *sei;
    rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u ! appsink name=down sync=false", port);
    CHECK(play(&rx), "server source starts listening");
    tx = launch("appsrc name=up format=time caps=video/x-raw,format=GRAY8,width=4,height=1 ! "
                "nvdsucxclientsink addr=127.0.0.1 port=%u",
                port);
    CHECK(play(&tx), "client sink connects");

    b = host_buffer("abcd", 4, GST_SECOND, 0);
    gst_buffer_add_nvds_meta(b, make_batch_meta(), NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    gst_app_src_push_buffer(tx.appsrc, b);

    b = host_buffer("efgh", 4, 2 * GST_SECOND, 0);
    sei = gst_buffer_add_video_sei_meta(b);
    sei->sei_metadata_type = (guint)GST_USER_SEI_META;
    sei->sei_metadata_size = sizeof(user_sei);
    sei->sei_metadata_ptr = g_memdup2(user_sei, sizeof(user_sei));
    gst_app_src_push_buffer(tx.appsrc, b);
    gst_app_src_end_of_stream(tx.appsrc);

    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s != NULL, "frame with batch meta delivered");
    if (s) {
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(gst_sample_get_buffer(s));
        NvDsFrameMeta *f = batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsObjectMeta *o = f && f->obj_meta_list ? f->obj_meta_list->data : NULL;
        CHECK(buffer_equals(gst_sample_get_buffer(s), "abcd", 4), "frame bytes with meta");
        CHECK(f && f->source_id == 5 && f->frame_num == 42, "frame meta rebuilt");
        CHECK(o && o->class_id == 2 && o->confidence == 0.75f && o->rect_params.left == 10 &&
                  o->rect_params.top == 20 && o->rect_params.width == 30 &&
                  o->rect_params.height == 40 && strcmp(o->obj_label, "person") == 0,
              "object meta rebuilt");
        gst_sample_unref(s);
    }
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s != NULL, "frame with SEI meta delivered");
    if (s) {
        GstVideoSEIMeta *got = gst_buffer_get_video_sei_meta(gst_sample_get_buffer(s));
        CHECK(got && got->sei_metadata_size == sizeof(user_sei) &&
                  memcmp(got->sei_metadata_ptr, user_sei, sizeof(user_sei)) == 0 &&
                  got->sei_metadata_type == (guint)GST_USER_SEI_META,
              "SEI user payload forwarded unchanged");
        gst_sample_unref(s);
    }
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "sender EOS after metadata frames");
    side_free(&tx);
    side_free(&rx);
}

/* buf-type=audio carries an NvBufAudio batch (the deepstream-ucx-test audio
 * mode): parameters and PCM bytes of every filled entry arrive. */
static void test_audio_batch(void)
{
    static guint8 pcm0[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    static guint8 pcm1[4] = {9, 10, 11, 12};
    NvBufAudioParams params[2];
    NvBufAudio batch;
    guint16 port = free_port();
    Side rx, tx;
    GstBuffer *b;
    GstSample *s;
    memset(params, 0, sizeof(params));
    memset(&batch, 0, sizeof(batch));
    params[0].layout = NVBUF_AUDIO_INTERLEAVED;
    params[0].format = NVBUF_AUDIO_S16LE;
    params[0].bpf = 4;
    params[0].channels = 2;
    params[0].rate = 48000;
    params[0].dataSize = sizeof(pcm0);
    params[0].dataPtr = pcm0;
    params[0].padId = 1;
    params[0].sourceId = 3;
    params[0].ntpTimestamp = 1111;
    params[0].bufPts = 2222;
    params[0].duration = 3333;
    params[1] = params[0];
    params[1].channels = 1;
    params[1].bpf = 2;
    params[1].rate = 16000;
    params[1].dataSize = sizeof(pcm1);
    params[1].dataPtr = pcm1;
    params[1].sourceId = 4;
    batch.numFilled = 2;
    batch.batchSize = 2;
    batch.audioBuffers = params;

    tx = launch("appsrc name=up format=time caps=audio/x-raw,format=S16LE,rate=48000,channels=2 ! "
                "nvdsucxserversink addr=127.0.0.1 port=%u buf-type=audio",
                port);
    CHECK(play(&tx), "audio server sink starts listening");
    rx = launch("nvdsucxclientsrc addr=127.0.0.1 port=%u buf-type=audio ! appsink name=down "
                "sync=false",
                port);
    CHECK(play(&rx), "audio client source connects");
    b = gst_buffer_new_memdup(&batch, sizeof(batch));
    GST_BUFFER_PTS(b) = 5 * GST_SECOND;
    gst_app_src_push_buffer(tx.appsrc, b);
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s != NULL, "audio batch delivered");
    if (s) {
        GstMapInfo m;
        GstBuffer *out = gst_sample_get_buffer(s);
        CHECK(GST_BUFFER_PTS(out) == 5 * GST_SECOND, "audio PTS preserved");
        if (gst_buffer_map(out, &m, GST_MAP_READ)) {
            const NvBufAudio *got = (const NvBufAudio *)m.data;
            CHECK(m.size >= sizeof(NvBufAudio) && got->numFilled == 2 && got->audioBuffers,
                  "audio batch has both entries");
            if (m.size >= sizeof(NvBufAudio) && got->numFilled == 2 && got->audioBuffers) {
                for (guint i = 0; i < 2; i++) {
                    const NvBufAudioParams *a = &got->audioBuffers[i], *e = &params[i];
                    CHECK(a->layout == e->layout && a->format == e->format && a->bpf == e->bpf &&
                              a->channels == e->channels && a->rate == e->rate &&
                              a->padId == e->padId && a->sourceId == e->sourceId &&
                              a->ntpTimestamp == e->ntpTimestamp && a->bufPts == e->bufPts &&
                              a->duration == e->duration,
                          "audio entry parameters preserved");
                    CHECK(a->dataSize == e->dataSize && a->dataPtr &&
                              memcmp(a->dataPtr, e->dataPtr, e->dataSize) == 0,
                          "audio entry PCM preserved");
                }
            }
            gst_buffer_unmap(out, &m);
        }
        gst_sample_unref(s);
    }
    gst_app_src_end_of_stream(tx.appsrc);
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "audio sender EOS");
    side_free(&rx);
    side_free(&tx);
}

/* patches/ucx-nvmm-caps.md: the server source keeps the client's caps when the
 * downstream accepts them and adds memory:NVMM when it only accepts NVMM. */
static void test_server_nvmm_negotiation(void)
{
    guint16 port = free_port();
    Side rx, tx;
    GstSample *s;
    rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u ! capsfilter "
                "caps=video/x-raw(memory:NVMM) ! appsink name=down sync=false",
                port);
    CHECK(play(&rx), "server source starts listening");
    tx = launch("appsrc name=up format=time caps=video/x-raw,format=NV12,width=2,height=2 ! "
                "nvdsucxclientsink addr=127.0.0.1 port=%u",
                port);
    CHECK(play(&tx), "client sink connects");
    gst_app_src_push_buffer(tx.appsrc, host_buffer("nv12nv", 6, 0, 0));
    gst_app_src_end_of_stream(tx.appsrc);
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s != NULL, "NVMM-only downstream receives the frame");
    if (s) {
        GstCaps *c = gst_sample_get_caps(s);
        GstCapsFeatures *f = c && gst_caps_get_size(c) ? gst_caps_get_features(c, 0) : NULL;
        CHECK(f && gst_caps_features_contains(f, "memory:NVMM"), "caps carry memory:NVMM");
        CHECK(c && gst_structure_has_name(gst_caps_get_structure(c, 0), "video/x-raw"),
              "media type kept");
        gst_sample_unref(s);
    }
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_EOS, "sender EOS");
    side_free(&tx);
    side_free(&rx);
}

static void surface_free(gpointer data)
{
    NvBufSurfaceDestroy(data);
}

/* A host (system memory) NvBufSurface of the given format and batch. */
static NvBufSurface *make_surface(NvBufSurfaceColorFormat fmt, guint n, guint8 seed)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    p.width = 8;
    p.height = 4;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.colorFormat = fmt;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, n, &p) != 0 || !s)
        return NULL;
    for (guint i = 0; i < n; i++) {
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        if (NvBufSurfaceMap(s, (int)i, -1, NVBUF_MAP_WRITE) != 0) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
        for (guint pl = 0; pl < sp->planeParams.num_planes; pl++)
            for (guint y = 0; y < sp->planeParams.height[pl]; y++)
                memset((guint8 *)sp->mappedAddr.addr[pl] + y * sp->planeParams.pitch[pl],
                       seed + i * 16 + pl,
                       sp->planeParams.width[pl] * sp->planeParams.bytesPerPix[pl]);
        NvBufSurfaceUnMap(s, (int)i, -1);
    }
    s->numFilled = n;
    return s;
}

static GstBuffer *surface_buffer(NvBufSurface *s)
{
    GstBuffer *b = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface), NULL);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b), g_quark_from_static_string("nvbufsurface"),
                              s, surface_free);
    GST_BUFFER_PTS(b) = 3 * GST_SECOND;
    return b;
}

/* Whether this host can allocate the receiver's default destination memory. */
static gboolean device_memory_available(void)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    p.width = 8;
    p.height = 4;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.memType = NVBUF_MEM_CUDA_UNIFIED;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0 || !s)
        return FALSE;
    NvBufSurfaceDestroy(s);
    return TRUE;
}

/* An NVMM batch (nvbuf-batch-size=2) of each supported format crosses the
 * link: on a device host every slot's planes match; without device memory
 * the receiver reports an error instead of a silent or empty frame. */
static void test_surface_formats(void)
{
    static const struct {
        NvBufSurfaceColorFormat fmt;
        const char *caps;
    } cases[] = {
        {NVBUF_COLOR_FORMAT_NV12, "video/x-raw(memory:NVMM),format=NV12,width=8,height=4"},
        {NVBUF_COLOR_FORMAT_YUV420, "video/x-raw(memory:NVMM),format=I420,width=8,height=4"},
        {NVBUF_COLOR_FORMAT_RGBA, "video/x-raw(memory:NVMM),format=RGBA,width=8,height=4"},
    };
    gboolean device = device_memory_available();
    for (guint c = 0; c < G_N_ELEMENTS(cases); c++) {
        guint16 port = free_port();
        Side rx, tx;
        GstSample *s;
        NvBufSurface *src = make_surface(cases[c].fmt, 2, 40);
        CHECK(src != NULL, "host NvBufSurface");
        if (!src)
            continue;
        rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u nvbuf-batch-size=2 ! appsink "
                    "name=down sync=false",
                    port);
        CHECK(play(&rx), "server source starts listening");
        tx = launch("appsrc name=up format=time caps=%s ! nvdsucxclientsink addr=127.0.0.1 port=%u "
                    "nvbuf-batch-size=2",
                    cases[c].caps, port);
        CHECK(play(&tx), "client sink connects");
        gst_app_src_push_buffer(tx.appsrc, surface_buffer(src));
        if (device) {
            s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
            CHECK(s != NULL, "surface batch delivered");
            if (s) {
                GstBuffer *out = gst_sample_get_buffer(s);
                NvBufSurface *got = gst_mini_object_get_qdata(
                    GST_MINI_OBJECT_CAST(out), g_quark_from_static_string("nvbufsurface"));
                CHECK(got && got->numFilled == 2 && got->memType == NVBUF_MEM_CUDA_UNIFIED &&
                          GST_BUFFER_PTS(out) == 3 * GST_SECOND,
                      "surface batch, default nvbuf-memory-type and PTS");
                for (guint i = 0; got && i < got->numFilled; i++) {
                    NvBufSurfaceParams *sp = &got->surfaceList[i];
                    if (NvBufSurfaceSyncForCpu(got, (int)i, -1) != 0 ||
                        NvBufSurfaceMap(got, (int)i, -1, NVBUF_MAP_READ) != 0) {
                        CHECK(0, "destination slot maps");
                        continue;
                    }
                    for (guint pl = 0; pl < sp->planeParams.num_planes; pl++) {
                        const guint8 *row =
                            (const guint8 *)sp->mappedAddr.addr[pl] +
                            (sp->planeParams.height[pl] - 1) * sp->planeParams.pitch[pl];
                        CHECK(row[0] == (guint8)(40 + i * 16 + pl), "plane pixels preserved");
                    }
                    NvBufSurfaceUnMap(got, (int)i, -1);
                }
                gst_sample_unref(s);
            }
        }
        else {
            CHECK(wait_bus(&rx, 5 * GST_SECOND) == GST_MESSAGE_ERROR,
                  "receiver without device memory posts an error");
        }
        side_free(&tx);
        side_free(&rx);
    }
    if (!device)
        printf("nvdsucx_transport: no device memory; NVMM receive asserted as an error\n");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nvdsucx_register(NULL)) {
        fprintf(stderr, "register failed\n");
        return 1;
    }
    test_client_to_server_video();
    test_server_to_client_text();
    test_sender_without_caps();
    test_eos_without_frames();
    test_receiver_pause_resume();
    test_num_conns_broadcast();
    test_metadata_travels();
    test_audio_batch();
    test_server_nvmm_negotiation();
    test_surface_formats();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsucx_transport: all checks passed (%s backend)\n",
           gst_nvdsucx_have_ucx() ? "ucx" : "tcp");
    return 0;
}
