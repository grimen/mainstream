/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Network contract tests for nvdsudpsrc / nvdsudpsink on loopback.
 *
 * Contract sources (no implementation mirroring):
 *   DS 9.1 docs DS_plugin_gst-nvdsudpsrc.html / DS_plugin_gst-nvdsudpsink.html
 *   (property tables), the Apache upstream call sites in
 *   src/apps/sample_apps/deepstream-nmos (NULL -> set address/port -> sync
 *   state, caps on the source, socket / host / port on the sink), and the
 *   GStreamer udpsrc/udpsink property contracts the wrap states it follows
 *   (one datagram per buffer, port=0 allocates, used-socket, reuse,
 *   buffer-size, timeout posts a "GstUDPSrcTimeout" element message,
 *   multicast loop, close-socket, socket).
 *
 * Every check is observed from outside: datagrams sent/received with plain
 * GSocket, socket options read with getsockopt, bus messages, property
 * read-back.
 *
 * `test_nvdsudp_net gio` runs the same contract with GStreamer's
 * udpsrc/udpsink removed from the registry, so the wrap's GSocket fallback
 * is the inner element (the "OSS udpsrc/udpsink absent" deployment).
 */
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

#include <gio/gio.h>
#include <gst/gst.h>

#include "gstnvdsudp.h"
#include "udp_gio.h"

static int g_fail;
static gboolean g_gio_mode;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- plain-socket helpers (the external observer) ---- */

static GSocket *bound_socket(const char *ip, guint16 *port_out)
{
    GSocket *s =
        g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_DATAGRAM, G_SOCKET_PROTOCOL_UDP, NULL);
    GInetAddress *ia = g_inet_address_new_from_string(ip);
    GSocketAddress *sa = g_inet_socket_address_new(ia, 0);
    GSocketAddress *local;
    gboolean ok = s && g_socket_bind(s, sa, FALSE, NULL);
    g_object_unref(sa);
    g_object_unref(ia);
    if (!ok) {
        if (s)
            g_object_unref(s);
        return NULL;
    }
    local = g_socket_get_local_address(s, NULL);
    *port_out = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(local));
    g_object_unref(local);
    return s;
}

static gssize sock_recv(GSocket *s, guint8 *buf, gsize cap, guint16 *from_port, gint timeout_ms)
{
    GSocketAddress *from = NULL;
    gssize n;
    if (!g_socket_condition_timed_wait(s, G_IO_IN, (gint64)timeout_ms * 1000, NULL, NULL))
        return -1;
    n = g_socket_receive_from(s, &from, (gchar *)buf, cap, NULL, NULL);
    if (from_port && from)
        *from_port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(from));
    if (from)
        g_object_unref(from);
    return n;
}

static gboolean sock_send(const char *ip, gint port, const void *data, gsize len)
{
    GSocket *s =
        g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_DATAGRAM, G_SOCKET_PROTOCOL_UDP, NULL);
    GInetAddress *ia = g_inet_address_new_from_string(ip);
    GSocketAddress *sa = g_inet_socket_address_new(ia, (guint16)port);
    gssize n = s ? g_socket_send_to(s, sa, data, len, NULL, NULL) : -1;
    g_object_unref(sa);
    g_object_unref(ia);
    if (s)
        g_object_unref(s);
    return n == (gssize)len;
}

static gint socket_port(GSocket *s)
{
    GSocketAddress *sa;
    gint port = 0;
    if (!s)
        return 0;
    sa = g_socket_get_local_address(s, NULL);
    if (sa) {
        port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(sa));
        g_object_unref(sa);
    }
    return port;
}

/* ---- pipeline helpers ---- */

typedef struct {
    GstElement *pipe;
    GstElement *el;  /* nvdsudpsrc or nvdsudpsink */
    GstElement *app; /* appsink or appsrc */
} Pipe;

