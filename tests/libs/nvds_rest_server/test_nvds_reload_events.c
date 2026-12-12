/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * REST reload, element side. Written BEFORE implementation from:
 *
 *   includes/gst-nvdscustomevent.h
 *     GST_NVEVENT_INFER_INTERVAL_UPDATE / _NVTRACKER_CONFIG_UPDATE /
 *     _ANALYTICS_RELOAD_CONFIG_UPDATE (downstream, serialized custom events)
 *   Apache DS 9.1 call sites in the tree:
 *     gst-utils/gstnvdscustomhelper/gst-nvdscustomevent.c   wire format:
 *       "nv-infer-interval-update"          stream_id (string), interval (uint)
 *       "nv-tracker-config-update"          stream_id (string), config_path (string)
 *       "nv-analytics-reload_config-update" config_file_path (string)
 *     gst-nvinfer/gstnvinfer.cpp       sink_event: interval := event interval
 *     gst-nvtracker/gstnvtracker.cpp   sink_event: read config_path, pass the
 *                                      text to NvMOT_UpdateParams; FALSE when
 *                                      there is none or it fails
 *     gst-nvdsanalytics/gstnvdsanalytics.cpp  sink_event: reload the config
 *     gst-nvmultiurisrcbin/gstdsnvmultiurisrcbin.cpp
 *       s_infer_api_impl / s_nvtracker_api_impl / s_analytics_api_impl:
 *       unknown stream id -> 500 "<NAME>_FAIL, Unable to find stream id ...";
 *       else push the event on the bin src pad; not pushed -> 500; else 200
 *       "<NAME>_SUCCESS"
 *
 * Elements run in GstHarness; events are built from the wire format above.
 * Needs GST_PLUGIN_PATH with nvinfer / nvtracker / nvdsanalytics
 * (+ nvmultiurisrcbin, nvurisrcbin, nvstreammux, y4mdec for the REST part).
 */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <glib/gstdio.h>
#include <gst/check/gstharness.h>
#include <gst/gst.h>

#include "gst-nvdscustomevent.h"
#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#ifndef MOCK_NVMOT_SO
#define MOCK_NVMOT_SO ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

/* ---- wire format (gst-nvdscustomevent.c) ---- */

static GstEvent *ev_infer(const char *stream_id, guint interval)
{
    GstStructure *s = gst_structure_new("nv-infer-interval-update", "stream_id", G_TYPE_STRING,
                                        stream_id, "interval", G_TYPE_UINT, interval, NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_INFER_INTERVAL_UPDATE, s);
}

static GstEvent *ev_tracker(const char *stream_id, const char *config_path)
{
    GstStructure *s = gst_structure_new("nv-tracker-config-update", "stream_id", G_TYPE_STRING,
                                        stream_id, "config_path", G_TYPE_STRING, config_path, NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_NVTRACKER_CONFIG_UPDATE, s);
}

static GstEvent *ev_analytics(const char *config_file_path)
{
    GstStructure *s = gst_structure_new("nv-analytics-reload_config-update", "config_file_path",
                                        G_TYPE_STRING, config_file_path, NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE, s);
}

static gchar *g_tmpdir;

static gchar *write_tmp(const char *name, const char *text)
{
    gchar *path = g_build_filename(g_tmpdir, name, NULL);
    CHECK(g_file_set_contents(path, text, -1, NULL), "write temp file");
    return path;
}

/* Pull every event the element forwarded; TRUE if one of `type` was among them. */
static gboolean forwarded(GstHarness *h, GstEventType type)
{
    gboolean seen = FALSE;
    GstEvent *e;

    while ((e = gst_harness_try_pull_event(h))) {
        if (GST_EVENT_TYPE(e) == type)
            seen = TRUE;
        gst_event_unref(e);
    }
    return seen;
}

