/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * A receiver given a damaged stream reports an ERROR and never crashes or
 * hangs (the failure contract of test_nvdsucx_errors.c, extended to the bytes
 * themselves).
 *
 * The test does not encode the plugin's private wire format. It records what a
 * real nvdsucxclientsink sends for a host video frame with SEI user metadata,
 * an NvBufAudio batch (buf-type=audio) and a host-memory NVMM surface, and
 * replays damaged copies to a fresh nvdsucxserversrc: every strict prefix (the
 * peer left mid-stream) and every single-byte change to 0x00, 0xff, +1 and -1.
 * The replaying peer never confirms EOS, so every replay must end in ERROR.
 * Recorder and replaying peer speak plain TCP, the host TCP backend's wire; a
 * UCX build is held on that fallback by failing ucp_init (ucx_fault.c).
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsseimeta.h"
#include "gstnvdsucx.h"
#include "nvbufaudio.h"
#include "nvbufsurface.h"
#ifdef TEST_HAVE_UCX
#include "ucx_fault.h"
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int listen_any(guint16 *port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 4) != 0 ||
        getsockname(fd, (struct sockaddr *)&addr, &len) != 0) {
        if (fd >= 0)
            close(fd);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    return fd;
}

static guint16 free_port(void)
{
    guint16 port = 0;
    int fd = listen_any(&port);
    if (fd >= 0)
        close(fd);
    return port;
}