static gboolean pipe_parse(Pipe *p, const char *desc, const char *el_name, const char *app_name)
{
    GError *err = NULL;
    memset(p, 0, sizeof(*p));
    p->pipe = gst_parse_launch(desc, &err);
    if (!p->pipe) {
        fprintf(stderr, "parse '%s': %s\n", desc, err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    p->el = gst_bin_get_by_name(GST_BIN(p->pipe), el_name);
    p->app = app_name ? gst_bin_get_by_name(GST_BIN(p->pipe), app_name) : NULL;
    return p->el != NULL;
}

static void pipe_free(Pipe *p)
{
    if (p->pipe)
        gst_element_set_state(p->pipe, GST_STATE_NULL);
    if (p->el)
        gst_object_unref(p->el);
    if (p->app)
        gst_object_unref(p->app);
    if (p->pipe)
        gst_object_unref(p->pipe);
    memset(p, 0, sizeof(*p));
}

static gboolean rx_open(Pipe *p, const char *src_props)
{
    gchar *desc = g_strdup_printf("nvdsudpsrc name=s %s ! appsink name=out sync=false "
                                  "max-buffers=64",
                                  src_props);
    gboolean ok = pipe_parse(p, desc, "s", "out");
    g_free(desc);
    return ok;
}

static GstSample *rx_pull(Pipe *p, GstClockTime timeout)
{
    GstSample *sample = NULL;
    g_signal_emit_by_name(p->app, "try-pull-sample", timeout, &sample);
    return sample;
}

static gboolean sample_equals(GstSample *s, const void *data, gsize len)
{
    GstBuffer *b = s ? gst_sample_get_buffer(s) : NULL;
    GstMapInfo m;
    gboolean eq;
    if (!b || !gst_buffer_map(b, &m, GST_MAP_READ))
        return FALSE;
    eq = m.size == len && memcmp(m.data, data, len) == 0;
    gst_buffer_unmap(b, &m);
    return eq;
}

static gint rx_port(Pipe *p)
{
    gint port = 0;
    g_object_get(p->el, "port", &port, NULL);
    return port;
}

static gboolean tx_open(Pipe *p, const char *sink_props)
{
    gchar *desc = g_strdup_printf("appsrc name=in format=bytes ! nvdsudpsink name=k sync=false %s",
                                  sink_props);
    gboolean ok = pipe_parse(p, desc, "k", "in");
    g_free(desc);
    return ok;
}

static void tx_push(Pipe *p, const void *data, gsize len)
{
    GstFlowReturn fr = GST_FLOW_ERROR;
    GstBuffer *b = gst_buffer_new_memdup(data, len);
    g_signal_emit_by_name(p->app, "push-buffer", b, &fr);
    gst_buffer_unref(b);
    CHECK(fr == GST_FLOW_OK, "appsrc push-buffer");
}

/* Pops the first message of `types` within `timeout`; caller unrefs. */
static GstMessage *bus_wait(Pipe *p, GstMessageType types, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(p->pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, timeout, types);
    gst_object_unref(bus);
    return m;
}

/* Receivers are live (NO_PREROLL) and senders preroll on their first buffer,
 * so the synchronous result is the one to check. */
static GstStateChangeReturn play(Pipe *p)
{
    return gst_element_set_state(p->pipe, GST_STATE_PLAYING);
}

/* ---- nvdsudpsrc ---- */

/* udpsrc contract: port=0 allocates a free port, reported back through
 * "port", "uri" and "used-socket"; each datagram becomes one buffer carrying
 * exactly its payload bytes, timestamped (live source). */
static void test_src_receives_datagrams(void)
{
    static const guint8 d0[] = {0x80, 0x60, 0x00, 0x01, 'a', 'b', 'c'};
    static const guint8 d1[] = {0x80, 0x60, 0x00, 0x02, 'x'};
    guint8 d2[1200];
    const guint8 *data[3] = {d0, d1, d2};
    gsize lens[3] = {sizeof(d0), sizeof(d1), sizeof(d2)};
    GSocket *used = NULL;
    gchar *uri = NULL, *want;
    Pipe rx;
    gint port, i;

    for (i = 0; i < (gint)sizeof(d2); i++)
        d2[i] = (guint8)(i * 7);
    if (!rx_open(&rx, "address=127.0.0.1 port=0")) {
        CHECK(0, "rx parse");
        pipe_free(&rx);
        return;
    }
    g_object_get(rx.el, "used-socket", &used, NULL);
    CHECK(used == NULL, "used-socket is NULL before the element starts");
    CHECK(rx_port(&rx) == 0, "port=0 reads 0 before a port is allocated");
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    port = rx_port(&rx);
    CHECK(port > 0, "port=0 allocates an ephemeral port");
    g_object_get(rx.el, "uri", &uri, "used-socket", &used, NULL);
    want = g_strdup_printf("udp://127.0.0.1:%d", port);
    CHECK(uri && strcmp(uri, want) == 0, "uri reflects the allocated port");
    CHECK(used && G_IS_SOCKET(used), "used-socket is a GSocket while running");
    CHECK(socket_port(used) == port, "used-socket is bound to the reported port");
    g_free(uri);
    g_free(want);
    if (used)
        g_object_unref(used);

    for (i = 0; i < 3; i++)
        CHECK(sock_send("127.0.0.1", port, data[i], lens[i]), "send datagram");
    for (i = 0; i < 3; i++) {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        CHECK(s != NULL, "one buffer per datagram");
        CHECK(sample_equals(s, data[i], lens[i]), "buffer bytes == datagram payload");
        if (s) {
            CHECK(GST_BUFFER_PTS_IS_VALID(gst_sample_get_buffer(s)),
                  "live buffers are timestamped");
            gst_sample_unref(s);
        }
    }
    pipe_free(&rx);
}

/* DS docs default address 0.0.0.0 = receive on every local interface, so a
 * datagram sent to the loopback address arrives. */
static void test_src_default_address_any(void)
{
    static const guint8 pkt[] = {'a', 'n', 'y'};
    Pipe rx;

    if (!rx_open(&rx, "port=0")) {
        CHECK(0, "rx parse");
        pipe_free(&rx);
        return;
    }
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    CHECK(sock_send("127.0.0.1", rx_port(&rx), pkt, sizeof(pkt)), "send");
    {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        CHECK(sample_equals(s, pkt, sizeof(pkt)), "0.0.0.0 receiver gets loopback traffic");
        if (s)
            gst_sample_unref(s);
    }
    pipe_free(&rx);
}

/* DS docs: "caps: The caps of the source pad". The NMOS app sets the RTP caps
 * on nvdsudpsrc; downstream must see exactly those caps. */
static void test_src_caps_property(void)
{
    static const guint8 pkt[] = {0x80, 0x60, 0x12, 0x34};
    GstCaps *want = gst_caps_from_string(
        "application/x-rtp,media=video,clock-rate=90000,encoding-name=RAW,payload=96");
    GstCaps *got_prop = NULL;
    Pipe rx;

    if (!rx_open(&rx, "address=127.0.0.1 port=0")) {
        CHECK(0, "rx parse");
        pipe_free(&rx);
        gst_caps_unref(want);
        return;
    }
    {
        /* A later write replaces an earlier one. */
        GstCaps *first = gst_caps_from_string("application/x-rtp,media=audio");
        g_object_set(rx.el, "caps", first, NULL);
        gst_caps_unref(first);
    }
    g_object_set(rx.el, "caps", want, NULL);
    g_object_get(rx.el, "caps", &got_prop, NULL);
    CHECK(got_prop && gst_caps_is_equal(got_prop, want), "caps reads back");
    if (got_prop)
        gst_caps_unref(got_prop);
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    {
        /* GStreamer caps-query convention: the src pad answers a filtered
         * query with caps compatible with both the property and the filter. */
        GstPad *pad = gst_element_get_static_pad(rx.el, "src");
        GstCaps *rtp = gst_caps_from_string("application/x-rtp");
        GstCaps *raw = gst_caps_from_string("video/x-raw");
        GstCaps *q1 = gst_pad_query_caps(pad, rtp);
        GstCaps *q2 = gst_pad_query_caps(pad, raw);
        CHECK(q1 && gst_caps_can_intersect(q1, want), "filtered caps query keeps matching caps");
        CHECK(q2 && gst_caps_is_empty(q2), "filtered caps query drops incompatible caps");
        gst_caps_unref(q1);
        gst_caps_unref(q2);
        gst_caps_unref(rtp);
        gst_caps_unref(raw);
        gst_object_unref(pad);
    }
    CHECK(sock_send("127.0.0.1", rx_port(&rx), pkt, sizeof(pkt)), "send");
    {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        GstCaps *c = s ? gst_sample_get_caps(s) : NULL;
        CHECK(c && gst_caps_is_equal(c, want), "output caps == caps property");
        CHECK(sample_equals(s, pkt, sizeof(pkt)), "payload intact under caps");
        if (s)
            gst_sample_unref(s);
    }
    pipe_free(&rx);
    gst_caps_unref(want);
}

/* DS docs: "uri: URI in the form of udp://multicast_group:port", the same
 * endpoint as address+port. A port-less udp URI means the default port 5004
 * (GStreamer udp URI convention); a non-udp URI is rejected. */
static void test_src_uri_property(void)
{
    GstElement *src = gst_element_factory_make("nvdsudpsrc", NULL);
    gchar *addr = NULL, *uri = NULL;
    gint port = 0;

    g_object_set(src, "uri", "udp://127.0.0.1:6000", NULL);
    g_object_get(src, "address", &addr, "port", &port, "uri", &uri, NULL);
    CHECK(addr && strcmp(addr, "127.0.0.1") == 0, "uri sets address");
    CHECK(port == 6000, "uri sets port");
    CHECK(uri && strcmp(uri, "udp://127.0.0.1:6000") == 0, "uri reads back");
    g_free(addr);
    g_free(uri);

    g_object_set(src, "uri", "udp://239.1.2.3", NULL);
    g_object_get(src, "address", &addr, "port", &port, NULL);
    CHECK(addr && strcmp(addr, "239.1.2.3") == 0, "port-less uri sets address");
    CHECK(port == 5004, "port-less udp uri uses default port 5004");
    g_free(addr);

    g_object_set(src, "uri", NULL, NULL);
    g_object_get(src, "address", &addr, "port", &port, NULL);
    CHECK(addr && strcmp(addr, "239.1.2.3") == 0 && port == 5004, "NULL uri is rejected");
    g_free(addr);

    g_object_set(src, "uri", "http://10.0.0.1:80", NULL);
    g_object_get(src, "address", &addr, "port", &port, "uri", &uri, NULL);
    CHECK(addr && strcmp(addr, "239.1.2.3") == 0, "non-udp uri does not change address");
    CHECK(port == 5004, "non-udp uri does not change port");
    CHECK(uri && g_str_has_prefix(uri, "udp://"), "non-udp uri is rejected");
    g_free(addr);
    g_free(uri);
    gst_object_unref(src);

    /* The uri endpoint is the one that gets bound. */
    {
        Pipe rx;
        static const guint8 pkt[] = {1, 2, 3, 4, 5};
        if (rx_open(&rx, "uri=udp://127.0.0.1:0")) {
            CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "uri rx PLAYING");
            CHECK(rx_port(&rx) > 0, "uri port 0 allocates");
            CHECK(sock_send("127.0.0.1", rx_port(&rx), pkt, sizeof(pkt)), "send");
            {
                GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
                CHECK(sample_equals(s, pkt, sizeof(pkt)), "uri-configured src receives");
                if (s)
                    gst_sample_unref(s);
            }
        }
        else {
            CHECK(0, "uri rx parse");
        }
        pipe_free(&rx);
    }
}

static gint free_udp_port(void)
{
    GSocket *s = g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_DATAGRAM, 0, NULL);
    GInetAddress *lo = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    GSocketAddress *any = g_inet_socket_address_new(lo, 0);
    gint port = 0;
    if (s && g_socket_bind(s, any, FALSE, NULL)) {
        GSocketAddress *local = g_socket_get_local_address(s, NULL);
        if (local) {
            port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(local));
            g_object_unref(local);
        }
    }
    g_object_unref(any);
    g_object_unref(lo);
    if (s)
        g_object_unref(s);
    CHECK(port > 0, "a free UDP port");
    return port;
}

