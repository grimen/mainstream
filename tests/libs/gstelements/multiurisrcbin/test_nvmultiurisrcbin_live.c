/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live file:// + REST add for nvmultiurisrcbin, written from
 * the packet contract BEFORE implementation:
 *
 *   SKIP without nvmultiurisrcbin, nvurisrcbin, nvstreammux, uridecodebin,
 *   nvv4l2decoder, or a generated H.264 clip.
 *   Else: uri-list with 1–2 file:// clips PLAYING → EOS, ≥1 buffer, mux
 *   NvDsBatchMeta. REST: empty uri-list, POST /api/v1/stream/add a file://
 *   URI, see a new source flow. Skip REST only if the port cannot bind.
 *
 * CPU CI has no VA / no media file — this binary must SKIP (^SKIP), not FAIL.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#define FRAME_W 256
#define FRAME_H 256
#define NUM_BUFFERS 12

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    guint buffers;
    guint batches;
    guint max_frames;
    /* Frame_meta->sensorInfo_meta filled from the source table
     * (creator s_nvmultiurisrcbincreator_probe_func_add_sensorInfo). */
    const char *uri;
    guint sensor_ok;
    guint sensor_bad;
} ProbeStats;

static void check_sensor_info(ProbeStats *st, const NvDsFrameMeta *fm)
{
    gchar *want_id = g_strdup_printf("cam%u", fm->source_id);
    gchar *want_name = g_strdup_printf("name%u", fm->source_id);
    const NvDsSensorInfo_meta *si = &fm->sensorInfo_meta;

    if (si->source_id == fm->source_id && g_strcmp0(si->sensor_id, want_id) == 0 &&
        g_strcmp0(si->sensor_name, want_name) == 0 && g_strcmp0(si->uri, st->uri) == 0)
        st->sensor_ok++;
    else
        st->sensor_bad++;
    g_free(want_id);
    g_free(want_name);
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ProbeStats *st = user;
    GstBuffer *buf;

    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    st->buffers++;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (buf) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
        if (bm) {
            st->batches++;
            if (bm->num_frames_in_batch > st->max_frames)
                st->max_frames = bm->num_frames_in_batch;
            if (st->uri) {
                for (NvDsFrameMetaList *l = bm->frame_meta_list; l; l = l->next)
                    check_sensor_info(st, l->data);
            }
        }
    }
    return GST_PAD_PROBE_OK;
}

static gboolean run_pipeline_eos(const char *desc, const char *what)
{
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;
    gboolean ok = FALSE;

    pipe = gst_parse_launch(desc, &err);
    if (!pipe) {
        fprintf(stderr, "%s parse: %s\n", what, err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    bus = gst_element_get_bus(pipe);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "%s PLAYING failed\n", what);
        gst_object_unref(bus);
        gst_object_unref(pipe);
        return FALSE;
    }
    msg = gst_bus_timed_pop_filtered(bus, 25 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
        ok = TRUE;
    else if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "%s: %s (%s)\n", what, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return ok;
}

static gboolean generate_clip(const char *path)
{
    const char *enc = NULL;
    const char *parse = have_factory("h264parse") ? "h264parse ! " : "";
    const char *mux = NULL;
    const char *fmt = "I420";
    gchar *desc;
    gboolean ok;

    if (!have_factory("videotestsrc"))
        return FALSE;
    if (have_factory("x264enc"))
        enc = "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=15";
    else if (have_factory("vah264enc")) {
        enc = "vah264enc";
        fmt = "NV12";
    }
    else if (have_factory("nvv4l2h264enc")) {
        enc = "nvv4l2h264enc";
        fmt = "NV12";
    }
    else
        return FALSE;

    if (have_factory("qtmux"))
        mux = "qtmux";
    else if (have_factory("mp4mux"))
        mux = "mp4mux";

    if (mux) {
        desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                               "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                               "%s ! %s%s ! filesink location=%s",
                               NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, parse, mux, path);
    }
    else {
        desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                               "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                               "%s ! video/x-h264,stream-format=byte-stream,alignment=au ! "
                               "%sfilesink location=%s",
                               NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, parse, path);
    }
    ok = run_pipeline_eos(desc, "clip generate");
    g_free(desc);
    return ok && access(path, R_OK) == 0;
}