static gboolean downstream_serialized(guint type)
{
    GstEventTypeFlags f = gst_event_type_get_flags((GstEventType)type);
    return (f & GST_EVENT_TYPE_DOWNSTREAM) && (f & GST_EVENT_TYPE_SERIALIZED) &&
           !(f & GST_EVENT_TYPE_UPSTREAM);
}

static void test_event_types(void)
{
    CHECK(downstream_serialized(GST_NVEVENT_INFER_INTERVAL_UPDATE),
          "infer-interval-update is downstream + serialized");
    CHECK(downstream_serialized(GST_NVEVENT_NVTRACKER_CONFIG_UPDATE),
          "tracker-config-update is downstream + serialized");
    CHECK(downstream_serialized(GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE),
          "analytics-reload-config-update is downstream + serialized");
}

/* ---- nvinfer: GST_NVEVENT_INFER_INTERVAL_UPDATE sets "interval" ---- */

static void test_nvinfer_interval(void)
{
    GstHarness *h;
    guint interval = 99;

    h = gst_harness_new("nvinfer");
    g_object_set(h->element, "interval", 0u, NULL);
    gst_harness_set_src_caps_str(h, "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    gst_harness_play(h);

    CHECK(gst_harness_push_event(h, ev_infer("0", 5)), "nvinfer handles infer-interval-update");
    g_object_get(h->element, "interval", &interval, NULL);
    CHECK(interval == 5, "nvinfer interval := 5 from the event");
    CHECK(forwarded(h, (GstEventType)GST_NVEVENT_INFER_INTERVAL_UPDATE),
          "nvinfer forwards infer-interval-update downstream");

    /* DS applies the interval to the element whatever stream sent it. */
    CHECK(gst_harness_push_event(h, ev_infer("3", 0)), "infer-interval-update stream 3");
    g_object_get(h->element, "interval", &interval, NULL);
    CHECK(interval == 0, "nvinfer interval := 0 from stream 3");

    /* Other custom events leave the interval alone. */
    g_object_set(h->element, "interval", 7u, NULL);
    gst_harness_push_event(h, ev_analytics("/nonexistent/a.txt"));
    g_object_get(h->element, "interval", &interval, NULL);
    CHECK(interval == 7, "analytics event does not touch nvinfer interval");
    gst_harness_teardown(h);
}

/* ---- nvtracker: GST_NVEVENT_NVTRACKER_CONFIG_UPDATE -> NvMOT_UpdateParams ---- */

static void test_nvtracker_config_update(void)
{
    const char *yml = "BaseConfig:\n  minDetectorConfidence: 0.3\n"
                      "TargetManagement:\n  maxTargetsPerStream: 99\n";
    gchar *cfg = write_tmp("tracker_update.yml", yml);
    GstHarness *h;
    gchar *desc;
    void *mock;
    int (*count)(void) = NULL;
    const char *(*last)(void) = NULL;

    if (!MOCK_NVMOT_SO[0]) {
        CHECK(FALSE, "MOCK_NVMOT_SO not defined");
        g_free(cfg);
        return;
    }
    /* ll-lib-file must be set before start: GstHarness plays on creation. */
    desc = g_strdup_printf("nvtracker ll-lib-file=%s", MOCK_NVMOT_SO);
    h = gst_harness_new_parse(desc);
    g_free(desc);
    gst_harness_set_src_caps_str(h, "video/x-raw,format=NV12,width=64,height=64,framerate=30/1");
    gst_harness_play(h);

    /* nvtracker dlopened the mock on start; share its instance. */
    mock = dlopen(MOCK_NVMOT_SO, RTLD_NOW | RTLD_NOLOAD);
    CHECK(mock != NULL, "nvtracker loaded ll-lib-file on start");
    if (mock) {
        count = (int (*)(void))dlsym(mock, "mock_nvmot_update_count");
        last = (const char *(*)(void))dlsym(mock, "mock_nvmot_last_config");
    }
    if (count && last) {
        CHECK(count() == 0, "no UpdateParams before the event");
        CHECK(gst_harness_push_event(h, ev_tracker("0", cfg)),
              "nvtracker handles tracker-config-update");
        CHECK(count() == 1, "NvMOT_UpdateParams called once");
        CHECK(strcmp(last(), yml) == 0, "NvMOT_UpdateParams gets the config file text");
        CHECK(forwarded(h, (GstEventType)GST_NVEVENT_NVTRACKER_CONFIG_UPDATE),
              "nvtracker forwards tracker-config-update downstream");

        /* Unreadable file: refused, so nvmultiurisrcbin answers 500 "event not
         * pushed". (DS only logs GST_ERROR here and still forwards.) */
        CHECK(!gst_harness_push_event(h, ev_tracker("0", "/nonexistent/ms381/tracker.yml")),
              "missing tracker config -> event not handled");
        CHECK(count() == 1, "no UpdateParams for a missing file");
    }
    else {
        CHECK(FALSE, "mock accessors resolved");
    }
    gst_harness_teardown(h);
    if (mock)
        dlclose(mock);

    /* Builtin NvMOT (IOU) implements NvMOT_UpdateParams too. */
    h = gst_harness_new("nvtracker");
    gst_harness_set_src_caps_str(h, "video/x-raw,format=NV12,width=64,height=64,framerate=30/1");
    gst_harness_play(h);
    CHECK(gst_harness_push_event(h, ev_tracker("0", cfg)),
          "builtin tracker handles tracker-config-update");
    gst_harness_teardown(h);

    /* A missing ll-lib-file falls back to the built-in NvMOT, which still
     * updates its parameters. */
    h = gst_harness_new_parse("nvtracker ll-lib-file=/nonexistent/ms381/libnvmot.so");
    gst_harness_set_src_caps_str(h, "video/x-raw,format=NV12,width=64,height=64,framerate=30/1");
    gst_harness_play(h);
    CHECK(gst_harness_push_event(h, ev_tracker("0", cfg)),
          "missing ll-lib-file -> built-in tracker handles tracker-config-update");
    gst_harness_teardown(h);

    /* No NvMOT context (dummy passthrough: three configs for two sub-batches):
     * nothing to update. */
    h = gst_harness_new_parse("nvtracker sub-batches=\"0;1\" "
                              "ll-config-file=\"/nonexistent/a.yml;/nonexistent/b.yml;"
                              "/nonexistent/c.yml\"");
    gst_harness_set_src_caps_str(h, "video/x-raw,format=NV12,width=64,height=64,framerate=30/1");
    gst_harness_play(h);
    CHECK(!gst_harness_push_event(h, ev_tracker("0", cfg)),
          "dummy tracker -> tracker-config-update not handled");
    gst_harness_teardown(h);
    g_free(cfg);
}

/* ---- nvdsanalytics: GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE ---- */

static GstBuffer *batch_buffer(void)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 64 * 64 * 4, NULL);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(batch);
    NvDsMeta *m;

    f->pad_index = 0;
    f->source_id = 0;
    f->batch_id = 0;
    f->source_frame_width = 64;
    f->source_frame_height = 64;
    f->pipeline_width = 64;
    f->pipeline_height = 64;
    nvds_add_frame_meta_to_batch(batch, f);
    m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    batch->base_meta.batch_meta = batch;
    batch->base_meta.copy_func = nvds_batch_meta_copy_func;
    batch->base_meta.release_func = nvds_batch_meta_release_func;
    return buf;
}