/* udpsrc contract "reuse: Enable reuse of the port": without reuse a second
 * receiver cannot take a port that is in use; with reuse on both it can. */
static void test_src_reuse(void)
{
    Pipe a, b;
    gchar *props;
    gint port;

    if (!rx_open(&a, "address=127.0.0.1 port=0 reuse=false")) {
        CHECK(0, "rx a parse");
        pipe_free(&a);
        return;
    }
    CHECK(play(&a) != GST_STATE_CHANGE_FAILURE, "first receiver PLAYING");
    port = rx_port(&a);
    props = g_strdup_printf("address=127.0.0.1 port=%d reuse=false", port);
    if (rx_open(&b, props)) {
        GstStateChangeReturn r = gst_element_set_state(b.pipe, GST_STATE_PLAYING);
        GstMessage *m = bus_wait(&b, GST_MESSAGE_ERROR, GST_SECOND / 2);
        CHECK(r == GST_STATE_CHANGE_FAILURE || m != NULL,
              "second receiver on a busy port without reuse fails");
        if (m)
            gst_message_unref(m);
    }
    pipe_free(&b);
    pipe_free(&a);
    g_free(props);

    /* udpsrc 1.28 turns reuse off for a dynamically allocated port (port=0),
     * so both reuse receivers name a port that was free a moment ago. */
    port = free_udp_port();
    props = g_strdup_printf("address=127.0.0.1 port=%d reuse=true", port);
    if (!rx_open(&a, props)) {
        CHECK(0, "rx a parse");
        pipe_free(&a);
        g_free(props);
        return;
    }
    CHECK(play(&a) != GST_STATE_CHANGE_FAILURE, "first reuse receiver PLAYING");
    CHECK(rx_port(&a) == port, "first reuse receiver takes the named port");
    if (rx_open(&b, props)) {
        CHECK(play(&b) != GST_STATE_CHANGE_FAILURE, "second receiver with reuse starts");
        CHECK(rx_port(&b) == port, "second receiver shares the port");
    }
    pipe_free(&b);
    pipe_free(&a);
    g_free(props);
}

/* udpsrc contract "buffer-size: Size of the kernel receive buffer in bytes":
 * observable as SO_RCVBUF on used-socket. Linux reports twice the requested
 * value for bookkeeping, so the kernel value is in [size, 2*size]. */
static void test_src_buffer_size(void)
{
    const gint want = 65536;
    GSocket *used = NULL;
    gint rcvbuf = 0;
    Pipe rx;

    if (!rx_open(&rx, "address=127.0.0.1 port=0 buffer-size=65536")) {
        CHECK(0, "rx parse");
        pipe_free(&rx);
        return;
    }
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    g_object_get(rx.el, "used-socket", &used, NULL);
    CHECK(used != NULL, "used-socket while running");
    if (used) {
        CHECK(g_socket_get_option(used, SOL_SOCKET, SO_RCVBUF, &rcvbuf, NULL), "getsockopt");
        CHECK(rcvbuf >= want && rcvbuf <= 2 * want, "SO_RCVBUF follows buffer-size");
        g_object_unref(used);
    }
    pipe_free(&rx);
}

/* udpsrc contract "timeout: Post a message after timeout nanoseconds": with no
 * traffic the source posts a "GstUDPSrcTimeout" element message carrying the
 * timeout and keeps running (no error); data after the timeout still flows. */