static guint count_factory(GstBin *bin, const char *want)
{
    GstIterator *it;
    guint n = 0;

    it = gst_bin_iterate_recurse(bin);
    for (;;) {
        GValue v = G_VALUE_INIT;
        GstIteratorResult r = gst_iterator_next(it, &v);
        if (r == GST_ITERATOR_OK) {
            GstElement *e = g_value_get_object(&v);
            GstElementFactory *f = gst_element_get_factory(e);
            const gchar *name = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
            if (name && strcmp(name, want) == 0)
                n++;
            g_value_unset(&v);
        }
        else if (r == GST_ITERATOR_RESYNC) {
            gst_iterator_resync(it);
        }
        else {
            break;
        }
    }
    gst_iterator_free(it);
    return n;
}

static void test_uri_list(const char *uri, int nsrc)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstPad *sinkpad;
    GstBus *bus;
    GstMessage *msg;
    ProbeStats st = {0, 0, 0, uri, 0, 0};
    guint nuri_ready = 0;
    gchar *desc, *list;
    int i;

    list = g_strdup(uri);
    for (i = 1; i < nsrc; i++) {
        gchar *more = g_strdup_printf("%s,%s", list, uri);
        g_free(list);
        list = more;
    }
    desc = g_strdup_printf("nvmultiurisrcbin name=src uri-list=\"%s\" sensor-id-list=cam0%s "
                           "sensor-name-list=name0%s "
                           "max-batch-size=%d width=%d height=%d disable-audio=true "
                           "file-loop=false batched-push-timeout=33000 port=0 ! "
                           "fakesink name=sink sync=false async=false",
                           list, nsrc > 1 ? ",cam1" : "", nsrc > 1 ? ",name1" : "", nsrc, FRAME_W,
                           FRAME_H);
    g_free(list);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse nvmultiurisrcbin ! fakesink");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse: %s\n", err->message);
            g_error_free(err);
        }
        return;
    }

    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    CHECK(src != NULL, "nvmultiurisrcbin in pipeline");
    CHECK(sink != NULL, "fakesink in pipeline");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    CHECK(sinkpad != NULL, "fakesink sink pad");
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &st, NULL);

    bus = gst_element_get_bus(pipe);
    /* DS 9.1 removes a source once it reaches EOS, so the inner
     * graph is counted when the uri-list sources exist (NULL->READY). */
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "uri-list READY");
    nuri_ready = src ? count_factory(GST_BIN(src), "nvurisrcbin") : 0;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "uri-list PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 25 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "uri-list bus message");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL uri-list n=%d: %s (%s)\n", nsrc, e ? e->message : "?",
                dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "uri-list EOS");
    }
    if (msg)
        gst_message_unref(msg);

    CHECK(st.buffers >= 1, "≥1 muxed buffer");
    CHECK(st.batches >= 1, "mux NvDsBatchMeta on ≥1 buffer");
    printf("uri-list n=%d sensorInfo ok=%u bad=%u\n", nsrc, st.sensor_ok, st.sensor_bad);
    CHECK(st.sensor_ok >= 1, "frame sensorInfo_meta filled (id/name/uri/source_id)");
    CHECK(st.sensor_bad == 0, "every frame sensorInfo_meta matches its source");
    if (src) {
        guint nmux = count_factory(GST_BIN(src), "nvstreammux");
        printf("uri-list n=%d buffers=%u batches=%u max_frames=%u nvurisrcbin=%u mux=%u\n", nsrc,
               st.buffers, st.batches, st.max_frames, nuri_ready, nmux);
        CHECK(nuri_ready == (guint)nsrc, "inner nvurisrcbin count matches uri-list");
        CHECK(nmux >= 1, "inner nvstreammux");
    }

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    if (src)
        gst_object_unref(src);
    gst_object_unref(pipe);
}

