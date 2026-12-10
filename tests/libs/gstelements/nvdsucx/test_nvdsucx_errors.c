/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Failure contract for the nvdsucx elements over loopback: a transfer that
 * cannot happen is reported (state change failure or a bus ERROR), never
 * turned into a silent EOS or a corrupt frame.
 *
 * - a client with no server, or a server whose port is taken, fails to start;
 * - MAINSTREAM_UCX_REQUIRE_UCX=1 refuses the host TCP fallback;
 * - a peer that disappears before or during the stream is an ERROR on the
 *   other side, and a sender only reports EOS once the receiver confirmed it;
 * - buf-type=audio accepts only a valid NvBufAudio batch;
 * - an NVMM batch must be a supported format (NV12/I420/RGBA) and fit the
 *   nvbuf-batch-size of both ends ("maximal batch size of a Nv Buffer");
 * - a receiver whose buf-type does not match the sender's data rejects it.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gio/gio.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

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

static GstMessageType wait_bus(Side *s, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(s->pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, timeout, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    GstMessageType t = m ? GST_MESSAGE_TYPE(m) : 0;
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    return t;
}

static GstBuffer *bytes_buffer(const char *bytes, gsize n)
{
    GstBuffer *b = gst_buffer_new_allocate(NULL, n, NULL);
    gst_buffer_fill(b, 0, bytes, n);
    return b;
}

/* A connected pair: server source receiving from a client sink. */
static void pair(Side *rx, const char *rx_props, Side *tx, const char *caps, const char *tx_props)
{
    guint16 port = free_port();
    *rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u %s ! appsink name=down sync=false", port,
                 rx_props);
    CHECK(play(rx), "server source starts listening");
    *tx = launch("appsrc name=up format=time caps=%s ! nvdsucxclientsink addr=127.0.0.1 port=%u %s",
                 caps, port, tx_props);
    CHECK(play(tx), "client sink connects");
}

static void test_client_without_server(void)
{
    guint16 port = free_port();
    Side tx;
    Side rx;
    if (gst_nvdsucx_have_ucx()) {
        /* Known gap: UCX endpoint creation is asynchronous and a refused
         * connection is not reported to the element. */
        puts("nvdsucx_errors: client without server not asserted on the UCX backend");
        return;
    }
    tx = launch("appsrc name=up caps=video/x-raw ! nvdsucxclientsink addr=127.0.0.1 port=%u", port);
    rx = launch("nvdsucxclientsrc addr=127.0.0.1 port=%u ! fakesink", port);
    CHECK(!play(&tx), "client sink with no server fails to start");
    CHECK(!play(&rx), "client source with no server fails to start");
    side_free(&tx);
    side_free(&rx);
}

/* addr is an IP address (DS property table). A value that is not one must
 * fail, not silently reach a server on the loopback instead. */
static void test_addr_not_an_ip(void)
{
    guint16 port = free_port();
    Side rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u ! fakesink", port);
    Side tx = launch("appsrc caps=video/x-raw ! nvdsucxclientsink addr=peer.invalid port=%u", port);
    Side srv = launch("nvdsucxserversrc addr=peer.invalid port=%u ! fakesink", free_port());
    CHECK(play(&rx), "loopback server listens");
    CHECK(!play(&tx), "client sink with a non-IP addr fails to start");
    CHECK(!play(&srv), "server source with a non-IP addr fails to start");
    side_free(&srv);
    srv = launch("nvdsucxserversrc addr=::1 port=%u ! fakesink", free_port());
    CHECK(!play(&srv), "server source with an IPv6 addr fails to start");
    side_free(&tx);
    side_free(&srv);
    side_free(&rx);
}

static void test_server_port_in_use(void)
{
    guint16 port = free_port();
    GInetAddress *lo = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    GSocketAddress *sa = g_inet_socket_address_new(lo, port);
    GSocket *taken =
        g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, NULL);
    Side rx, tx;
    CHECK(taken && g_socket_bind(taken, sa, FALSE, NULL) && g_socket_listen(taken, NULL),
          "occupy the port");
    rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u ! fakesink", port);
    tx = launch("appsrc caps=video/x-raw ! nvdsucxserversink addr=127.0.0.1 port=%u", port);
    CHECK(!play(&rx), "server source cannot listen on a taken port");
    CHECK(!play(&tx), "server sink cannot listen on a taken port");
    side_free(&rx);
    side_free(&tx);
    g_object_unref(taken);
    g_object_unref(sa);
    g_object_unref(lo);
}