static void test_src_timeout_message(void)
{
    static const guint8 pkt[] = {9, 8, 7};
    const guint64 timeout = 200 * GST_MSECOND;
    GstMessage *m;
    Pipe rx;
    gchar *props = g_strdup_printf("address=127.0.0.1 port=0 timeout=%" G_GUINT64_FORMAT, timeout);
    gint64 t0;

    if (!rx_open(&rx, props)) {
        CHECK(0, "rx parse");
        pipe_free(&rx);
        g_free(props);
        return;
    }
    g_free(props);
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    t0 = g_get_monotonic_time();
    m = bus_wait(&rx, GST_MESSAGE_ELEMENT | GST_MESSAGE_ERROR, 3 * GST_SECOND);
    CHECK(m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_ELEMENT, "timeout posts an element message");
    if (m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_ELEMENT) {
        const GstStructure *st = gst_message_get_structure(m);
        guint64 v = 0;
        CHECK(st && gst_structure_has_name(st, "GstUDPSrcTimeout"), "message is GstUDPSrcTimeout");
        CHECK(st && gst_structure_get_uint64(st, "timeout", &v) && v == timeout,
              "message carries the timeout");
        CHECK(g_get_monotonic_time() - t0 < 1500000, "message arrives near the timeout");
    }
    if (m)
        gst_message_unref(m);
    m = bus_wait(&rx, GST_MESSAGE_ERROR, GST_SECOND / 2);
    CHECK(m == NULL, "timeout is not an error");
    if (m)
        gst_message_unref(m);
    CHECK(sock_send("127.0.0.1", rx_port(&rx), pkt, sizeof(pkt)), "send after timeout");
    {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        CHECK(sample_equals(s, pkt, sizeof(pkt)), "data after a timeout still flows");
        if (s)
            gst_sample_unref(s);
    }
    pipe_free(&rx);
}

/* GStreamer flushing convention: flush-start / flush-stop on a running source
 * interrupts and resumes it; datagrams after the flush are delivered. */
static void test_src_flush_resumes(void)
{
    static const guint8 pkt[] = {0xde, 0xad, 0xbe, 0xef};
    Pipe rx;

    if (!rx_open(&rx, "address=127.0.0.1 port=0")) {
        CHECK(0, "rx parse");
        pipe_free(&rx);
        return;
    }
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    g_usleep(100000);
    CHECK(gst_element_send_event(rx.el, gst_event_new_flush_start()), "flush-start handled");
    CHECK(gst_element_send_event(rx.el, gst_event_new_flush_stop(TRUE)), "flush-stop handled");
    CHECK(sock_send("127.0.0.1", rx_port(&rx), pkt, sizeof(pkt)), "send after flush");
    {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        CHECK(sample_equals(s, pkt, sizeof(pkt)), "data after flush is delivered");
        if (s)
            gst_sample_unref(s);
    }
    pipe_free(&rx);
}

/* deepstream-nmos call site: set the element to NULL, set address/port, sync
 * with the parent; the new endpoint is the one that receives. */
static void test_src_reconfigure_in_null(void)
{
    static const guint8 pkt[] = {0x11, 0x22};
    guint16 free_port = 0;
    GSocket *probe = bound_socket("127.0.0.1", &free_port);
    Pipe rx;

    if (!probe || !rx_open(&rx, "address=127.0.0.1 port=0")) {
        CHECK(0, "setup");
        if (probe)
            g_object_unref(probe);
        return;
    }
    /* Release the probe so the port is free for the source. */
    g_object_unref(probe);
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    CHECK(gst_element_set_state(rx.el, GST_STATE_NULL) != GST_STATE_CHANGE_FAILURE, "src to NULL");
    g_object_set(rx.el, "address", "127.0.0.1", "port", (gint)free_port, NULL);
    CHECK(gst_element_sync_state_with_parent(rx.el), "sync_state_with_parent");
    gst_element_get_state(rx.el, NULL, NULL, 5 * GST_SECOND);
    CHECK(rx_port(&rx) == free_port, "port reads back the new endpoint");
    CHECK(sock_send("127.0.0.1", free_port, pkt, sizeof(pkt)), "send to new port");
    {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        CHECK(sample_equals(s, pkt, sizeof(pkt)), "new endpoint receives");
        if (s)
            gst_sample_unref(s);
    }
    pipe_free(&rx);
}

/* DS 9.1 Apache gst_nvdsudpsrc_set_property (src/gst-plugins/gst-nvdsudp/
 * gstnvdsudpsrc.c): every property can be written in any state and reads back
 * the written value at once. The endpoint and socket properties (port,
 * address, uri, reuse, buffer-size, multicast-iface, auto-multicast, loop)
 * are only stored; gst_nvdsudpsrc_start() binds them on the next start, so the
 * running receiver keeps its endpoint. Caps are applied live. */