static gboolean http_post(const char *host, guint port, const char *path, const char *body,
                          char *resp, size_t resp_sz)
{
    int fd;
    struct sockaddr_in addr;
    gchar *req;
    size_t blen = strlen(body);
    ssize_t n, off = 0;
    struct timeval tv;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return FALSE;
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((guint16)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        return FALSE;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return FALSE;
    }
    req = g_strdup_printf("POST %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: application/json\r\n"
                          "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                          path, host, port, blen, body);
    n = send(fd, req, strlen(req), 0);
    g_free(req);
    if (n <= 0) {
        close(fd);
        return FALSE;
    }
    memset(resp, 0, resp_sz);
    while ((size_t)off + 1 < resp_sz) {
        n = recv(fd, resp + off, resp_sz - 1 - (size_t)off, 0);
        if (n <= 0)
            break;
        off += n;
    }
    close(fd);
    return off > 0;
}

static guint pick_rest_port(void)
{
    return (guint)(20000 + (getpid() % 1000));
}

static void test_rest_add(const char *uri)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstPad *sinkpad;
    GstBus *bus;
    ProbeStats st = {0, 0, 0, NULL, 0, 0};
    gchar *desc, *body;
    char resp[2048];
    guint port = pick_rest_port();
    guint nuri_added = 0;
    gint64 deadline;
    gboolean added = FALSE;

    desc = g_strdup_printf("nvmultiurisrcbin name=src max-batch-size=2 width=%d "
                           "height=%d disable-audio=true http-ip=127.0.0.1 http-port=%u "
                           "batched-push-timeout=33000 drop-pipeline-eos=true live-source=true ! "
                           "fakesink name=sink sync=false async=false",
                           FRAME_W, FRAME_H, port);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse REST pipeline");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse REST: %s\n", err->message);
            g_error_free(err);
        }
        return;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &st, NULL);
    bus = gst_element_get_bus(pipe);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "REST PLAYING failed\n");
        g_fail++;
        goto rest_done;
    }

    g_usleep(200 * 1000);
    body = g_strdup_printf("{\"key\":\"sensor\",\"value\":{\"camera_id\":\"rest1\","
                           "\"camera_name\":\"rest\",\"camera_url\":\"%s\","
                           "\"change\":\"camera_add\"}}",
                           uri);
    if (!http_post("127.0.0.1", port, "/api/v1/stream/add", body, resp, sizeof(resp))) {
        printf("SKIP REST cannot bind/connect 127.0.0.1:%u\n", port);
        g_free(body);
        goto rest_teardown;
    }
    g_free(body);
    printf("REST add response: %.200s\n", resp);
    CHECK(strstr(resp, "STREAM_ADD_SUCCESS") != NULL, "POST /api/v1/stream/add success");
    added = strstr(resp, "STREAM_ADD_SUCCESS") != NULL;
    /* Counted now: the clip ends and DS removes the source at EOS. */
    nuri_added = src ? count_factory(GST_BIN(src), "nvurisrcbin") : 0;

    deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND;
    while (st.buffers < 1 && g_get_monotonic_time() < deadline) {
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 200 * GST_MSECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        if (msg) {
            if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
                GError *e = NULL;
                gchar *dbg = NULL;
                gst_message_parse_error(msg, &e, &dbg);
                fprintf(stderr, "FAIL REST pipeline: %s (%s)\n", e ? e->message : "?",
                        dbg ? dbg : "");
                g_clear_error(&e);
                g_free(dbg);
                g_fail++;
                gst_message_unref(msg);
                break;
            }
            gst_message_unref(msg);
        }
    }
    if (added) {
        guint nuri = nuri_added;
        printf("REST add buffers=%u batches=%u nvurisrcbin=%u\n", st.buffers, st.batches, nuri);
        CHECK(st.buffers >= 1, "REST-added file:// produced ≥1 buffer");
        CHECK(st.batches >= 1, "REST-added source has mux batch meta");
        CHECK(nuri >= 1, "REST add created inner nvurisrcbin");
    }