/* Push one batch; return how many analytics frame user metas came out. */
static int analytics_frame_metas(GstHarness *h)
{
    GstBuffer *out;
    NvDsBatchMeta *bm;
    int n = 0;

    if (gst_harness_push(h, batch_buffer()) != GST_FLOW_OK)
        return -1;
    out = gst_harness_pull(h);
    if (!out)
        return -1;
    bm = gst_buffer_get_nvds_batch_meta(out);
    for (NvDsMetaList *l = bm ? bm->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
        for (NvDsMetaList *u = fm->frame_user_meta_list; u; u = u->next) {
            NvDsUserMeta *um = (NvDsUserMeta *)u->data;
            if (um && um->base_meta.meta_type == NVDS_FRAME_META_NVDSANALYTICS)
                n++;
        }
    }
    gst_buffer_unref(out);
    return n;
}

static void test_analytics_reload(void)
{
    gchar *on =
        write_tmp("analytics_on.txt", "[property]\nenable=1\nconfig-width=64\nconfig-height=64\n");
    gchar *off =
        write_tmp("analytics_off.txt", "[property]\nenable=0\nconfig-width=64\nconfig-height=64\n");
    gchar *prop = NULL;
    GstHarness *h;

    h = gst_harness_new("nvdsanalytics");
    g_object_set(h->element, "config-file", on, NULL);
    gst_harness_set_src_caps_str(h, "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    gst_harness_play(h);
    CHECK(analytics_frame_metas(h) == 1, "enabled config: one analytics frame meta");

    /* Reload to the event's config_file_path. */
    CHECK(gst_harness_push_event(h, ev_analytics(off)),
          "nvdsanalytics handles reload-config (disabled config)");
    g_object_get(h->element, "config-file", &prop, NULL);
    CHECK(g_strcmp0(prop, off) == 0, "config-file follows the reloaded path");
    g_free(prop);
    CHECK(analytics_frame_metas(h) == 0, "disabled config after reload: no analytics meta");
    CHECK(forwarded(h, (GstEventType)GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE),
          "nvdsanalytics forwards reload-config downstream");

    /* A config that cannot be parsed is refused and the running one kept. */
    CHECK(!gst_harness_push_event(h, ev_analytics("/nonexistent/ms381/analytics.txt")),
          "unparsable reload-config -> event not handled");
    g_object_get(h->element, "config-file", &prop, NULL);
    CHECK(g_strcmp0(prop, off) == 0, "config-file unchanged after a failed reload");
    g_free(prop);
    CHECK(analytics_frame_metas(h) == 0, "previous (disabled) config still active");

    CHECK(gst_harness_push_event(h, ev_analytics(on)), "reload back to the enabled config");
    CHECK(analytics_frame_metas(h) == 1, "enabled again after reload");

    /* Empty path: re-read the current config-file (DS reloads its own path). */
    CHECK(g_file_set_contents(on, "[property]\nenable=0\nconfig-width=64\nconfig-height=64\n", -1,
                              NULL),
          "rewrite current config");
    CHECK(gst_harness_push_event(h, ev_analytics("")), "reload-config with empty path");
    CHECK(analytics_frame_metas(h) == 0, "current config-file re-read on reload");
    gst_harness_teardown(h);

    g_unlink(on);
    g_unlink(off);
    g_free(on);
    g_free(off);
}

#ifdef MS_TEST_NVDS_REST
/* ---- nvmultiurisrcbin REST -> custom event on the bin src pad ---- */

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

static gchar *http_post(guint port, const char *path, const char *body)
{
    struct sockaddr_in addr;
    struct timeval tv = {5, 0};
    GString *resp;
    gchar *req;
    char buf[4096];
    ssize_t n;
    int fd;

    for (int attempt = 0; attempt < 50; attempt++) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
            return NULL;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons((guint16)port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0)
            break;
        close(fd);
        fd = -1;
        g_usleep(20000);
    }
    if (fd < 0)
        return NULL;
    req = g_strdup_printf("POST %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n"
                          "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                          "Connection: close\r\n\r\n%s",
                          path, port, strlen(body), body);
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
    return g_string_free(resp, resp->len == 0);
}

