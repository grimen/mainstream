/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GStreamer element contract: a pipeline can always be shut down. An
 * nvdsucx element blocked on its peer (a server waiting for a client, a
 * client waiting for the next frame, a sink waiting for the EOS
 * acknowledgement) must return from the PLAYING -> NULL transition instead of
 * hanging the application (deepstream-ucx-test stops its pipeline on Ctrl-C).
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gio/gio.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsucx.h"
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

static GstElement *launch(const char *desc)
{
    GError *err = NULL;
    GstElement *p = gst_parse_launch(desc, &err);
    if (!p)
        fprintf(stderr, "parse '%s': %s\n", desc, err ? err->message : "?");
    g_clear_error(&err);
    return p;
}

typedef struct {
    GstElement *pipe;
    GMutex mu;
    GCond cv;
    gboolean done;
} StopJob;

static gpointer stop_thread(gpointer data)
{
    StopJob *job = data;
    gst_element_set_state(job->pipe, GST_STATE_NULL);
    g_mutex_lock(&job->mu);
    job->done = TRUE;
    g_cond_signal(&job->cv);
    g_mutex_unlock(&job->mu);
    return NULL;
}

/* Sets the pipeline to NULL; a hang is fatal (the stuck thread cannot be
 * recovered), so report and exit. */
static void stop_within(GstElement *pipe, const char *what)
{
    StopJob job = {.pipe = pipe};
    gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    GThread *t;
    g_mutex_init(&job.mu);
    g_cond_init(&job.cv);
    t = g_thread_new("stop", stop_thread, &job);
    g_mutex_lock(&job.mu);
    while (!job.done)
        if (!g_cond_wait_until(&job.cv, &job.mu, deadline))
            break;
    g_mutex_unlock(&job.mu);
    if (!job.done) {
        fprintf(stderr, "FAIL: %s: PLAYING -> NULL did not return within 5 s\n", what);
        fflush(stderr);
        _exit(1);
    }
    g_thread_join(t);
    g_mutex_clear(&job.mu);
    g_cond_clear(&job.cv);
}

static void settle(void)
{
    /* Give the streaming thread time to block on its peer. */
    g_usleep(300 * 1000);
}

static void test_server_source_without_client(void)
{
    gchar *d = g_strdup_printf("nvdsucxserversrc addr=127.0.0.1 port=%u ! fakesink", free_port());
    GstElement *rx = launch(d);
    g_free(d);
    CHECK(rx && gst_element_set_state(rx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "server source listens");
    settle();
    stop_within(rx, "server source waiting for a client");
    gst_object_unref(rx);
}

static void test_server_sink_without_client(void)
{
    gchar *d = g_strdup_printf("appsrc name=up format=time caps=video/x-raw ! nvdsucxserversink "
                               "addr=127.0.0.1 port=%u",
                               free_port());
    GstElement *tx = launch(d), *up;
    g_free(d);
    CHECK(tx && gst_element_set_state(tx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "server sink listens");
    up = gst_bin_get_by_name(GST_BIN(tx), "up");
    gst_app_src_push_buffer(GST_APP_SRC(up), gst_buffer_new_allocate(NULL, 16, NULL));
    settle();
    stop_within(tx, "server sink waiting for a client");
    gst_object_unref(up);
    gst_object_unref(tx);
}

static void test_client_source_idle_peer(void)
{
    guint16 port = free_port();
    gchar *d = g_strdup_printf("appsrc name=up format=time caps=video/x-raw ! nvdsucxserversink "
                               "addr=127.0.0.1 port=%u",
                               port);
    GstElement *tx = launch(d), *rx, *up;
    g_free(d);
    CHECK(gst_element_set_state(tx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "server sink listens");
    d = g_strdup_printf("nvdsucxclientsrc addr=127.0.0.1 port=%u ! fakesink", port);
    rx = launch(d);
    g_free(d);
    CHECK(gst_element_set_state(rx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "client source connects");
    up = gst_bin_get_by_name(GST_BIN(tx), "up");
    gst_app_src_push_buffer(GST_APP_SRC(up), gst_buffer_new_allocate(NULL, 16, NULL));
    settle();
    /* The sender is alive but idle: the client source waits for the next frame. */
    stop_within(rx, "client source waiting for the next frame");
    gst_object_unref(rx);
    stop_within(tx, "server sink after its client left");
    gst_object_unref(up);
    gst_object_unref(tx);
}

static void test_sink_waiting_for_eos_ack(void)
{
    guint16 port = free_port();
    gchar *d = g_strdup_printf("appsrc name=up format=time caps=video/x-raw ! nvdsucxclientsink "
                               "addr=127.0.0.1 port=%u",
                               port);
    GstElement *tx, *up;
    GSocket *peer, *conn;
    GInetAddress *lo = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    GSocketAddress *sa = g_inet_socket_address_new(lo, port);
    /* A peer that accepts the connection but never answers EOS. */
    peer = g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, NULL);
    CHECK(peer && g_socket_bind(peer, sa, TRUE, NULL) && g_socket_listen(peer, NULL),
          "silent peer listens");
#ifdef TEST_HAVE_UCX
    /* A raw TCP listener is not a UCX peer: hold this UCX build on its host
     * TCP fallback (ucp_init fails at the library boundary). */
    ucx_fault.init = 1;
#else
    if (gst_nvdsucx_have_ucx()) {
        g_object_unref(peer);
        g_object_unref(sa);
        g_object_unref(lo);
        g_free(d);
        return;
    }
#endif
    tx = launch(d);
    g_free(d);
    CHECK(gst_element_set_state(tx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "client sink connects to the silent peer");
    conn = g_socket_accept(peer, NULL, NULL);
    up = gst_bin_get_by_name(GST_BIN(tx), "up");
    gst_app_src_end_of_stream(GST_APP_SRC(up));
    settle();
    stop_within(tx, "sink waiting for the EOS acknowledgement");
#ifdef TEST_HAVE_UCX
    ucx_fault.init = 0;
#endif
    if (conn)
        g_object_unref(conn);
    g_object_unref(peer);
    g_object_unref(sa);
    g_object_unref(lo);
    gst_object_unref(up);
    gst_object_unref(tx);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nvdsucx_register(NULL))
        return 1;
    test_server_source_without_client();
    test_server_sink_without_client();
    test_client_source_idle_peer();
    test_sink_waiting_for_eos_ack();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    puts("nvdsucx_stop: every blocked element stopped promptly");
    return 0;
}