rest_teardown:
    gst_element_set_state(pipe, GST_STATE_NULL);
rest_done:
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    if (src)
        gst_object_unref(src);
    gst_object_unref(pipe);
}

/* A non-looping source that reaches EOS is removed from the bin and a
 * "stream-remove" message is posted (creator EOS probe + removal thread).
 * drop-pipeline-eos keeps the pipeline alive so only the removal is seen. */
static void test_eos_removal(const char *uri)
{
    GError *err = NULL;
    GstElement *pipe, *src;
    GstBus *bus;
    gchar *desc;
    gboolean removed = FALSE;
    gint64 deadline;

    desc = g_strdup_printf("nvmultiurisrcbin name=src uri-list=\"%s\" sensor-id-list=camE "
                           "max-batch-size=1 width=%d height=%d disable-audio=true "
                           "file-loop=false batched-push-timeout=33000 port=0 "
                           "drop-pipeline-eos=true live-source=true ! "
                           "fakesink sync=false async=false",
                           uri, FRAME_W, FRAME_H);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse EOS-removal pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "EOS-removal PLAYING");
    deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND;
    while (!removed && g_get_monotonic_time() < deadline) {
        GstMessage *msg = gst_bus_timed_pop_filtered(bus, 200 * GST_MSECOND,
                                                     GST_MESSAGE_ELEMENT | GST_MESSAGE_ERROR);
        if (!msg)
            continue;
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gst_message_parse_error(msg, &e, NULL);
            fprintf(stderr, "FAIL EOS-removal: %s\n", e ? e->message : "?");
            g_clear_error(&e);
            g_fail++;
            gst_message_unref(msg);
            break;
        }
        {
            const GstStructure *s = gst_message_get_structure(msg);
            if (s && gst_structure_has_name(s, "stream-remove") &&
                g_strcmp0(gst_structure_get_string(s, "sensor-id"), "camE") == 0)
                removed = TRUE;
        }
        gst_message_unref(msg);
    }
    CHECK(removed, "stream-remove posted after source EOS");
    if (src) {
        guint nuri = 0;
        deadline = g_get_monotonic_time() + 2 * G_TIME_SPAN_SECOND;
        while ((nuri = count_factory(GST_BIN(src), "nvurisrcbin")) != 0 &&
               g_get_monotonic_time() < deadline)
            g_usleep(20 * 1000);
        printf("EOS removal removed=%d nvurisrcbin=%u\n", removed, nuri);
        CHECK(nuri == 0, "EOS source removed from the bin");
        gst_object_unref(src);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

#ifdef MS_TEST_NVDS_REST
#include "gst-nvdscustomevent.h"

/* Any HTTP method; returns the whole response or NULL. */
static gchar *http_req(guint port, const char *method, const char *path, const char *body)
{
    int fd;
    struct sockaddr_in addr;
    struct timeval tv = {5, 0};
    gchar *req;
    GString *resp;
    char buf[4096];
    ssize_t n;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return NULL;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((guint16)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return NULL;
    }
    req = g_strdup_printf("%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n"
                          "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                          "Connection: close\r\n\r\n%s",
                          method, path, port, body ? strlen(body) : 0, body ? body : "");
    n = send(fd, req, strlen(req), 0);
    g_free(req);
    if (n <= 0) {
        close(fd);
        return NULL;
    }
    resp = g_string_new(NULL);
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0)
        g_string_append_len(resp, buf, n);
    close(fd);
    if (resp->len == 0) {
        g_string_free(resp, TRUE);
        return NULL;
    }
    return g_string_free(resp, FALSE);
}

static guint free_port(void)
{
    struct sockaddr_in addr;
    socklen_t alen = sizeof(addr);
    guint port = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0)
        return 0;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &alen) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static gboolean reply_has(guint port, const char *method, const char *path, const char *body,
                          const char *status, const char *needle)
{
    gchar *r = http_req(port, method, path, body);
    gboolean ok = r && g_str_has_prefix(r, status) && strstr(r, needle) != NULL;

    if (!ok)
        fprintf(stderr, "  %s %s -> %.300s\n", method, path, r ? r : "(no reply)");
    g_free(r);
    return ok;
}