static gboolean resp_is(const gchar *resp, int code, const char *needle)
{
    gchar *want = g_strdup_printf("HTTP/1.1 %d", code);
    gboolean ok = resp && g_str_has_prefix(resp, want) && strstr(resp, needle) != NULL;
    g_free(want);
    if (!ok)
        fprintf(stderr, "  response: %s\n", resp ? resp : "(none)");
    return ok;
}

typedef struct {
    GMutex lock;
    GPtrArray *events; /* GstStructure copies of the custom events seen */
    guint buffers;
} Seen;

static GstPadProbeReturn on_sink_data(GstPad *pad, GstPadProbeInfo *info, gpointer ud)
{
    Seen *seen = ud;
    (void)pad;

    g_mutex_lock(&seen->lock);
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER) {
        seen->buffers++;
    }
    else if (info->type & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *e = GST_PAD_PROBE_INFO_EVENT(info);
        guint t = (guint)GST_EVENT_TYPE(e);
        if (t == (guint)GST_NVEVENT_INFER_INTERVAL_UPDATE ||
            t == (guint)GST_NVEVENT_NVTRACKER_CONFIG_UPDATE ||
            t == (guint)GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE) {
            const GstStructure *s = gst_event_get_structure(e);
            GstStructure *c = gst_structure_copy(s);
            gst_structure_set(c, "ms-event-type", G_TYPE_UINT, t, NULL);
            g_ptr_array_add(seen->events, c);
        }
    }
    g_mutex_unlock(&seen->lock);
    return GST_PAD_PROBE_OK;
}