static void test_src_props_while_running(void)
{
    static const guint8 pkt[] = {0x5a, 0xa5, 0x01};
    GstCaps *caps = gst_caps_from_string("application/x-rtp");
    GstCaps *c = NULL;
    GSocket *used = NULL;
    gchar *addr = NULL, *iface = NULL, *uri = NULL;
    gboolean reuse = TRUE, amc = TRUE, loop = TRUE;
    gint bufsz = 0, port = 0, bound, next_port;
    guint64 to = 0;
    Pipe rx;

    if (!rx_open(&rx, "address=127.0.0.1 port=0")) {
        CHECK(0, "rx parse");
        pipe_free(&rx);
        gst_caps_unref(caps);
        return;
    }
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    bound = rx_port(&rx);
    CHECK(bound > 0, "rx bound a port");
    g_object_set(rx.el, "reuse", FALSE, "auto-multicast", FALSE, "loop", FALSE, "buffer-size",
                 32768, "timeout", (guint64)GST_SECOND, "multicast-iface", "lo", "caps", caps,
                 NULL);
    g_object_get(rx.el, "reuse", &reuse, "auto-multicast", &amc, "loop", &loop, "buffer-size",
                 &bufsz, "timeout", &to, "multicast-iface", &iface, "caps", &c, NULL);
    CHECK(!reuse && !amc && !loop, "boolean props read back while running");
    CHECK(bufsz == 32768 && to == GST_SECOND, "numeric props read back while running");
    CHECK(iface && strcmp(iface, "lo") == 0, "multicast-iface reads back while running");
    CHECK(c && gst_caps_is_equal(c, caps), "caps reads back while running");
    g_free(iface);
    if (c)
        gst_caps_unref(c);
    g_object_set(rx.el, "address", "127.0.0.2", "port", 7000, NULL);
    g_object_get(rx.el, "address", &addr, "port", &port, "uri", &uri, NULL);
    CHECK(addr && strcmp(addr, "127.0.0.2") == 0 && port == 7000, "address/port read back");
    CHECK(uri && strcmp(uri, "udp://127.0.0.2:7000") == 0, "uri follows address/port");
    g_free(addr);
    g_free(uri);

    next_port = free_udp_port();
    uri = g_strdup_printf("udp://127.0.0.1:%d", next_port);
    g_object_set(rx.el, "uri", uri, NULL);
    g_object_get(rx.el, "address", &addr, "port", &port, NULL);
    CHECK(addr && strcmp(addr, "127.0.0.1") == 0 && port == next_port,
          "uri reads back while running");
    g_free(addr);

    /* The running receiver keeps the endpoint it was started with. */
    g_object_get(rx.el, "used-socket", &used, NULL);
    CHECK(used && socket_port(used) == bound, "running socket keeps its bound port");
    if (used)
        g_object_unref(used);
    CHECK(sock_send("127.0.0.1", bound, pkt, sizeof(pkt)), "send to the running endpoint");
    {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        CHECK(sample_equals(s, pkt, sizeof(pkt)), "running endpoint still receives");
        if (s)
            gst_sample_unref(s);
    }

    /* The stored endpoint is bound on the next start (READY -> PAUSED). */
    CHECK(gst_element_set_state(rx.pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "to READY");
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "restart PLAYING from READY");
    g_object_get(rx.el, "used-socket", &used, NULL);
    CHECK(used && socket_port(used) == next_port, "restart binds the stored uri endpoint");
    if (used)
        g_object_unref(used);
    CHECK(sock_send("127.0.0.1", next_port, pkt, sizeof(pkt)), "send to the stored endpoint");
    {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        CHECK(sample_equals(s, pkt, sizeof(pkt)), "stored endpoint receives after restart");
        if (s)
            gst_sample_unref(s);
    }

    /* And on a restart from NULL. */
    g_free(uri);
    next_port = free_udp_port();
    uri = g_strdup_printf("udp://127.0.0.1:%d", next_port);
    g_object_set(rx.el, "uri", uri, NULL);
    CHECK(gst_element_set_state(rx.pipe, GST_STATE_NULL) != GST_STATE_CHANGE_FAILURE, "to NULL");
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "restart PLAYING from NULL");
    g_object_get(rx.el, "used-socket", &used, NULL);
    CHECK(used && socket_port(used) == next_port, "restart from NULL binds the stored endpoint");
    if (used)
        g_object_unref(used);

    /* A stored endpoint that cannot be bound fails the next start. */
    {
        guint16 busy_port = 0;
        GSocket *busy = bound_socket("127.0.0.1", &busy_port);
        GstStateChangeReturn r;
        GstMessage *m;
        CHECK(busy != NULL, "busy socket");
        g_object_set(rx.el, "port", (gint)busy_port, NULL);
        CHECK(gst_element_set_state(rx.pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
              "to READY before the busy restart");
        r = play(&rx);
        m = bus_wait(&rx, GST_MESSAGE_ERROR, GST_SECOND / 2);
        CHECK(r == GST_STATE_CHANGE_FAILURE || m != NULL, "busy stored endpoint fails the start");
        if (m)
            gst_message_unref(m);
        if (busy)
            g_object_unref(busy);
    }
    g_free(uri);
    pipe_free(&rx);
    gst_caps_unref(caps);
}

/* Same contract under contention: endpoint writes from the application
 * thread while the source pad answers URI queries (as upstream elements do
 * from the streaming thread) must not corrupt the running receiver. */
typedef struct {
    GstPad *pad;
    gint stop;
    guint queries;
} UriQuerier;

static gpointer uri_query_loop(gpointer data)
{
    UriQuerier *q = data;
    while (!g_atomic_int_get(&q->stop)) {
        GstQuery *query = gst_query_new_uri();
        gst_pad_query(q->pad, query);
        gst_query_unref(query);
        q->queries++;
    }
    return NULL;
}

static void test_src_uri_writes_race_queries(void)
{
    static const guint8 pkt[] = {0x77, 0x66};
    UriQuerier q = {0};
    GThread *t;
    gint bound, i;
    Pipe rx;

    if (!rx_open(&rx, "address=127.0.0.1 port=0")) {
        CHECK(0, "rx parse");
        pipe_free(&rx);
        return;
    }
    CHECK(play(&rx) != GST_STATE_CHANGE_FAILURE, "rx PLAYING");
    bound = rx_port(&rx);
    q.pad = gst_element_get_static_pad(rx.el, "src");
    t = g_thread_new("uri-query", uri_query_loop, &q);
    for (i = 0; i < 20000; i++) {
        gchar *uri = g_strdup_printf("udp://127.0.0.%d:%d", 1 + (i % 200), 20000 + (i % 1000));
        g_object_set(rx.el, "uri", uri, NULL);
        g_object_set(rx.el, "port", 21000 + (i % 1000), NULL);
        g_object_set(rx.el, "address", (i & 1) ? "127.0.0.1" : "127.0.0.9", NULL);
        g_free(uri);
    }
    g_atomic_int_set(&q.stop, 1);
    g_thread_join(t);
    gst_object_unref(q.pad);
    CHECK(q.queries > 0, "uri queries ran during the writes");
    CHECK(sock_send("127.0.0.1", bound, pkt, sizeof(pkt)), "send after the writes");
    {
        GstSample *s = rx_pull(&rx, 3 * GST_SECOND);
        CHECK(sample_equals(s, pkt, sizeof(pkt)), "receiver survives concurrent uri writes");
        if (s)
            gst_sample_unref(s);
    }
    pipe_free(&rx);
}

/* DS docs list the Rivermax-only receive properties; on this wrap they are
 * accepted and read back (documented no-op). */
static void test_src_rivermax_props_store(void)
{
    GstElement *src = gst_element_factory_make("nvdsudpsrc", NULL);
    guint header = 0, npack = 0, pmult = 0;
    gchar *local = NULL, *srcaddr = NULL;
    guint64 lat = 0;

    g_object_set(src, "header-size", 12u, "num-packets", 2000u, "payload-multiple", 4u,
                 "local-iface-ip", "192.168.1.2", "source-address", "192.168.1.9", "latency-offset",
                 (guint64)5000, NULL);
    /* A second write of the same keys must still be accepted. */
    g_object_set(src, "header-size", 20u, "local-iface-ip", "192.168.1.3", NULL);
    g_object_get(src, "header-size", &header, "num-packets", &npack, "payload-multiple", &pmult,
                 "local-iface-ip", &local, "source-address", &srcaddr, "latency-offset", &lat,
                 NULL);
    CHECK(header == 20 && npack == 2000 && pmult == 4, "rivermax numeric props store");
    CHECK(local && strcmp(local, "192.168.1.3") == 0, "local-iface-ip stores");
    CHECK(srcaddr && strcmp(srcaddr, "192.168.1.9") == 0, "source-address stores");
    CHECK(lat == 5000, "latency-offset stores");
    g_free(local);
    g_free(srcaddr);
    gst_object_unref(src);
}