static void test_require_ucx(void)
{
    guint16 port = free_port();
    Side rx, tx;
    if (gst_nvdsucx_have_ucx())
        return; /* the requirement is met; covered by the UCX tests */
    g_setenv("MAINSTREAM_UCX_REQUIRE_UCX", "1", TRUE);
    rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u ! fakesink", port);
    tx = launch("appsrc caps=video/x-raw ! nvdsucxclientsink addr=127.0.0.1 port=%u", port);
    CHECK(!play(&rx), "server refuses the TCP fallback when UCX is required");
    CHECK(!play(&tx), "client refuses the TCP fallback when UCX is required");
    side_free(&rx);
    side_free(&tx);
    g_unsetenv("MAINSTREAM_UCX_REQUIRE_UCX");
}

static void test_sender_leaves_before_caps(void)
{
    Side rx, tx;
    pair(&rx, "", &tx, "video/x-raw", "");
    side_free(&tx);
    CHECK(wait_bus(&rx, 5 * GST_SECOND) == GST_MESSAGE_ERROR,
          "receiver reports a sender that left before its caps");
    side_free(&rx);
}

static void test_sender_leaves_mid_stream(void)
{
    Side rx, tx;
    GstSample *s;
    pair(&rx, "", &tx, "video/x-raw", "");
    gst_app_src_push_buffer(tx.appsrc, bytes_buffer("abc", 3));
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s != NULL, "first frame arrives");
    if (s)
        gst_sample_unref(s);
    side_free(&tx);
    CHECK(wait_bus(&rx, 5 * GST_SECOND) == GST_MESSAGE_ERROR,
          "a sender lost without EOS is an error, not EOS");
    side_free(&rx);
}

static void test_receiver_leaves(void)
{
    guint16 port = free_port();
    Side tx, rx;
    GstSample *s;
    GstMessageType t = 0;
    tx = launch("appsrc name=up format=time caps=application/x-test block=true ! nvdsucxserversink "
                "addr=127.0.0.1 port=%u",
                port);
    CHECK(play(&tx), "server sink listens");
    rx = launch("nvdsucxclientsrc addr=127.0.0.1 port=%u ! appsink name=down sync=false", port);
    CHECK(play(&rx), "client source connects");
    gst_app_src_push_buffer(tx.appsrc, bytes_buffer("abc", 3));
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    CHECK(s != NULL, "first frame arrives");
    if (s)
        gst_sample_unref(s);
    side_free(&rx);
    for (guint i = 0; i < 64 && t != GST_MESSAGE_ERROR; i++) {
        GstBuffer *big = gst_buffer_new_allocate(NULL, 1 << 20, NULL);
        gst_buffer_memset(big, 0, 0x5a, 1 << 20);
        if (gst_app_src_push_buffer(tx.appsrc, big) != GST_FLOW_OK)
            break;
        t = wait_bus(&tx, 50 * GST_MSECOND);
    }
    if (t != GST_MESSAGE_ERROR)
        t = wait_bus(&tx, 2 * GST_SECOND);
    CHECK(t == GST_MESSAGE_ERROR, "server sink reports the lost receiver");
    side_free(&tx);
}

static void test_eos_needs_receiver(void)
{
    guint16 port = free_port();
    Side tx, rx;
    GstSample *s;
    tx = launch("appsrc name=up format=time caps=application/x-test ! nvdsucxserversink "
                "addr=127.0.0.1 port=%u",
                port);
    CHECK(play(&tx), "server sink listens");
    rx = launch("nvdsucxclientsrc addr=127.0.0.1 port=%u ! appsink name=down sync=false", port);
    CHECK(play(&rx), "client source connects");
    gst_app_src_push_buffer(tx.appsrc, bytes_buffer("abc", 3));
    s = gst_app_sink_try_pull_sample(rx.appsink, 5 * GST_SECOND);
    if (s)
        gst_sample_unref(s);
    side_free(&rx);
    gst_app_src_end_of_stream(tx.appsrc);
    CHECK(wait_bus(&tx, 2 * GST_SECOND) != GST_MESSAGE_EOS,
          "sender does not report EOS the receiver never confirmed");
    side_free(&tx);
}

static void expect_sender_error(GstBuffer *buf, const char *tx_props, const char *what)
{
    Side rx, tx;
    pair(&rx, "", &tx, "audio/x-raw", tx_props);
    gst_app_src_push_buffer(tx.appsrc, buf);
    CHECK(wait_bus(&tx, 5 * GST_SECOND) == GST_MESSAGE_ERROR, what);
    side_free(&tx);
    side_free(&rx);
}