static guint seen_events(Seen *seen)
{
    guint n;
    g_mutex_lock(&seen->lock);
    n = seen->events->len;
    g_mutex_unlock(&seen->lock);
    return n;
}

/* Copy of event #i (free with gst_structure_free) or NULL. */
static GstStructure *seen_event(Seen *seen, guint i)
{
    GstStructure *s = NULL;
    g_mutex_lock(&seen->lock);
    if (i < seen->events->len)
        s = gst_structure_copy(g_ptr_array_index(seen->events, i));
    g_mutex_unlock(&seen->lock);
    return s;
}

static GstElement *rest_pipeline(guint port, const char *props, Seen *seen)
{
    GError *err = NULL;
    gchar *desc = g_strdup_printf("nvmultiurisrcbin name=src ip-address=127.0.0.1 port=%u "
                                  "width=64 height=64 batched-push-timeout=33000 %s ! "
                                  "fakesink name=sink sync=true async=false",
                                  port, props);
    GstElement *pipe = gst_parse_launch(desc, &err);
    GstElement *sink;
    GstPad *pad;

    g_free(desc);
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return NULL;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                      on_sink_data, seen, NULL);
    gst_object_unref(pad);
    gst_object_unref(sink);
    return pipe;
}

/* Bin in READY: the src pad is not active, so the event cannot be pushed. */
static void test_rest_event_not_pushed(void)
{
    Seen seen = {0};
    guint port = free_port();
    GstElement *pipe;
    gchar *r;

    g_mutex_init(&seen.lock);
    seen.events = g_ptr_array_new_with_free_func((GDestroyNotify)gst_structure_free);
    pipe = rest_pipeline(port, "", &seen);
    CHECK(pipe != NULL, "REST pipeline (READY)");
    if (!pipe)
        goto out;
    gst_element_set_state(pipe, GST_STATE_READY);
    r = http_post(port, "/api/v1/analytics/reload-config",
                  "{\"stream\":{\"config_file_path\":\"/opt/a.txt\"}}");
    if (!r) {
        printf("note: REST not reachable on 127.0.0.1:%u; READY case not exercised\n", port);
    }
    else {
        CHECK(resp_is(r, 500, "RELOAD_CONFIG_UPDATE_FAIL"),
              "analytics reload with inactive src pad -> 500 RELOAD_CONFIG_UPDATE_FAIL");
        g_free(r);
        r = http_post(port, "/api/v1/infer/set-interval",
                      "{\"stream\":{\"stream_id\":\"0\",\"interval\":2}}");
        CHECK(resp_is(r, 500, "INFER_INTERVAL_UPDATE_FAIL"),
              "infer set-interval without source 0 -> 500 INFER_INTERVAL_UPDATE_FAIL");
        g_free(r);
        CHECK(seen_events(&seen) == 0, "no event reached the sink");
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
out:
    g_ptr_array_free(seen.events, TRUE);
    g_mutex_clear(&seen.lock);
}

/* Raw y4m clip: typefinds without an encoder; decodes with y4mdec. */
static gchar *write_y4m(guint frames)
{
    gchar *path = g_build_filename(g_tmpdir, "ms381.y4m", NULL);
    FILE *f = fopen(path, "wb");
    guint8 frame[64 * 64 * 3 / 2];

    if (!f) {
        g_free(path);
        return NULL;
    }
    fputs("YUV4MPEG2 W64 H64 F30:1 Ip A1:1 C420jpeg\n", f);
    for (guint i = 0; i < frames; i++) {
        memset(frame, (int)(i & 0xff), sizeof(frame));
        fputs("FRAME\n", f);
        fwrite(frame, 1, sizeof(frame), f);
    }
    fclose(f);
    return path;
}

static void test_rest_pushes_events(void)
{
    Seen seen = {0};
    guint port = free_port();
    GstElement *pipe = NULL;
    gchar *clip, *props, *r;
    GstStructure *s;
    guint32 interval = 0;
    gint64 deadline;

    if (!have_factory("y4mdec") || !have_factory("uridecodebin")) {
        printf("note: no y4mdec/uridecodebin; REST success path not exercised\n");
        return;
    }
    clip = write_y4m(600);
    CHECK(clip != NULL, "write y4m clip");
    if (!clip)
        return;
    g_mutex_init(&seen.lock);
    seen.events = g_ptr_array_new_with_free_func((GDestroyNotify)gst_structure_free);
    props = g_strdup_printf("uri-list=file://%s sensor-id-list=cam0", clip);
    pipe = rest_pipeline(port, props, &seen);
    g_free(props);
    CHECK(pipe != NULL, "REST pipeline with one source");
    if (!pipe)
        goto out;
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (g_get_monotonic_time() < deadline) {
        guint b;
        g_mutex_lock(&seen.lock);
        b = seen.buffers;
        g_mutex_unlock(&seen.lock);
        if (b > 0)
            break;
        g_usleep(10000);
    }
    CHECK(seen.buffers > 0, "source 0 flows to the sink");

    r = http_post(port, "/api/v1/infer/set-interval",
                  "{\"stream\":{\"stream_id\":\"0\",\"interval\":4}}");
    CHECK(resp_is(r, 200, "INFER_INTERVAL_UPDATE_SUCCESS"), "infer set-interval -> 200 SUCCESS");
    g_free(r);
    s = seen_event(&seen, 0);
    CHECK(s != NULL, "infer-interval-update reached the sink");
    if (s) {
        guint t = 0;
        gst_structure_get_uint(s, "ms-event-type", &t);
        CHECK(t == (guint)GST_NVEVENT_INFER_INTERVAL_UPDATE, "event type INFER_INTERVAL_UPDATE");
        CHECK(gst_structure_has_name(s, "nv-infer-interval-update"), "nv-infer-interval-update");
        CHECK(g_strcmp0(gst_structure_get_string(s, "stream_id"), "0") == 0, "event stream_id 0");
        CHECK(gst_structure_get_uint(s, "interval", &interval) && interval == 4,
              "event interval 4");
        gst_structure_free(s);
    }

    r = http_post(port, "/api/v1/infer/set-interval",
                  "{\"stream\":{\"stream_id\":\"5\",\"interval\":4}}");
    CHECK(resp_is(r, 500, "INFER_INTERVAL_UPDATE_FAIL, Unable to find stream id"),
          "infer set-interval unknown stream -> 500");
    g_free(r);
    r = http_post(port, "/api/v1/infer/set-interval",
                  "{\"stream\":{\"stream_id\":\"cam0\",\"interval\":4}}");
    CHECK(resp_is(r, 500, "INFER_INTERVAL_UPDATE_FAIL"), "non-numeric stream id -> 500");
    g_free(r);
    CHECK(seen_events(&seen) == 1, "no event for unknown stream ids");

    r = http_post(port, "/api/v1/nvtracker/config-path",
                  "{\"stream\":{\"stream_id\":\"0\",\"config_path\":\"/opt/ms381/tracker.yml\"}}");
    CHECK(resp_is(r, 200, "NVTRACKER_CONFIG_UPDATE_SUCCESS"), "tracker config-path -> 200");
    g_free(r);
    s = seen_event(&seen, 1);
    CHECK(s != NULL, "tracker-config-update reached the sink");
    if (s) {
        CHECK(gst_structure_has_name(s, "nv-tracker-config-update"), "nv-tracker-config-update");
        CHECK(g_strcmp0(gst_structure_get_string(s, "stream_id"), "0") == 0,
              "tracker event stream_id");
        CHECK(g_strcmp0(gst_structure_get_string(s, "config_path"), "/opt/ms381/tracker.yml") == 0,
              "tracker event config_path");
        gst_structure_free(s);
    }
    r = http_post(port, "/api/v1/nvtracker/config-path",
                  "{\"stream\":{\"stream_id\":\"7\",\"config_path\":\"/opt/ms381/tracker.yml\"}}");
    CHECK(resp_is(r, 500, "NVTRACKER_CONFIG_UPDATE_FAIL, Unable to find stream id"),
          "tracker unknown stream -> 500");
    g_free(r);

    r = http_post(port, "/api/v1/analytics/reload-config",
                  "{\"stream\":{\"config_file_path\":\"/opt/ms381/analytics.txt\"}}");
    CHECK(resp_is(r, 200, "RELOAD_CONFIG_UPDATE_SUCCESS"), "analytics reload-config -> 200");
    g_free(r);
    s = seen_event(&seen, 2);
    CHECK(s != NULL, "analytics reload event reached the sink");
    if (s) {
        CHECK(gst_structure_has_name(s, "nv-analytics-reload_config-update"),
              "nv-analytics-reload_config-update");
        CHECK(g_strcmp0(gst_structure_get_string(s, "config_file_path"),
                        "/opt/ms381/analytics.txt") == 0,
              "analytics event config_file_path");
        gst_structure_free(s);
    }
    CHECK(seen_events(&seen) == 3, "exactly three reload events");

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
out:
    g_unlink(clip);
    g_free(clip);
    g_ptr_array_free(seen.events, TRUE);
    g_mutex_clear(&seen.lock);
}
#endif

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    if (!have_factory("nvinfer") || !have_factory("nvtracker") || !have_factory("nvdsanalytics")) {
        printf("SKIP nvinfer / nvtracker / nvdsanalytics factory missing (GST_PLUGIN_PATH?)\n");
        return 0;
    }
    g_tmpdir = g_dir_make_tmp("ms381-XXXXXX", NULL);
    CHECK(g_tmpdir != NULL, "temp dir");
    if (!g_tmpdir)
        return 1;

    test_event_types();
    test_nvinfer_interval();
    test_nvtracker_config_update();
    test_analytics_reload();
#ifdef MS_TEST_NVDS_REST
    if (have_factory("nvmultiurisrcbin") && have_factory("nvurisrcbin") &&
        have_factory("nvstreammux")) {
        test_rest_event_not_pushed();
        test_rest_pushes_events();
    }
    else {
        printf("note: no nvmultiurisrcbin / nvurisrcbin / nvstreammux; REST wiring skipped\n");
    }
#else
    printf("note: built without jsoncpp; nvmultiurisrcbin REST wiring not exercised\n");
#endif

    {
        gchar *tr = g_build_filename(g_tmpdir, "tracker_update.yml", NULL);
        g_unlink(tr);
        g_free(tr);
        g_rmdir(g_tmpdir);
        g_free(g_tmpdir);
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvds reload events ok\n");
    return 0;
}
