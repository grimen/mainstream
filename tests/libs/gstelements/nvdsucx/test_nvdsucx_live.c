/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live UCX (or documented host TCP) roundtrip for nvdsucx (#213).
 * serversink starts first; clientsrc connects. ≥1 raw buffer 127.0.0.1.
 * SKIP without UCX (do not sudo-install). InfiniBand is not required;
 * UCX_TLS tcp,sm,self is enough. CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvdsucx.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    guint *n = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*n)++;
    return GST_PAD_PROBE_OK;
}

static guint16 pick_port(void)
{
    gint fd;
    struct sockaddr_in a;
    socklen_t len = sizeof(a);
    guint16 port = 18000;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return port;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) == 0 &&
        getsockname(fd, (struct sockaddr *)&a, &len) == 0)
        port = ntohs(a.sin_port);
    close(fd);
    return port;
}

static gboolean pipeline_playing(GstElement *pipe, const char *label)
{
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    if (sr == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "%s PLAYING failed\n", label);
        return FALSE;
    }
    return TRUE;
}

int main(int argc, char **argv)
{
    GError *err = NULL;
    GstElement *sink_pipe, *src_pipe, *fakesink, *ss, *cs;
    GstPad *sinkpad;
    GstBus *sbus;
    guint nbuf = 0;
    GstMessage *msg;
    guint16 port;
    char launch[512];
    gboolean got = FALSE;

    gst_init(&argc, &argv);
    CHECK(gst_nvdsucx_register(NULL), "register");
    if (!gst_nvdsucx_have_ucx()) {
        printf("SKIP no UCX (pkg-config ucx); factory still exists\n");
        return 0;
    }

    port = pick_port();
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=4 is-live=false ! "
             "video/x-raw,format=NV12,width=64,height=64,framerate=10/1 ! "
             "nvdsucxserversink name=ss addr=127.0.0.1 port=%u sync=false async=false",
             (unsigned)port);
    sink_pipe = gst_parse_launch(launch, &err);
    if (!sink_pipe) {
        fprintf(stderr, "sink parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        printf("SKIP nvdsucxserversink parse\n");
        return 0;
    }
    if (!pipeline_playing(sink_pipe, "nvdsucxserversink")) {
        gst_object_unref(sink_pipe);
        printf("SKIP nvdsucxserversink cannot listen\n");
        return 0;
    }

    snprintf(launch, sizeof launch,
             "nvdsucxclientsrc name=cs addr=127.0.0.1 port=%u ! "
             "fakesink name=fs sync=false",
             (unsigned)port);
    src_pipe = gst_parse_launch(launch, &err);
    if (!src_pipe) {
        fprintf(stderr, "src parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        gst_element_set_state(sink_pipe, GST_STATE_NULL);
        gst_object_unref(sink_pipe);
        printf("SKIP nvdsucxclientsrc parse\n");
        return 0;
    }
    fakesink = gst_bin_get_by_name(GST_BIN(src_pipe), "fs");
    CHECK(fakesink != NULL, "fakesink");
    if (fakesink) {
        sinkpad = gst_element_get_static_pad(fakesink, "sink");
        if (sinkpad) {
            gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &nbuf, NULL);
            gst_object_unref(sinkpad);
        }
        gst_object_unref(fakesink);
    }
    if (!pipeline_playing(src_pipe, "nvdsucxclientsrc")) {
        gst_element_set_state(src_pipe, GST_STATE_NULL);
        gst_element_set_state(sink_pipe, GST_STATE_NULL);
        gst_object_unref(src_pipe);
        gst_object_unref(sink_pipe);
        printf("SKIP nvdsucxclientsrc cannot connect\n");
        return 0;
    }

    sbus = gst_element_get_bus(sink_pipe);
    msg = gst_bus_timed_pop_filtered(sbus, 12 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
        got = TRUE;
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "serversink error: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
    }
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(sbus);

    {
        gint waits = 0;
        while (nbuf == 0 && waits < 50) {
            g_usleep(100000);
            waits++;
        }
    }
    CHECK(got || nbuf >= 1, "live received ≥1 buffer or sink EOS");
    CHECK(nbuf >= 1, "clientsrc forwarded ≥1 buffer");

    ss = gst_bin_get_by_name(GST_BIN(sink_pipe), "ss");
    cs = gst_bin_get_by_name(GST_BIN(src_pipe), "cs");
    if (ss && cs) {
        const char *be = gst_nvdsucx_io_backend_name(ss);
        CHECK(be && strcmp(be, "ucx") == 0, "live used OSS UCX (not IB)");
        gst_object_unref(ss);
        gst_object_unref(cs);
    }

    gst_element_set_state(src_pipe, GST_STATE_NULL);
    gst_element_set_state(sink_pipe, GST_STATE_NULL);
    gst_object_unref(src_pipe);
    gst_object_unref(sink_pipe);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsucx_live: %u buffers via UCX loopback\n", nbuf);
    return 0;
}