static GstElement *launch(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static GstElement *launch(const char *fmt, ...)
{
    GError *err = NULL;
    va_list ap;
    gchar *desc;
    GstElement *pipe;
    va_start(ap, fmt);
    desc = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    pipe = gst_parse_launch(desc, &err);
    if (!pipe)
        fprintf(stderr, "parse '%s': %s\n", desc, err ? err->message : "?");
    g_clear_error(&err);
    g_free(desc);
    return pipe;
}

static GstMessageType wait_bus(GstElement *pipe, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, timeout, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    GstMessageType t = m ? GST_MESSAGE_TYPE(m) : GST_MESSAGE_UNKNOWN;
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    return t;
}

static void stop(GstElement *pipe)
{
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
}

/* What a client sink sends for these buffers and an EOS, as seen by a TCP peer. */
static GByteArray *record(const char *caps, const char *props, GstBuffer **bufs, guint n)
{
    guint16 port = 0;
    int lfd = listen_any(&port), fd;
    GByteArray *out = g_byte_array_new();
    GstElement *tx;
    GstElement *src;
    if (lfd < 0)
        return out;
    tx = launch("appsrc name=up format=time caps=%s ! nvdsucxclientsink addr=127.0.0.1 port=%u %s",
                caps, port, props);
    if (!tx || gst_element_set_state(tx, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        close(lfd);
        return out;
    }
    fd = accept(lfd, NULL, NULL);
    src = gst_bin_get_by_name(GST_BIN(tx), "up");
    for (guint i = 0; i < n; i++)
        gst_app_src_push_buffer(GST_APP_SRC(src), bufs[i]);
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    gst_object_unref(src);
    for (;;) {
        guint8 chunk[4096];
        struct pollfd p = {.fd = fd, .events = POLLIN};
        ssize_t r;
        if (poll(&p, 1, 500) <= 0)
            break; /* the sender now waits for the EOS confirmation */
        r = recv(fd, chunk, sizeof(chunk), 0);
        if (r <= 0)
            break;
        g_byte_array_append(out, chunk, (guint)r);
    }
    close(fd);
    close(lfd);
    stop(tx);
    return out;
}

/* Feed bytes to a fresh server source, then leave. */
static GstMessageType replay(const guint8 *bytes, gsize n, const char *rx_props)
{
    guint16 port = free_port();
    GstElement *rx =
        launch("nvdsucxserversrc addr=127.0.0.1 port=%u %s ! fakesink sync=false", port, rx_props);
    struct sockaddr_in addr = {0};
    GstMessageType t;
    int fd;
    if (!rx || gst_element_set_state(rx, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        if (rx)
            stop(rx);
        return GST_MESSAGE_UNKNOWN;
    }
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd >= 0 && connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 && n)
        (void)send(fd, bytes, n, MSG_NOSIGNAL);
    if (fd >= 0) {
        shutdown(fd, SHUT_WR);
        t = wait_bus(rx, 5 * GST_SECOND);
        close(fd);
    }
    else
        t = GST_MESSAGE_UNKNOWN;
    stop(rx);
    return t;
}

/* Every strict prefix and every single-byte change of a recording is an ERROR. */
static void sweep(GByteArray *rec, const char *rx_props, const char *what)
{
    static const int deltas[] = {0x100, 0x1ff, 1, -1}; /* 0x100: 0x00, 0x1ff: 0xff */
    guint8 *copy = g_memdup2(rec->data, rec->len);
    int bad_prefix = 0, bad_change = 0;
    for (guint len = 0; len < rec->len; len++)
        bad_prefix += replay(rec->data, len, rx_props) != GST_MESSAGE_ERROR;
    for (guint i = 0; i < rec->len; i++) {
        for (guint d = 0; d < G_N_ELEMENTS(deltas); d++) {
            guint8 orig = copy[i];
            copy[i] = deltas[d] >= 0x100 ? (guint8)(deltas[d] - 0x100) : (guint8)(orig + deltas[d]);
            if (copy[i] != orig)
                bad_change += replay(copy, rec->len, rx_props) != GST_MESSAGE_ERROR;
            copy[i] = orig;
        }
    }
    if (bad_prefix || bad_change)
        fprintf(stderr, "%s: %d prefixes and %d changes did not end in ERROR\n", what, bad_prefix,
                bad_change);
    CHECK(rec->len > 0, what);
    CHECK(bad_prefix == 0, "every truncated stream is an ERROR");
    CHECK(bad_change == 0, "every damaged stream is an ERROR");
    g_free(copy);
}

static void test_video_with_sei(void)
{
    static const char user_sei[] = "sei";
    GstBuffer *b = gst_buffer_new_memdup("abc", 3);
    GstVideoSEIMeta *sei = gst_buffer_add_video_sei_meta(b);
    GByteArray *rec;
    sei->sei_metadata_type = (guint)GST_USER_SEI_META;
    sei->sei_metadata_size = sizeof(user_sei);
    sei->sei_metadata_ptr = g_memdup2(user_sei, sizeof(user_sei));
    rec = record("video/x-raw", "", &b, 1);
    sweep(rec, "", "host video frame with SEI metadata recorded");
    g_byte_array_unref(rec);
}

static void test_audio_batch(void)
{
    static guint8 pcm0[160], pcm1[4] = {1, 2, 3, 4};
    NvBufAudioParams params[2];
    NvBufAudio batch;
    GstBuffer *b;
    GByteArray *rec;
    memset(params, 0, sizeof(params));
    memset(&batch, 0, sizeof(batch));
    memset(pcm0, 0x5a, sizeof(pcm0));
    params[0].layout = NVBUF_AUDIO_INTERLEAVED;
    params[0].format = NVBUF_AUDIO_S16LE;
    params[0].bpf = 2;
    params[0].channels = 1;
    params[0].rate = 8000;
    params[0].dataSize = sizeof(pcm0);
    params[0].dataPtr = pcm0;
    params[1] = params[0];
    params[1].dataSize = sizeof(pcm1);
    params[1].dataPtr = pcm1;
    batch.numFilled = 2;
    batch.batchSize = 2;
    batch.audioBuffers = params;
    b = gst_buffer_new_memdup(&batch, sizeof(batch));
    rec = record("audio/x-raw", "buf-type=audio", &b, 1);
    sweep(rec, "buf-type=audio", "NvBufAudio batch recorded");
    g_byte_array_unref(rec);
}

static void surface_free(gpointer data)
{
    NvBufSurfaceDestroy(data);
}

static void test_host_surface(void)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    GstBuffer *b;
    GByteArray *rec;
    p.width = 2;
    p.height = 2;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.memType = NVBUF_MEM_SYSTEM;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0 && s, "host NV12 surface");
    if (!s)
        return;
    s->numFilled = 1;
    b = gst_buffer_new_allocate(NULL, 6, NULL);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b), g_quark_from_static_string("nvbufsurface"),
                              s, surface_free);
    rec = record("video/x-raw(memory:NVMM)", "", &b, 1);
    sweep(rec, "", "NVMM surface frame recorded");
    g_byte_array_unref(rec);
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    gst_init(&argc, &argv);
    if (!gst_nvdsucx_register(NULL))
        return 1;
#ifdef TEST_HAVE_UCX
    ucx_fault.init = 1;
#else
    if (gst_nvdsucx_have_ucx()) {
        puts("SKIP nvdsucx_wire: a UCX build needs the UCX fault boundary for host TCP");
        return 0;
    }
#endif
    test_video_with_sei();
    test_audio_batch();
    test_host_surface();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    puts("nvdsucx_wire: damaged streams end in ERROR");
    return 0;
}