typedef struct {
    GMutex lock;
    guint buffers;
    guint infer_events;
    gchar *infer_stream;
    guint infer_interval;
    guint tracker_events;
    gchar *tracker_stream;
    gchar *tracker_config;
    guint analytics_events;
    gchar *analytics_config;
} EventStats;

static GstPadProbeReturn sink_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    EventStats *st = user;

    (void)pad;
    g_mutex_lock(&st->lock);
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        st->buffers++;
    }
    else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        switch ((guint)GST_EVENT_TYPE(ev)) {
            case GST_NVEVENT_INFER_INTERVAL_UPDATE:
                st->infer_events++;
                g_free(st->infer_stream);
                st->infer_stream = NULL;
                gst_nvevent_parse_infer_interval_update(ev, &st->infer_stream, &st->infer_interval);
                st->infer_stream = g_strdup(st->infer_stream);
                break;
            case GST_NVEVENT_NVTRACKER_CONFIG_UPDATE:
                st->tracker_events++;
                g_free(st->tracker_stream);
                g_free(st->tracker_config);
                st->tracker_stream = st->tracker_config = NULL;
                gst_nvevent_parse_nvtracker_config_update(ev, &st->tracker_stream,
                                                          &st->tracker_config);
                st->tracker_stream = g_strdup(st->tracker_stream);
                st->tracker_config = g_strdup(st->tracker_config);
                break;
            case GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE:
                st->analytics_events++;
                g_free(st->analytics_config);
                st->analytics_config = NULL;
                gst_nvevent_parse_analytics_reload_config_update(ev, &st->analytics_config);
                st->analytics_config = g_strdup(st->analytics_config);
                break;
            default:
                break;
        }
    }
    g_mutex_unlock(&st->lock);
    return GST_PAD_PROBE_OK;
}

static GstElement *find_inner(GstBin *bin, const char *factory)
{
    GstIterator *it = gst_bin_iterate_recurse(bin);
    GValue v = G_VALUE_INIT;
    GstElement *found = NULL;

    while (!found && gst_iterator_next(it, &v) == GST_ITERATOR_OK) {
        GstElement *e = g_value_get_object(&v);
        GstElementFactory *f = gst_element_get_factory(e);
        if (f && g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)), factory) == 0)
            found = gst_object_ref(e);
        g_value_reset(&v);
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return found;
}

/* DS REST API on a running pipeline (DS 9.1 REST docs, s_*_api_impl call
 * sites): health routes report the pipeline up, infer / nvtracker /
 * analytics requests reach downstream elements as the gst-nvdscustomevent.h
 * events, dec / conv requests change the source's decoder / converter, and
 * a streaming source can be removed. */