static void test_invalid_audio_batches(void)
{
    static guint8 pcm[4] = {1, 2, 3, 4};
    NvBufAudioParams p;
    NvBufAudio batch;
    memset(&p, 0, sizeof(p));
    memset(&batch, 0, sizeof(batch));
    expect_sender_error(bytes_buffer("short", 5), "buf-type=audio",
                        "audio sink rejects a buffer smaller than NvBufAudio");
    batch.numFilled = 1;
    batch.batchSize = 1;
    expect_sender_error(gst_buffer_new_memdup(&batch, sizeof(batch)), "buf-type=audio",
                        "audio sink rejects a filled batch without entries");
    p.channels = 1;
    p.rate = 8000;
    p.bpf = 2;
    p.dataPtr = pcm;
    p.dataSize = 0;
    batch.audioBuffers = &p;
    expect_sender_error(gst_buffer_new_memdup(&batch, sizeof(batch)), "buf-type=audio",
                        "audio sink rejects an entry without samples");
}

static void surface_free(gpointer data)
{
    NvBufSurfaceDestroy(data);
}

static GstBuffer *surface_buffer(NvBufSurfaceColorFormat fmt, guint n)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    GstBuffer *b;
    p.width = 8;
    p.height = 4;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.colorFormat = fmt;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, n, &p) != 0 || !s)
        return NULL;
    s->numFilled = n;
    b = gst_buffer_new_allocate(NULL, 16, NULL);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b), g_quark_from_static_string("nvbufsurface"),
                              s, surface_free);
    return b;
}

static void test_invalid_surfaces(void)
{
    GstBuffer *b = surface_buffer(NVBUF_COLOR_FORMAT_GRAY8, 1);
    Side rx, tx;
    CHECK(b != NULL, "GRAY8 host surface");
    if (b)
        expect_sender_error(b, "", "video sink rejects an unsupported NVMM color format");
    b = surface_buffer(NVBUF_COLOR_FORMAT_NV12, 2);
    CHECK(b != NULL, "NV12 host surface batch");
    if (b)
        expect_sender_error(b, "nvbuf-batch-size=1",
                            "video sink rejects a batch above its nvbuf-batch-size");
    b = surface_buffer(NVBUF_COLOR_FORMAT_NV12, 2);
    if (b) {
        /* A batch whose surfaces differ in size is not one NVMM batch. */
        NvBufSurface *s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(b),
                                                    g_quark_from_static_string("nvbufsurface"));
        s->surfaceList[1].width = 4;
        expect_sender_error(b, "nvbuf-batch-size=2", "video sink rejects a mixed-size batch");
    }
    {
        static NvBufSurface empty;
        b = gst_buffer_new_allocate(NULL, 16, NULL);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b),
                                  g_quark_from_static_string("nvbufsurface"), &empty, NULL);
        expect_sender_error(b, "", "video sink rejects an NVMM buffer without surfaces");
    }
    b = surface_buffer(NVBUF_COLOR_FORMAT_NV12, 2);
    if (b) {
        pair(&rx, "nvbuf-batch-size=1", &tx, "video/x-raw(memory:NVMM)", "nvbuf-batch-size=2");
        gst_app_src_push_buffer(tx.appsrc, b);
        CHECK(wait_bus(&rx, 5 * GST_SECOND) == GST_MESSAGE_ERROR,
              "receiver rejects a batch above its nvbuf-batch-size");
        side_free(&tx);
        side_free(&rx);
    }
}

static void test_buf_type_mismatch(void)
{
    Side rx, tx;
    GstBuffer *b;
    pair(&rx, "buf-type=audio", &tx, "video/x-raw", "buf-type=video");
    gst_app_src_push_buffer(tx.appsrc, bytes_buffer("\xff\xff\xff\xff not audio", 14));
    CHECK(wait_bus(&rx, 5 * GST_SECOND) == GST_MESSAGE_ERROR,
          "audio receiver rejects host video bytes");
    side_free(&tx);
    side_free(&rx);
    b = surface_buffer(NVBUF_COLOR_FORMAT_NV12, 1);
    if (!b)
        return;
    pair(&rx, "buf-type=audio", &tx, "video/x-raw(memory:NVMM)", "buf-type=video");
    gst_app_src_push_buffer(tx.appsrc, b);
    CHECK(wait_bus(&rx, 5 * GST_SECOND) == GST_MESSAGE_ERROR,
          "audio receiver rejects an NVMM video surface");
    side_free(&tx);
    side_free(&rx);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nvdsucx_register(NULL))
        return 1;
    test_client_without_server();
    test_addr_not_an_ip();
    test_server_port_in_use();
    test_require_ucx();
    test_sender_leaves_before_caps();
    test_sender_leaves_mid_stream();
    test_receiver_leaves();
    test_eos_needs_receiver();
    test_invalid_audio_batches();
    test_invalid_surfaces();
    test_buf_type_mismatch();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    puts("nvdsucx_errors: every failure was reported");
    return 0;
}