/* ---- multicast (src + sink) ---- */

/* DS docs: "address/host: ... multicast group", "auto-multicast: join/leave
 * multicast groups", "loop: Multicast loopback". A local sender with loop=true
 * reaches a local receiver joined to the group; with loop=false it does not. */
/* Whether this host delivers a looped-back multicast datagram at all, checked
 * with plain sockets (a firewall or the default route's interface can drop
 * it). Without that the element's loop property cannot be observed. */
static gboolean host_multicast_loops(const char *group)
{
    gboolean ok = FALSE;
    GInetAddress *g = g_inet_address_new_from_string(group);
    GSocket *r = g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_DATAGRAM, 0, NULL);
    GSocket *t = g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_DATAGRAM, 0, NULL);
    GSocketAddress *bind_addr = g_inet_socket_address_new(g, 0);
    if (r && t && g_socket_bind(r, bind_addr, TRUE, NULL) &&
        g_socket_join_multicast_group(r, g, FALSE, NULL, NULL)) {
        GSocketAddress *local = g_socket_get_local_address(r, NULL);
        guint16 port = local ? g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(local)) : 0;
        GSocketAddress *to = g_inet_socket_address_new(g, port);
        g_socket_set_multicast_loopback(t, TRUE);
        g_socket_set_timeout(r, 1);
        char buf[8];
        ok = port && g_socket_send_to(t, to, "probe", 5, NULL, NULL) == 5 &&
             g_socket_receive(r, buf, sizeof buf, NULL, NULL) == 5;
        g_object_unref(to);
        if (local)
            g_object_unref(local);
    }
    g_object_unref(bind_addr);
    if (r)
        g_object_unref(r);
    if (t)
        g_object_unref(t);
    g_object_unref(g);
    return ok;
}

static void test_multicast_loop(void)
{
    static const guint8 pkt[] = {'m', 'c', 'a', 's', 't'};
    const char *group = "239.255.77.77";
    gint pass;

    if (!host_multicast_loops(group)) {
        printf("note: this host does not loop multicast back; multicast loop not checked\n");
        return;
    }

    for (pass = 0; pass < 2; pass++) {
        gboolean loop = pass == 0;
        Pipe rx, tx;
        gchar *props;
        GstSample *s;
        gint port;
        GstMessage *m;

        props = g_strdup_printf("address=%s port=0 auto-multicast=true", group);
        if (!rx_open(&rx, props)) {
            CHECK(0, "mc rx parse");
            g_free(props);
            pipe_free(&rx);
            return;
        }
        g_free(props);
        if (play(&rx) == GST_STATE_CHANGE_FAILURE) {
            printf("note: multicast receiver unavailable here; multicast loop not checked\n");
            pipe_free(&rx);
            return;
        }
        port = rx_port(&rx);
        props = g_strdup_printf("host=%s port=%d auto-multicast=true loop=%s", group, port,
                                loop ? "true" : "false");
        if (!tx_open(&tx, props)) {
            CHECK(0, "mc tx parse");
            g_free(props);
            pipe_free(&tx);
            pipe_free(&rx);
            return;
        }
        g_free(props);
        CHECK(play(&tx) != GST_STATE_CHANGE_FAILURE, "mc tx PLAYING");
        tx_push(&tx, pkt, sizeof(pkt));
        m = bus_wait(&tx, GST_MESSAGE_ERROR, GST_SECOND / 4);
        if (m) {
            printf("note: multicast send failed here (no multicast route); not checked\n");
            gst_message_unref(m);
            pipe_free(&tx);
            pipe_free(&rx);
            return;
        }
        s = rx_pull(&rx, loop ? 3 * GST_SECOND : GST_SECOND / 2);
        if (loop)
            CHECK(sample_equals(s, pkt, sizeof(pkt)), "loop=true: group member receives");
        else
            CHECK(s == NULL, "loop=false: local group member receives nothing");
        if (s)
            gst_sample_unref(s);
        pipe_free(&tx);
        pipe_free(&rx);
    }
}

/* ---- nvdsudpsink ---- */

/* DS docs "host/port: destination"; each buffer is sent as one datagram with
 * exactly the buffer bytes; EOS propagates to the bus. */
static void test_sink_sends_datagrams(void)
{
    static const guint8 d0[] = {0x80, 0x21, 0, 1, 'h', 'i'};
    static const guint8 d1[] = {0x80, 0x21, 0, 2};
    guint8 buf[2048];
    guint16 port = 0;
    GSocket *peer = bound_socket("127.0.0.1", &port);
    gchar *props;
    GstMessage *m;
    gssize n;
    Pipe tx;

    if (!peer) {
        CHECK(0, "bind peer");
        return;
    }
    props = g_strdup_printf("host=127.0.0.1 port=%u", port);
    if (!tx_open(&tx, props)) {
        CHECK(0, "tx parse");
        g_free(props);
        pipe_free(&tx);
        g_object_unref(peer);
        return;
    }
    g_free(props);
    CHECK(play(&tx) != GST_STATE_CHANGE_FAILURE, "tx PLAYING");
    tx_push(&tx, d0, sizeof(d0));
    tx_push(&tx, d1, sizeof(d1));
    n = sock_recv(peer, buf, sizeof(buf), NULL, 3000);
    CHECK(n == (gssize)sizeof(d0) && memcmp(buf, d0, sizeof(d0)) == 0, "datagram 1 == buffer 1");
    n = sock_recv(peer, buf, sizeof(buf), NULL, 3000);
    CHECK(n == (gssize)sizeof(d1) && memcmp(buf, d1, sizeof(d1)) == 0, "datagram 2 == buffer 2");
    {
        GstFlowReturn fr;
        g_signal_emit_by_name(tx.app, "end-of-stream", &fr);
    }
    m = bus_wait(&tx, GST_MESSAGE_EOS | GST_MESSAGE_ERROR, 3 * GST_SECOND);
    CHECK(m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS, "sink posts EOS");
    if (m)
        gst_message_unref(m);
    pipe_free(&tx);
    g_object_unref(peer);
}