static void test_rest_playing(const char *uri)
{
    EventStats st;
    GError *err = NULL;
    GstElement *pipe, *src, *sink, *dec, *conv;
    GstPad *sinkpad = NULL;
    GstBus *bus;
    guint port = free_port();
    gchar *desc;
    gint64 deadline;
    guint n;

    memset(&st, 0, sizeof(st));
    g_mutex_init(&st.lock);
    desc = g_strdup_printf("nvmultiurisrcbin name=src uri-list=\"%s\" sensor-id-list=camL "
                           "sensor-name-list=nameL file-loop=true max-batch-size=2 width=%d "
                           "height=%d batched-push-timeout=33000 live-source=true "
                           "drop-pipeline-eos=true ip-address=127.0.0.1 port=%u ! "
                           "fakesink name=sink sync=false async=false",
                           uri, FRAME_W, FRAME_H, port);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse REST playing pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    g_object_set(pipe, "auto-flush-bus", FALSE, NULL);
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    sinkpad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                      sink_probe, &st, NULL);
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "REST playing pipeline PLAYING");
    deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND;
    do {
        g_usleep(20 * 1000);
        g_mutex_lock(&st.lock);
        n = st.buffers;
        g_mutex_unlock(&st.lock);
    } while (n < 2 && g_get_monotonic_time() < deadline);
    CHECK(n >= 2, "looping source streams");
    gst_element_get_state(pipe, NULL, NULL, 5 * GST_SECOND);
    {
        gchar *probe = http_req(port, "GET", "/api/v1/live", NULL);
        if (!probe) {
            printf("note: REST cannot connect 127.0.0.1:%u; running-pipeline REST skipped\n", port);
            goto out;
        }
        g_free(probe);
    }

    CHECK(reply_has(port, "GET", "/api/v1/health/get-dsready-state", NULL, "HTTP/1.1 200", "YES"),
          "ds-ready YES while PLAYING");
    CHECK(reply_has(port, "GET", "/api/v1/live", NULL, "HTTP/1.1 200", "YES"),
          "ds-liveness YES while PLAYING");
    CHECK(reply_has(port, "GET", "/api/v1/startup", NULL, "HTTP/1.1 200", "YES"),
          "ds-startup YES while PLAYING");

    CHECK(reply_has(port, "POST", "/api/v1/infer/set-interval",
                    "{\"stream\":{\"stream_id\":\"0\",\"interval\":3}}", "HTTP/1.1 200",
                    "INFER_INTERVAL_UPDATE_SUCCESS"),
          "infer set-interval on source 0");
    CHECK(reply_has(port, "POST", "/api/v1/nvtracker/config-path",
                    "{\"stream\":{\"stream_id\":\"0\",\"config_path\":\"/tmp/ms_tracker.yml\"}}",
                    "HTTP/1.1 200", "NVTRACKER_CONFIG_UPDATE_SUCCESS"),
          "nvtracker config-path on source 0");
    CHECK(reply_has(port, "POST", "/api/v1/analytics/reload-config",
                    "{\"stream\":{\"config_file_path\":\"/tmp/ms_analytics.txt\"}}", "HTTP/1.1 200",
                    "RELOAD_CONFIG_UPDATE_SUCCESS"),
          "analytics reload-config");
    deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    for (;;) {
        gboolean all;
        g_mutex_lock(&st.lock);
        all = st.infer_events && st.tracker_events && st.analytics_events;
        g_mutex_unlock(&st.lock);
        if (all || g_get_monotonic_time() >= deadline)
            break;
        g_usleep(20 * 1000);
    }
    g_mutex_lock(&st.lock);
    CHECK(st.infer_events == 1 && g_strcmp0(st.infer_stream, "0") == 0 && st.infer_interval == 3,
          "infer interval event downstream (stream 0, interval 3)");
    CHECK(st.tracker_events == 1 && g_strcmp0(st.tracker_stream, "0") == 0 &&
              g_strcmp0(st.tracker_config, "/tmp/ms_tracker.yml") == 0,
          "nvtracker config event downstream");
    CHECK(st.analytics_events == 1 && g_strcmp0(st.analytics_config, "/tmp/ms_analytics.txt") == 0,
          "analytics reload event downstream");
    g_mutex_unlock(&st.lock);

    /* dec / conv requests reach the running source's decoder / converter. */
    CHECK(reply_has(port, "POST", "/api/v1/dec/drop-frame-interval",
                    "{\"stream\":{\"stream_id\":\"0\",\"drop_frame_interval\":2}}", "HTTP/1.1 200",
                    "DROP_FRAME_INTERVAL_UPDATE_SUCCESS"),
          "dec drop-frame-interval on running source");
    dec = find_inner(GST_BIN(src), "nvv4l2decoder");
    if (dec && g_object_class_find_property(G_OBJECT_GET_CLASS(dec), "drop-frame-interval")) {
        guint dfi = 0;
        g_object_get(dec, "drop-frame-interval", &dfi, NULL);
        CHECK(dfi == 2, "decoder drop-frame-interval updated");
    }
    else {
        printf("note: no nvv4l2decoder with drop-frame-interval in the source\n");
    }
    if (dec)
        gst_object_unref(dec);
    CHECK(reply_has(port, "POST", "/api/v1/conv/srccrop",
                    "{\"stream\":{\"stream_id\":\"0\",\"src_crop\":\"0:0:64:64\"}}", "HTTP/1.1 200",
                    "SRC_CROP_UPDATE_SUCCESS"),
          "conv srccrop on running source");
    conv = find_inner(GST_BIN(src), "nvvideoconvert");
    CHECK(conv != NULL, "running source has an nvvideoconvert");
    if (conv) {
        gchar *crop = NULL;
        g_object_get(conv, "src-crop", &crop, NULL);
        CHECK(g_strcmp0(crop, "0:0:64:64") == 0, "converter src-crop updated");
        g_free(crop);
        gst_object_unref(conv);
    }

    /* Remove the streaming source over REST. */
    {
        gchar *body = g_strdup_printf("{\"key\":\"sensor\",\"value\":{\"camera_id\":\"camL\","
                                      "\"camera_url\":\"%s\",\"change\":\"camera_remove\"}}",
                                      uri);
        CHECK(reply_has(port, "POST", "/api/v1/stream/remove", body, "HTTP/1.1 200",
                        "STREAM_REMOVE_SUCCESS"),
              "remove a streaming source");
        g_free(body);
    }
    CHECK(count_factory(GST_BIN(src), "nvurisrcbin") == 0, "streaming source removed");
    {
        gchar *r = http_req(port, "GET", "/api/v1/stream/get-stream-info", NULL);
        CHECK(r && strstr(r, "stream-count") && !strstr(r, "camL"),
              "stream-info no longer lists the removed source");
        g_free(r);
    }

    printf("REST playing: infer=%u tracker=%u analytics=%u events\n", st.infer_events,
           st.tracker_events, st.analytics_events);