/* udpsink contract "socket: Socket to use for UDP sending" and "close-socket:
 * Close socket if passed as property on state change". A socket supplied in
 * NULL state is the one the datagrams leave from (receiver sees its port); it
 * survives NULL with close-socket=false and is closed with close-socket=true. */
static void test_sink_socket_property(void)
{
    static const guint8 pkt[] = {'s', 'o', 'c', 'k'};
    gint pass;

    for (pass = 0; pass < 2; pass++) {
        gboolean close_socket = pass == 1;
        guint16 peer_port = 0, own_port = 0, from_port = 0;
        GSocket *peer = bound_socket("127.0.0.1", &peer_port);
        GSocket *own = bound_socket("127.0.0.1", &own_port);
        GSocket *readback = NULL;
        guint8 buf[64];
        gchar *props;
        gssize n;
        Pipe tx;

        if (!peer || !own) {
            CHECK(0, "bind sockets");
            if (peer)
                g_object_unref(peer);
            if (own)
                g_object_unref(own);
            return;
        }
        props = g_strdup_printf("host=127.0.0.1 port=%u", peer_port);
        if (!tx_open(&tx, props)) {
            CHECK(0, "tx parse");
            g_free(props);
            pipe_free(&tx);
            g_object_unref(peer);
            g_object_unref(own);
            return;
        }
        g_free(props);
        g_object_set(tx.el, "socket", own, "close-socket", close_socket, NULL);
        g_object_get(tx.el, "socket", &readback, NULL);
        CHECK(readback == own, "socket reads back in NULL state");
        if (readback)
            g_object_unref(readback);
        CHECK(play(&tx) != GST_STATE_CHANGE_FAILURE, "tx PLAYING");
        tx_push(&tx, pkt, sizeof(pkt));
        n = sock_recv(peer, buf, sizeof(buf), &from_port, 3000);
        CHECK(n == (gssize)sizeof(pkt) && memcmp(buf, pkt, sizeof(pkt)) == 0, "datagram arrives");
        CHECK(from_port == own_port, "datagram leaves from the supplied socket");
        gst_element_set_state(tx.pipe, GST_STATE_NULL);
        if (close_socket)
            CHECK(g_socket_is_closed(own), "close-socket=true closes the supplied socket");
        else
            CHECK(!g_socket_is_closed(own), "close-socket=false keeps the supplied socket open");
        pipe_free(&tx);
        g_object_unref(peer);
        g_object_unref(own);
    }
}

/* GStreamer convention: a send that cannot be performed is reported on the
 * bus (error or warning), never silently dropped as success. Port 0 is not a
 * valid UDP destination. */
static void test_sink_send_failure_reported(void)
{
    static const guint8 pkt[] = {1};
    GstMessage *m;
    Pipe tx;

    if (!tx_open(&tx, "host=127.0.0.1 port=0")) {
        CHECK(0, "tx parse");
        pipe_free(&tx);
        return;
    }
    CHECK(play(&tx) != GST_STATE_CHANGE_FAILURE, "tx PLAYING");
    {
        GstBuffer *b = gst_buffer_new_memdup(pkt, sizeof(pkt));
        GstFlowReturn fr;
        g_signal_emit_by_name(tx.app, "push-buffer", b, &fr);
        gst_buffer_unref(b);
    }
    m = bus_wait(&tx, GST_MESSAGE_ERROR | GST_MESSAGE_WARNING, 3 * GST_SECOND);
    CHECK(m != NULL, "undeliverable datagram is reported on the bus");
    if (m)
        gst_message_unref(m);
    pipe_free(&tx);
}

/* GObject property contract on the sink, in a running pipeline. */
static void test_sink_props_while_running(void)
{
    gboolean amc = FALSE, loop = TRUE, cs = TRUE, sync = TRUE, qos = FALSE, async = TRUE;
    gchar *host = NULL;
    gint port = 0;
    Pipe tx;

    if (!tx_open(&tx, "host=127.0.0.1 port=9")) {
        CHECK(0, "tx parse");
        pipe_free(&tx);
        return;
    }
    CHECK(play(&tx) != GST_STATE_CHANGE_FAILURE, "tx PLAYING");
    g_object_set(tx.el, "host", "127.0.0.2", "port", 10, "auto-multicast", TRUE, "loop", FALSE,
                 "close-socket", FALSE, "sync", FALSE, "qos", TRUE, "async", FALSE, NULL);
    g_object_get(tx.el, "host", &host, "port", &port, "auto-multicast", &amc, "loop", &loop,
                 "close-socket", &cs, "sync", &sync, "qos", &qos, "async", &async, NULL);
    CHECK(host && strcmp(host, "127.0.0.2") == 0 && port == 10, "host/port read back");
    CHECK(amc && !loop && !cs, "multicast/close-socket read back");
    CHECK(!sync && qos && !async, "basesink props read back");
    g_free(host);
    pipe_free(&tx);
}

/* DS docs list the Rivermax-only send properties; accepted and stored. */
static void test_sink_rivermax_props_store(void)
{
    GstElement *sink = gst_element_factory_make("nvdsudpsink", NULL);
    guint ppc = 0, chunk = 0;
    gchar *ptp = NULL, *render = NULL, *local = NULL;
    guint64 off = 0;

    g_object_set(sink, "packets-per-chunk", 32u, "chunk-size", 50u, "ptp-src", "10.0.0.5",
                 "render-thread-core", "2,3", "rtp-timestamp-offset", (guint64)90000,
                 "local-iface-ip", "10.0.0.7", NULL);
    g_object_set(sink, "packets-per-chunk", 33u, NULL);
    g_object_get(sink, "packets-per-chunk", &ppc, "chunk-size", &chunk, "ptp-src", &ptp,
                 "render-thread-core", &render, "rtp-timestamp-offset", &off, "local-iface-ip",
                 &local, NULL);
    CHECK(ppc == 33 && chunk == 50, "chunking props store");
    CHECK(ptp && strcmp(ptp, "10.0.0.5") == 0, "ptp-src stores");
    CHECK(render && strcmp(render, "2,3") == 0, "render-thread-core stores");
    CHECK(off == 90000, "rtp-timestamp-offset stores");
    CHECK(local && strcmp(local, "10.0.0.7") == 0, "local-iface-ip stores");
    g_free(ptp);
    g_free(render);
    g_free(local);
    gst_object_unref(sink);
}

/* ---- fallback inner elements (udp_gio.h) ---- */

/* udp_gio.h states the fallback elements use GStreamer udpsrc/udpsink
 * property names; their defaults follow the udpsrc/udpsink documentation. */