out:
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(sinkpad);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(pipe);
    g_free(st.infer_stream);
    g_free(st.tracker_stream);
    g_free(st.tracker_config);
    g_free(st.analytics_config);
    g_mutex_clear(&st.lock);
}
#endif

/* mode "Video-only" (default): "Video streams are muxed together; audio
 * streams are ignored". A clip with an audio track, with disable-audio=false,
 * still yields only video batches carrying the source's sensor info, and
 * reaches EOS without an error. */
static void test_audio_ignored(const char *dir)
{
    const char *aenc = have_factory("avenc_aac")    ? "avenc_aac"
                       : have_factory("voaacenc")   ? "voaacenc"
                       : have_factory("lamemp3enc") ? "lamemp3enc"
                                                    : NULL;
    gchar *path, *desc, *uri;
    ProbeStats st = {0, 0, 0, NULL, 0, 0};

    if (!aenc || !have_factory("audiotestsrc") || !have_factory("x264enc") ||
        !(have_factory("qtmux") || have_factory("mp4mux"))) {
        printf("note: no audio encoder / x264enc / mp4 muxer; audio-ignored case skipped\n");
        return;
    }
    path = g_build_filename(dir, "av.mp4", NULL);
    desc = g_strdup_printf(
        "%s name=m ! filesink location=%s "
        "videotestsrc num-buffers=%d ! video/x-raw,format=I420,width=%d,height=%d,"
        "framerate=30/1 ! x264enc tune=zerolatency speed-preset=ultrafast bframes=0 ! "
        "h264parse ! m. "
        "audiotestsrc num-buffers=20 ! audioconvert ! %s ! %sm.",
        have_factory("qtmux") ? "qtmux" : "mp4mux", path, NUM_BUFFERS, FRAME_W, FRAME_H, aenc,
        have_factory("aacparse") && strstr(aenc, "aac") ? "aacparse ! " : "");
    if (!run_pipeline_eos(desc, "av clip generate")) {
        printf("note: cannot produce an audio+video clip; audio-ignored case skipped\n");
        g_free(desc);
        unlink(path);
        g_free(path);
        return;
    }
    g_free(desc);
    uri = gst_filename_to_uri(path, NULL);
    st.uri = uri;
    {
        GError *err = NULL;
        GstElement *pipe, *sink;
        GstPad *pad;
        GstBus *bus;
        GstMessage *msg;

        desc = g_strdup_printf("nvmultiurisrcbin uri-list=\"%s\" sensor-id-list=cam0 "
                               "sensor-name-list=name0 mode=0 disable-audio=false "
                               "max-batch-size=1 width=%d height=%d batched-push-timeout=33000 "
                               "port=0 ! fakesink name=sink sync=false async=false",
                               uri, FRAME_W, FRAME_H);
        pipe = gst_parse_launch(desc, &err);
        g_free(desc);
        CHECK(pipe != NULL, "parse audio-ignored pipeline");
        if (pipe) {
            sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
            pad = gst_element_get_static_pad(sink, "sink");
            gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &st, NULL);
            bus = gst_element_get_bus(pipe);
            gst_element_set_state(pipe, GST_STATE_PLAYING);
            msg = gst_bus_timed_pop_filtered(bus, 25 * GST_SECOND,
                                             GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "audio+video clip reaches EOS");
            if (msg)
                gst_message_unref(msg);
            printf("audio-ignored: batches=%u max_frames=%u sensor ok=%u bad=%u\n", st.batches,
                   st.max_frames, st.sensor_ok, st.sensor_bad);
            CHECK(st.batches >= 1 && st.max_frames == 1, "video batches of one frame");
            CHECK(st.sensor_ok >= 1 && st.sensor_bad == 0, "video frames carry the sensor info");
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(bus);
            gst_object_unref(pad);
            gst_object_unref(sink);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }
    unlink(path);
    g_free(path);
    g_free(uri);
}