static void test_gio_elements_follow_udp_names(void)
{
    GstElement *src = gst_nv_dsudp_gio_src_new();
    GstElement *sink = gst_nv_dsudp_gio_sink_new();
    GstCaps *caps = gst_caps_from_string("application/x-rtp");
    GstCaps *c = (GstCaps *)1;
    GSocket *sock = (GSocket *)1, *own;
    gchar *addr = NULL, *iface = (gchar *)1, *host = NULL;
    gint port = 0, bufsz = -1;
    gboolean reuse = FALSE, amc = FALSE, loop = FALSE, cs = FALSE;
    guint64 to = 1;
    guint16 own_port = 0;

    CHECK(src && sink, "gio elements construct");
    if (!src || !sink)
        return;
    g_object_get(src, "port", &port, "address", &addr, "reuse", &reuse, "buffer-size", &bufsz,
                 "auto-multicast", &amc, "loop", &loop, "multicast-iface", &iface, "timeout", &to,
                 "caps", &c, "used-socket", &sock, NULL);
    CHECK(port == 5004 && addr && strcmp(addr, "0.0.0.0") == 0, "src port/address defaults");
    CHECK(reuse && amc && loop, "src reuse/auto-multicast/loop default TRUE");
    CHECK(bufsz == 0 && to == 0 && iface == NULL && c == NULL && sock == NULL,
          "src buffer-size/timeout/iface/caps/used-socket defaults");
    g_free(addr);
    g_object_set(src, "port", 6001, "address", "127.0.0.1", "reuse", FALSE, "buffer-size", 4096,
                 "auto-multicast", FALSE, "loop", FALSE, "multicast-iface", "lo", "timeout",
                 (guint64)7, "caps", caps, NULL);
    g_object_get(src, "port", &port, "address", &addr, "reuse", &reuse, "buffer-size", &bufsz,
                 "auto-multicast", &amc, "loop", &loop, "multicast-iface", &iface, "timeout", &to,
                 "caps", &c, NULL);
    CHECK(port == 6001 && addr && strcmp(addr, "127.0.0.1") == 0, "src port/address set");
    CHECK(!reuse && !amc && !loop && bufsz == 4096 && to == 7, "src scalars set");
    CHECK(iface && strcmp(iface, "lo") == 0 && c && gst_caps_is_equal(c, caps), "src iface/caps");
    g_object_set(src, "caps", caps, NULL);
    g_free(addr);
    g_free(iface);
    if (c)
        gst_caps_unref(c);

    g_object_get(sink, "port", &port, "loop", &loop, "close-socket", &cs, "socket", &sock, NULL);
    CHECK(port == 5004 && loop && cs && sock == NULL,
          "sink port/loop/close-socket/socket defaults");
    own = bound_socket("127.0.0.1", &own_port);
    g_object_set(sink, "host", "127.0.0.1", "port", 6002, "auto-multicast", TRUE, "loop", FALSE,
                 "close-socket", FALSE, "socket", own, NULL);
    g_object_get(sink, "host", &host, "port", &port, "auto-multicast", &amc, "loop", &loop,
                 "close-socket", &cs, "socket", &sock, NULL);
    CHECK(host && strcmp(host, "127.0.0.1") == 0 && port == 6002, "sink host/port set");
    CHECK(amc && !loop && !cs && sock == own, "sink flags/socket set");
    g_free(host);
    if (sock)
        g_object_unref(sock);
    gst_object_unref(sink);
    CHECK(own && !g_socket_is_closed(own), "close-socket=false leaves the socket open");
    if (own)
        g_object_unref(own);
    gst_object_unref(src);
    gst_caps_unref(caps);
}

static gpointer start_stop_thread(gpointer data)
{
    (void)data;
    for (int i = 0; i < 300; i++) {
        Pipe rx;
        if (!rx_open(&rx, "address=127.0.0.1 port=0") || play(&rx) == GST_STATE_CHANGE_FAILURE) {
            pipe_free(&rx);
            return GINT_TO_POINTER(1);
        }
        if (i % 3)
            g_usleep((gulong)(i % 50) * 10);
        pipe_free(&rx);
    }
    return NULL;
}

/* A receiver may be stopped at any time, also right after it was started, while its
 * streaming thread is still starting up. More threads than cores widen the window. */
static void test_src_stop_right_after_start(void)
{
    GThread *threads[8];
    for (guint i = 0; i < G_N_ELEMENTS(threads); i++)
        threads[i] = g_thread_new("start-stop", start_stop_thread, NULL);
    for (guint i = 0; i < G_N_ELEMENTS(threads); i++)
        CHECK(g_thread_join(threads[i]) == NULL, "receiver starts and stops");
}

static void hide_feature(const char *name)
{
    GstRegistry *reg = gst_registry_get();
    GstPluginFeature *f = gst_registry_lookup_feature(reg, name);
    if (f) {
        gst_registry_remove_feature(reg, f);
        gst_object_unref(f);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_unsetenv("LOCAL_IFACE_IP");
    g_gio_mode = argc > 1 && strcmp(argv[1], "gio") == 0;
    if (g_gio_mode) {
        hide_feature("udpsrc");
        hide_feature("udpsink");
        CHECK(gst_element_factory_find("udpsrc") == NULL, "udpsrc hidden");
        CHECK(gst_element_factory_find("udpsink") == NULL, "udpsink hidden");
    }
    {
        GstElementFactory *f = gst_element_factory_find("appsrc");
        if (!f) {
            printf("SKIP appsrc/appsink not available\n");
            return 0;
        }
        gst_object_unref(f);
    }
    CHECK(gst_nv_dsudp_register(NULL), "register nvdsudp");

    test_src_receives_datagrams();
    test_src_default_address_any();
    test_src_caps_property();
    test_src_uri_property();
    test_src_reuse();
    test_src_buffer_size();
    test_src_timeout_message();
    test_src_flush_resumes();
    test_src_reconfigure_in_null();
    test_src_props_while_running();
    test_src_uri_writes_race_queries();
    test_src_stop_right_after_start();
    test_src_rivermax_props_store();
    test_multicast_loop();
    test_sink_sends_datagrams();
    test_sink_socket_property();
    test_sink_send_failure_reported();
    test_sink_props_while_running();
    test_sink_rivermax_props_store();
    if (g_gio_mode)
        test_gio_elements_follow_udp_names();

    if (g_fail) {
        fprintf(stderr, "%d checks failed (%s inner)\n", g_fail, g_gio_mode ? "gio" : "default");
        return 1;
    }
    printf("nvdsudp network contract ok (%s inner)\n", g_gio_mode ? "gio" : "default");
    return 0;
}