int main(int argc, char **argv)
{
    gchar *tmpdir = NULL;
    gchar *clip = NULL;
    gchar *uri = NULL;
    GError *err = NULL;
    int rc = 0;

    gst_init(&argc, &argv);

    if (!have_factory("nvmultiurisrcbin")) {
        printf("SKIP nvmultiurisrcbin factory missing (GST_PLUGIN_PATH?)\n");
        return 0;
    }
    if (!have_factory("nvurisrcbin")) {
        printf("SKIP no nvurisrcbin\n");
        return 0;
    }
    if (!have_factory("nvstreammux")) {
        printf("SKIP no nvstreammux\n");
        return 0;
    }
    if (!have_factory("uridecodebin")) {
        printf("SKIP no uridecodebin\n");
        return 0;
    }
    if (!have_factory("nvv4l2decoder")) {
        printf("SKIP no nvv4l2decoder\n");
        return 0;
    }

    tmpdir = g_dir_make_tmp("nvmultiurisrcbinXXXXXX", &err);
    if (!tmpdir) {
        printf("SKIP cannot create temp dir: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 0;
    }
    clip = g_build_filename(
        tmpdir, have_factory("qtmux") || have_factory("mp4mux") ? "clip.mp4" : "clip.h264", NULL);
    if (!generate_clip(clip)) {
        printf("SKIP cannot produce a clip (no x264enc/vah264enc/nvv4l2h264enc or mux)\n");
        g_free(clip);
        rmdir(tmpdir);
        g_free(tmpdir);
        return 0;
    }
    uri = gst_filename_to_uri(clip, NULL);
    if (!uri) {
        printf("SKIP cannot build file:// URI\n");
        unlink(clip);
        g_free(clip);
        rmdir(tmpdir);
        g_free(tmpdir);
        return 0;
    }
    printf("clip uri=%s\n", uri);
    test_uri_list(uri, 1);
    test_uri_list(uri, 2);
    test_rest_add(uri);
    test_eos_removal(uri);
    test_audio_ignored(tmpdir);
#ifdef MS_TEST_NVDS_REST
    test_rest_playing(uri);
#endif

    unlink(clip);
    rmdir(tmpdir);
    g_free(clip);
    g_free(tmpdir);
    g_free(uri);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        rc = 1;
    }
    return rc;
}
