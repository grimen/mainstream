/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * DS 9.1 parity tests for nvmultiurisrcbin, written from the
 * Apache call sites BEFORE implementation:
 *
 *   gst-plugins/gst-nvmultiurisrcbin/gstdsnvmultiurisrcbin.cpp
 *     s_stream_api_impl        add on change "add"|"streaming"; max-batch and
 *                              duplicate-id reasons; remove needs uri AND id
 *     s_get_request_api_impl   stream-info / ds-ready payloads
 *     s_appinstance_api_impl   app/quit -> force-pipeline-eos, QUIT_SUCCESS
 *     s_mux_api_impl / s_dec_api_impl
 *     gst_ds_nvmultiurisrc_bin_handle_message
 *                              source ERROR -> WARNING + source removed;
 *                              "attempt-exceeded" -> source removed
 *   gst-utils/gstnvdscustomhelper/gst-nvmultiurisrcbincreator.cpp
 *     s_get_source_id          round-robin id over [0, max-batch-size),
 *                              sensorID-padID-mapping = digits of sensor id
 *     add_source / remove      "stream-add" / "stream-remove" bus messages
 *   gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c
 *     message structure names and fields
 *
 * Needs nvurisrcbin + nvstreammux (GST_PLUGIN_PATH) and a loopback port;
 * SKIPs otherwise. No decoder / media file is required: sources stay in
 * READY, or fail to open (error path).
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gst/gst.h>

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

/* Returns the full HTTP response (status line + body) or NULL. */
static gchar *http_req(guint port, const char *method, const char *path, const char *body)
{
    int fd;
    struct sockaddr_in addr;
    struct timeval tv = {5, 0};
    gchar *req;
    GString *resp;
    char buf[4096];
    ssize_t n;
    size_t blen = body ? strlen(body) : 0;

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
                          method, path, port, blen, body ? body : "");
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

static gchar *stream_req(guint port, gboolean add, const char *change, const char *id,
                         const char *url)
{
    gchar *body = g_strdup_printf("{\"key\":\"sensor\",\"value\":{\"camera_id\":\"%s\","
                                  "\"camera_name\":\"name_%s\",\"camera_url\":\"%s\","
                                  "\"change\":\"%s\"}}",
                                  id, id, url, change);
    gchar *r = http_req(port, "POST", add ? "/api/v1/stream/add" : "/api/v1/stream/remove", body);
    g_free(body);
    return r;
}

static gboolean has(const gchar *s, const char *needle)
{
    return s && strstr(s, needle) != NULL;
}

static gboolean status_is(const gchar *resp, int code)
{
    gchar *want = g_strdup_printf("HTTP/1.1 %d", code);
    gboolean ok = resp && g_str_has_prefix(resp, want);
    g_free(want);
    return ok;
}

/* Pop element messages named `name` (stream-add / stream-remove / ...).
 * Returns the structure copy of the first match, or NULL on timeout.
 * ERROR messages seen meanwhile are counted in *errors. */
static GstStructure *wait_element(GstBus *bus, const char *name, GstClockTime timeout,
                                  guint *errors, guint *warnings)
{
    gint64 deadline = g_get_monotonic_time() + (gint64)(timeout / GST_USECOND);

    for (;;) {
        gint64 now = g_get_monotonic_time();
        GstMessage *m;

        if (now >= deadline)
            return NULL;
        m = gst_bus_timed_pop_filtered(bus, (deadline - now) * GST_USECOND,
                                       GST_MESSAGE_ELEMENT | GST_MESSAGE_ERROR |
                                           GST_MESSAGE_WARNING);
        if (!m)
            return NULL;
        if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gst_message_parse_error(m, &e, NULL);
            fprintf(stderr, "bus ERROR from %s: %s\n", GST_OBJECT_NAME(GST_MESSAGE_SRC(m)),
                    e ? e->message : "?");
            g_clear_error(&e);
            if (errors)
                (*errors)++;
        }
        else if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_WARNING) {
            if (warnings)
                (*warnings)++;
        }
        else {
            const GstStructure *s = gst_message_get_structure(m);
            if (s && gst_structure_has_name(s, name)) {
                GstStructure *copy = gst_structure_copy(s);
                gst_message_unref(m);
                return copy;
            }
        }
        gst_message_unref(m);
    }
}

static guint count_children(GstElement *bin, const char *factory)
{
    GstIterator *it = gst_bin_iterate_elements(GST_BIN(bin));
    GValue v = G_VALUE_INIT;
    guint n = 0;
    gboolean done = FALSE;

    while (!done) {
        switch (gst_iterator_next(it, &v)) {
            case GST_ITERATOR_OK: {
                GstElementFactory *f = gst_element_get_factory(g_value_get_object(&v));
                if (f &&
                    g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)), factory) == 0)
                    n++;
                g_value_reset(&v);
                break;
            }
            case GST_ITERATOR_RESYNC:
                gst_iterator_resync(it);
                n = 0;
                break;
            default:
                done = TRUE;
                break;
        }
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return n;
}

static GstElement *first_child(GstElement *bin, const char *factory)
{
    GstIterator *it = gst_bin_iterate_elements(GST_BIN(bin));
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

typedef struct {
    GstElement *pipe;
    GstElement *src;
    GstBus *bus;
    guint port;
} Fixture;

static gboolean fixture_up(Fixture *f, const char *props, GstState state)
{
    GError *err = NULL;
    gchar *desc;

    memset(f, 0, sizeof(*f));
    f->port = free_port();
    desc = g_strdup_printf("nvmultiurisrcbin name=src ip-address=127.0.0.1 port=%u width=64 "
                           "height=64 batched-push-timeout=33000 %s ! fakesink sync=false "
                           "async=false",
                           f->port, props);
    f->pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!f->pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    g_object_set(f->pipe, "auto-flush-bus", FALSE, NULL);
    f->src = gst_bin_get_by_name(GST_BIN(f->pipe), "src");
    f->bus = gst_element_get_bus(f->pipe);
    if (gst_element_set_state(f->pipe, state) == GST_STATE_CHANGE_FAILURE)
        return FALSE;
    if (state >= GST_STATE_PAUSED)
        gst_element_get_state(f->pipe, NULL, NULL, 5 * GST_SECOND);
    return TRUE;
}

static void fixture_down(Fixture *f)
{
    if (f->pipe)
        gst_element_set_state(f->pipe, GST_STATE_NULL);
    if (f->bus)
        gst_object_unref(f->bus);
    if (f->src)
        gst_object_unref(f->src);
    if (f->pipe)
        gst_object_unref(f->pipe);
    memset(f, 0, sizeof(*f));
}

static void check_sensor_msg(const GstStructure *s, guint id, const char *sid, const char *sname,
                             const char *uri, const char *what)
{
    guint got = G_MAXUINT;

    CHECK(s != NULL, what);
    if (!s)
        return;
    CHECK(gst_structure_get_uint(s, "source-id", &got) && got == id, what);
    if (got != id)
        fprintf(stderr, "  %s: source-id %u, want %u\n", what, got, id);
    if (sid)
        CHECK(g_strcmp0(gst_structure_get_string(s, "sensor-id"), sid) == 0, what);
    if (sname)
        CHECK(g_strcmp0(gst_structure_get_string(s, "sensor-name"), sname) == 0, what);
    if (uri)
        CHECK(g_strcmp0(gst_structure_get_string(s, "uri"), uri) == 0, what);
}

#define URI_A "file:///nonexistent/ms339/a.mp4"
#define URI_B "file:///nonexistent/ms339/b.mp4"
#define URI_C "file:///nonexistent/ms339/c.mp4"

/* uri-list sources post "stream-add" on NULL->READY and "stream-remove" on
 * teardown (creator add_source / remove_source_info). */
static void test_stream_messages(void)
{
    Fixture f;
    GstStructure *s;

    if (!fixture_up(&f,
                    "port=0 uri-list=" URI_A "," URI_B " sensor-id-list=camA,camB "
                    "sensor-name-list=nameA,nameB",
                    GST_STATE_READY)) {
        CHECK(FALSE, "stream-messages pipeline READY");
        fixture_down(&f);
        return;
    }
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 0, "camA", "nameA", URI_A, "stream-add #0");
    if (s)
        gst_structure_free(s);
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 1, "camB", "nameB", URI_B, "stream-add #1");
    if (s)
        gst_structure_free(s);

    gst_element_set_state(f.pipe, GST_STATE_NULL);
    s = wait_element(f.bus, "stream-remove", 2 * GST_SECOND, NULL, NULL);
    CHECK(s != NULL, "stream-remove on teardown");
    if (s)
        gst_structure_free(s);
    s = wait_element(f.bus, "stream-remove", 2 * GST_SECOND, NULL, NULL);
    CHECK(s != NULL, "second stream-remove on teardown");
    if (s)
        gst_structure_free(s);
    fixture_down(&f);
}

/* sensorID-padID-mapping: the pad/source id is the number inside sensorId. */
static void test_sensor_id_mapping(void)
{
    Fixture f;
    GstStructure *s;

    if (!fixture_up(&f,
                    "port=0 sensorID-padID-mapping=true uri-list=" URI_A "," URI_B
                    " sensor-id-list=cam7,cam3",
                    GST_STATE_READY)) {
        CHECK(FALSE, "mapping pipeline READY");
        fixture_down(&f);
        return;
    }
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 7, "cam7", NULL, URI_A, "mapped id cam7 -> 7");
    if (s)
        gst_structure_free(s);
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 3, "cam3", NULL, URI_B, "mapped id cam3 -> 3");
    if (s)
        gst_structure_free(s);
    fixture_down(&f);
}

/* REST stream add/remove rules and round-robin source ids (READY: REST is up,
 * sources are created but not opened). */
static void test_rest_stream_rules(void)
{
    Fixture f;
    GstStructure *s;
    gchar *r;

    if (!fixture_up(&f, "max-batch-size=3 uri-list=" URI_A "," URI_B " sensor-id-list=camA,camB",
                    GST_STATE_READY)) {
        CHECK(FALSE, "rest pipeline READY");
        fixture_down(&f);
        return;
    }
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    if (s)
        gst_structure_free(s);
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    if (s)
        gst_structure_free(s);

    r = stream_req(f.port, TRUE, "camera_add", "camA", URI_C);
    if (!r) {
        printf("SKIP REST server not reachable on 127.0.0.1:%u\n", f.port);
        fixture_down(&f);
        return;
    }
    CHECK(status_is(r, 500), "duplicate camera id -> 500");
    CHECK(has(r, "STREAM_ADD_FAIL, Duplicate Camera id, unable to add stream"),
          "duplicate camera id reason");
    g_free(r);

    /* "streaming" is an add, like "add" (s_stream_api_impl). */
    r = stream_req(f.port, TRUE, "camera_streaming", "camC", URI_C);
    CHECK(status_is(r, 200) && has(r, "STREAM_ADD_SUCCESS"), "camera_streaming adds");
    g_free(r);
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 2, "camC", "name_camC", URI_C, "REST add id 2");
    if (s)
        gst_structure_free(s);
    CHECK(count_children(f.src, "nvurisrcbin") == 3, "3 inner nvurisrcbin");

    r = stream_req(f.port, TRUE, "camera_add", "camD", URI_C);
    CHECK(status_is(r, 500), "add past max-batch-size -> 500");
    CHECK(has(r, "STREAM_ADD_FAIL, Active sources exceded max-batch-size of nvstreammux"),
          "max-batch-size reason");
    g_free(r);

    r = http_req(f.port, "POST", "/api/v1/stream/add",
                 "{\"key\":\"sensor\",\"value\":{\"camera_id\":\"camX\",\"camera_url\":\"" URI_C
                 "\",\"change\":\"camera_bogus\"}}");
    CHECK(status_is(r, 400) && has(r, "Sensor API change string not supported"),
          "unsupported change string -> 400");
    g_free(r);

    /* Remove needs uri AND camera_id to match (get_source_config). */
    r = stream_req(f.port, FALSE, "camera_remove", "camA", URI_B);
    CHECK(status_is(r, 500), "remove with wrong url -> 500");
    CHECK(has(r, "STREAM_REMOVE_FAIL, No record found. Failed to remove source stream"),
          "remove wrong url reason");
    g_free(r);
    CHECK(count_children(f.src, "nvurisrcbin") == 3, "wrong-url remove kept the source");

    r = stream_req(f.port, FALSE, "camera_remove", "camA", URI_A);
    CHECK(status_is(r, 200) && has(r, "STREAM_REMOVE_SUCCESS"), "remove camA");
    g_free(r);
    s = wait_element(f.bus, "stream-remove", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 0, "camA", NULL, URI_A, "stream-remove id 0");
    if (s)
        gst_structure_free(s);
    CHECK(count_children(f.src, "nvurisrcbin") == 2, "2 inner nvurisrcbin after remove");

    /* Round-robin wraps to the freed slot 0 (s_get_source_id). */
    r = stream_req(f.port, TRUE, "camera_add", "camE", URI_A);
    CHECK(status_is(r, 200) && has(r, "STREAM_ADD_SUCCESS"), "add camE");
    g_free(r);
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 0, "camE", NULL, URI_A, "freed id 0 reused");
    if (s)
        gst_structure_free(s);
    fixture_down(&f);
}

/* An RTSP "attempt-exceeded" element message removes that source. */
static void test_attempt_exceeded(void)
{
    Fixture f;
    GstStructure *s;
    GstElement *child;

    if (!fixture_up(&f, "port=0 uri-list=" URI_A " sensor-id-list=camA", GST_STATE_READY)) {
        CHECK(FALSE, "attempt-exceeded pipeline READY");
        fixture_down(&f);
        return;
    }
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    if (s)
        gst_structure_free(s);
    child = first_child(f.src, "nvurisrcbin");
    CHECK(child != NULL, "inner nvurisrcbin");
    if (child) {
        gst_element_post_message(
            child, gst_message_new_element(GST_OBJECT(child),
                                           gst_structure_new("attempt-exceeded", "source-id",
                                                             G_TYPE_UINT, 0u, "attempt_exceeded",
                                                             G_TYPE_BOOLEAN, TRUE, NULL)));
        gst_object_unref(child);
    }
    s = wait_element(f.bus, "stream-remove", 3 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 0, "camA", NULL, URI_A, "attempt-exceeded removes source 0");
    if (s)
        gst_structure_free(s);
    CHECK(count_children(f.src, "nvurisrcbin") == 0, "source gone after attempt-exceeded");
    fixture_down(&f);
}

/* A source that cannot open posts WARNING (not ERROR) and is removed; the
 * pipeline keeps running (handle_message didSourceElemError path). */
static void test_source_error_removed(void)
{
    Fixture f;
    GstStructure *s;
    guint errors = 0, warnings = 0;
    gchar *r;
    GstState st = GST_STATE_NULL;

    if (!have_factory("uridecodebin") || !have_factory("filesrc")) {
        printf("note: no uridecodebin/filesrc; error path not exercised\n");
        return;
    }
    if (!fixture_up(&f, "max-batch-size=2 live-source=true drop-pipeline-eos=true",
                    GST_STATE_PLAYING)) {
        CHECK(FALSE, "error-path pipeline PLAYING");
        fixture_down(&f);
        return;
    }
    r = stream_req(f.port, TRUE, "camera_add", "bad0", "file:///nonexistent/ms339/missing.mp4");
    if (!r) {
        printf("SKIP REST server not reachable on 127.0.0.1:%u\n", f.port);
        fixture_down(&f);
        return;
    }
    CHECK(status_is(r, 200) && has(r, "STREAM_ADD_SUCCESS"), "bad uri add is accepted");
    g_free(r);
    s = wait_element(f.bus, "stream-remove", 10 * GST_SECOND, &errors, &warnings);
    check_sensor_msg(s, 0, "bad0", NULL, NULL, "failing source removed");
    if (s)
        gst_structure_free(s);
    CHECK(errors == 0, "source error reached the app as ERROR");
    CHECK(warnings >= 1, "source error reported as WARNING");
    CHECK(count_children(f.src, "nvurisrcbin") == 0, "failing nvurisrcbin removed");
    gst_element_get_state(f.pipe, &st, NULL, 2 * GST_SECOND);
    CHECK(st == GST_STATE_PLAYING, "pipeline still PLAYING");
    fixture_down(&f);
}

static gint int_prop(GstElement *e, const char *prop)
{
    GValue v = G_VALUE_INIT;
    GParamSpec *ps = e ? g_object_class_find_property(G_OBJECT_GET_CLASS(e), prop) : NULL;
    gint out = G_MININT;

    if (!ps)
        return out;
    g_value_init(&v, ps->value_type);
    g_object_get_property(G_OBJECT(e), prop, &v);
    if (G_VALUE_HOLDS_ENUM(&v))
        out = g_value_get_enum(&v);
    else if (G_VALUE_HOLDS_INT(&v))
        out = g_value_get_int(&v);
    else if (G_VALUE_HOLDS_UINT(&v))
        out = (gint)g_value_get_uint(&v);
    else if (G_VALUE_HOLDS_UINT64(&v))
        out = (gint)g_value_get_uint64(&v);
    else if (G_VALUE_HOLDS_BOOLEAN(&v))
        out = g_value_get_boolean(&v);
    g_value_unset(&v);
    return out;
}

#ifdef MS_TEST_NVDS_REST
/* Routes served when nvmultiurisrcbin runs on nvds_rest_server. */
static void test_nvds_rest_routes(void)
{
    Fixture f;
    GstStructure *s;
    gchar *r;
    GstElement *mux;

    if (!fixture_up(&f,
                    "uri-list=" URI_A "," URI_B " sensor-id-list=camA,camB "
                    "sensor-name-list=nameA,nameB",
                    GST_STATE_READY)) {
        CHECK(FALSE, "routes pipeline READY");
        fixture_down(&f);
        return;
    }
    r = http_req(f.port, "GET", "/api/v1/stream/get-stream-info", NULL);
    if (!r) {
        printf("SKIP REST server not reachable on 127.0.0.1:%u\n", f.port);
        fixture_down(&f);
        return;
    }
    CHECK(status_is(r, 200) && has(r, "GET_LIVE_STREAM_INFO_SUCCESS"), "get-stream-info 200");
    CHECK(has(r, "\"stream-count\"") && has(r, "camA") && has(r, "camB") && has(r, "nameB"),
          "get-stream-info lists both sources");
    g_free(r);

    r = http_req(f.port, "GET", "/api/v1/health/get-dsready-state", NULL);
    CHECK(status_is(r, 200) && has(r, "\"ds-ready\"") && has(r, "NO"), "ds-ready NO at READY");
    g_free(r);
    r = http_req(f.port, "GET", "/api/v1/live", NULL);
    CHECK(status_is(r, 200) && has(r, "\"ds-liveness\"") && has(r, "NO"), "ds-liveness NO");
    g_free(r);

    r = http_req(f.port, "POST", "/api/v1/mux/batched-push-timeout",
                 "{\"stream\":{\"batched_push_timeout\":40000}}");
    CHECK(status_is(r, 200) && has(r, "BATCHED_PUSH_TIMEOUT_UPDATE_SUCCESS"), "mux bpt update");
    g_free(r);
    mux = first_child(f.src, "nvstreammux");
    CHECK(mux != NULL, "inner nvstreammux");
    if (mux) {
        gint bpt = 0;
        g_object_get(mux, "batched-push-timeout", &bpt, NULL);
        CHECK(bpt == 40000, "mux batched-push-timeout applied");
        gst_object_unref(mux);
    }

    r = http_req(f.port, "POST", "/api/v1/dec/drop-frame-interval",
                 "{\"stream\":{\"stream_id\":\"1\",\"drop_frame_interval\":2}}");
    CHECK(status_is(r, 200) && has(r, "DROP_FRAME_INTERVAL_UPDATE_SUCCESS"), "dec update id 1");
    g_free(r);
    r = http_req(f.port, "POST", "/api/v1/dec/drop-frame-interval",
                 "{\"stream\":{\"stream_id\":\"9\",\"drop_frame_interval\":2}}");
    CHECK(status_is(r, 500) && has(r, "DROP_FRAME_INTERVAL_UPDATE_FAIL"), "dec unknown stream");
    g_free(r);

    r = http_req(f.port, "POST", "/api/v1/app/quit", "{\"stream\":{\"app_quit\":true}}");
    CHECK(status_is(r, 200) && has(r, "QUIT_SUCCESS"), "app/quit QUIT_SUCCESS");
    g_free(r);
    s = wait_element(f.bus, "force-pipeline-eos", 2 * GST_SECOND, NULL, NULL);
    CHECK(s != NULL, "force-pipeline-eos message");
    if (s) {
        gboolean eos = FALSE;
        CHECK(gst_structure_get_boolean(s, "force_eos", &eos) && eos, "force_eos TRUE");
        gst_structure_free(s);
    }

    gst_element_set_state(f.pipe, GST_STATE_PLAYING);
    gst_element_get_state(f.pipe, NULL, NULL, 5 * GST_SECOND);
    fixture_down(&f);
}

static void check_reply(guint port, const char *method, const char *path, const char *body,
                        int code, const char *needle, const char *what)
{
    gchar *r = http_req(port, method, path, body);

    CHECK(status_is(r, code) && has(r, needle), what);
    if (!(status_is(r, code) && has(r, needle)))
        fprintf(stderr, "  %s %s -> %.300s\n", method, path, r ? r : "(no reply)");
    g_free(r);
}

/* The remaining DS REST routes served by nvmultiurisrcbin (DS 9.1 REST API
 * docs + s_get_request_api_impl, s_dec_api_impl, s_conv_api_impl,
 * s_mux_api_impl, s_infer_api_impl, s_nvtracker_api_impl,
 * s_analytics_api_impl, s_appinstance_api_impl). Sources stay in READY. */
static void test_nvds_rest_property_routes(void)
{
    Fixture f;
    GstElement *mux, *uribin;
    gint bpt_before;

    if (!fixture_up(&f,
                    "drop-pipeline-eos=true uri-list=" URI_A " sensor-id-list=camA "
                    "sensor-name-list=nameA",
                    GST_STATE_READY)) {
        CHECK(FALSE, "property-routes pipeline READY");
        fixture_down(&f);
        return;
    }
    {
        gchar *probe = http_req(f.port, "GET", "/api/v1/live", NULL);
        if (!probe) {
            printf("SKIP REST server not reachable on 127.0.0.1:%u\n", f.port);
            fixture_down(&f);
            return;
        }
        g_free(probe);
    }
    mux = first_child(f.src, "nvstreammux");
    uribin = first_child(f.src, "nvurisrcbin");

    /* Health routes: not up while the pipeline is only READY. */
    check_reply(f.port, "GET", "/api/v1/startup", NULL, 200, "\"ds-startup\"", "startup route");
    check_reply(f.port, "GET", "/api/v1/startup", NULL, 200, "NO", "ds-startup NO at READY");
    check_reply(f.port, "GET", "/api/v1/ready", NULL, 200, "\"ds-ready\"", "ready route");
    check_reply(f.port, "GET", "/api/v1/metrics", NULL, 200, "\"metrics-info\"", "metrics route");
    check_reply(f.port, "GET", "/api/v1/metadata", NULL, 501, "", "metadata not served");

    /* Decoder routes: stream_id is the source id. */
    check_reply(f.port, "POST", "/api/v1/dec/skip-frames",
                "{\"stream\":{\"stream_id\":\"0\",\"skip_frames\":2}}", 200,
                "SKIP_FRAMES_UPDATE_SUCCESS", "dec skip-frames on source 0");
    CHECK(int_prop(uribin, "dec-skip-frames") == 2, "skip-frames reached the source");
    check_reply(f.port, "POST", "/api/v1/dec/low-latency-mode",
                "{\"stream\":{\"stream_id\":\"0\",\"low_latency_mode\":true}}", 200,
                "LOW_LATENCY_MODE_UPDATE_SUCCESS", "dec low-latency-mode on source 0");
    CHECK(int_prop(uribin, "low-latency-mode") == TRUE, "low-latency-mode reached the source");
    check_reply(f.port, "POST", "/api/v1/dec/skip-frames",
                "{\"stream\":{\"stream_id\":\"5\",\"skip_frames\":1}}", 500,
                "SKIP_FRAMES_UPDATE_FAIL", "dec skip-frames unknown stream");
    check_reply(f.port, "POST", "/api/v1/dec/low-latency-mode",
                "{\"stream\":{\"stream_id\":\"cam\",\"low_latency_mode\":true}}", 500,
                "LOW_LATENCY_MODE_UPDATE_FAIL", "dec low-latency-mode non-numeric stream");

    /* Converter routes. */
    check_reply(f.port, "POST", "/api/v1/conv/srccrop",
                "{\"stream\":{\"stream_id\":\"0\",\"src_crop\":\"0:0:32:32\"}}", 200,
                "SRC_CROP_UPDATE_SUCCESS", "conv srccrop");
    check_reply(f.port, "POST", "/api/v1/conv/destcrop",
                "{\"stream\":{\"stream_id\":\"0\",\"dest_crop\":\"0:0:32:32\"}}", 200,
                "DEST_CROP_UPDATE_SUCCESS", "conv destcrop");
    check_reply(f.port, "POST", "/api/v1/conv/flip-method",
                "{\"stream\":{\"stream_id\":\"0\",\"flip_method\":1}}", 200,
                "FLIP_METHOD_UPDATE_SUCCESS", "conv flip-method");
    check_reply(f.port, "POST", "/api/v1/conv/interpolation-method",
                "{\"stream\":{\"stream_id\":\"0\",\"interpolation_method\":2}}", 200,
                "INTERPOLATION_METHOD_UPDATE_SUCCESS", "conv interpolation-method");
    check_reply(f.port, "POST", "/api/v1/conv/srccrop",
                "{\"stream\":{\"stream_id\":\"4\",\"src_crop\":\"0:0:32:32\"}}", 500,
                "SRC_CROP_UPDATE_FAIL", "conv srccrop unknown stream");
    check_reply(f.port, "POST", "/api/v1/conv/destcrop",
                "{\"stream\":{\"stream_id\":\"4\",\"dest_crop\":\"0:0:32:32\"}}", 500,
                "DEST_CROP_UPDATE_FAIL", "conv destcrop unknown stream");
    check_reply(f.port, "POST", "/api/v1/conv/flip-method",
                "{\"stream\":{\"stream_id\":\"4\",\"flip_method\":1}}", 500,
                "FLIP_METHOD_UPDATE_FAIL", "conv flip-method unknown stream");
    check_reply(f.port, "POST", "/api/v1/conv/interpolation-method",
                "{\"stream\":{\"stream_id\":\"4\",\"interpolation_method\":2}}", 500,
                "INTERPOLATION_METHOD_UPDATE_FAIL", "conv interpolation-method unknown stream");

    /* Mux routes. */
    check_reply(f.port, "POST", "/api/v1/mux/max-latency", "{\"stream\":{\"max_latency\":1234}}",
                200, "MAX_LATENCY_UPDATE_SUCCESS", "mux max-latency");
    CHECK(int_prop(mux, "max-latency") == 1234, "mux max-latency applied");
    /* The new nvstreammux has no batched-push-timeout: DS only answers. */
    bpt_before = int_prop(mux, "batched-push-timeout");
    g_setenv("USE_NEW_NVSTREAMMUX", "yes", TRUE);
    check_reply(f.port, "POST", "/api/v1/mux/batched-push-timeout",
                "{\"stream\":{\"batched_push_timeout\":45000}}", 200,
                "BATCHED_PUSH_TIMEOUT_UPDATE_SUCCESS", "bpt with USE_NEW_NVSTREAMMUX=yes");
    g_unsetenv("USE_NEW_NVSTREAMMUX");
    CHECK(int_prop(mux, "batched-push-timeout") == bpt_before,
          "USE_NEW_NVSTREAMMUX=yes leaves the mux timeout alone");

    /* Reload routes: unknown stream ids are refused before any event. */
    check_reply(f.port, "POST", "/api/v1/infer/set-interval",
                "{\"stream\":{\"stream_id\":\"8\",\"interval\":2}}", 500,
                "INFER_INTERVAL_UPDATE_FAIL", "infer interval unknown stream");
    check_reply(f.port, "POST", "/api/v1/infer/set-interval",
                "{\"stream\":{\"stream_id\":\"x8\",\"interval\":2}}", 500,
                "INFER_INTERVAL_UPDATE_FAIL", "infer interval non-numeric stream");
    check_reply(f.port, "POST", "/api/v1/nvtracker/config-path",
                "{\"stream\":{\"stream_id\":\"8\",\"config_path\":\"/tmp/t.yml\"}}", 500,
                "NVTRACKER_CONFIG_UPDATE_FAIL", "nvtracker config unknown stream");
    /* READY: the bin src pad is flushing, the event cannot go downstream. */
    check_reply(f.port, "POST", "/api/v1/infer/set-interval",
                "{\"stream\":{\"stream_id\":\"0\",\"interval\":2}}", 500,
                "INFER_INTERVAL_UPDATE_FAIL", "infer interval not pushed at READY");
    check_reply(f.port, "POST", "/api/v1/analytics/reload-config",
                "{\"stream\":{\"config_file_path\":\"/tmp/a.txt\"}}", 500,
                "RELOAD_CONFIG_UPDATE_FAIL", "analytics reload not pushed at READY");

    /* app/quit without app_quit: DS still re-enables pipeline EOS on the mux
     * (s_force_eos_handle) but posts no force-pipeline-eos. */
    check_reply(f.port, "POST", "/api/v1/app/quit", "{\"stream\":{\"app_quit\":false}}", 200,
                "QUIT_SUCCESS", "app/quit app_quit=false");
    CHECK(int_prop(mux, "drop-pipeline-eos") == FALSE, "app/quit re-enables pipeline EOS");
    {
        GstStructure *s = wait_element(f.bus, "force-pipeline-eos", 300 * GST_MSECOND, NULL, NULL);
        CHECK(s == NULL, "no force-pipeline-eos without app_quit");
        if (s)
            gst_structure_free(s);
    }

    if (mux)
        gst_object_unref(mux);
    if (uribin)
        gst_object_unref(uribin);
    fixture_down(&f);
}
#endif

/* gst_ds_nvmultiurisrc_bin_handle_message, other branches: a WARNING from a
 * source's "src" element puts rtsp-reconnect-interval back to
 * init-rtsp-reconnect-interval; ERRORs that are not source-open failures
 * (or that do not come from a source) stay ERRORs and remove nothing;
 * "attempt-exceeded" with attempt_exceeded=FALSE removes nothing; an
 * "source" element's "GStreamer error:" is a source failure. */
static void test_message_branches(void)
{
    Fixture f;
    GstElement *uribin, *mux, *fake_src, *fake_source;
    GstStructure *s;
    guint errors = 0, warnings = 0;
    GError *err;

    if (!fixture_up(&f,
                    "port=0 init-rtsp-reconnect-interval=3 rtsp-reconnect-interval=30 "
                    "uri-list=" URI_A " sensor-id-list=camA",
                    GST_STATE_READY)) {
        CHECK(FALSE, "message pipeline READY");
        fixture_down(&f);
        return;
    }
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    if (s)
        gst_structure_free(s);
    uribin = first_child(f.src, "nvurisrcbin");
    mux = first_child(f.src, "nvstreammux");
    CHECK(uribin != NULL && mux != NULL, "inner nvurisrcbin + nvstreammux");
    if (!uribin || !mux)
        goto out;
    /* Stand-ins for the source elements nvurisrcbin creates on open. */
    fake_src = gst_element_factory_make("fakesrc", "src");
    fake_source = gst_element_factory_make("fakesrc", "source");
    gst_bin_add_many(GST_BIN(uribin), fake_src, fake_source, NULL);
    CHECK(int_prop(uribin, "rtsp-reconnect-interval") == 30, "rtsp-reconnect-interval 30");

    err = g_error_new_literal(GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_READ, "connection lost");
    gst_element_post_message(fake_src, gst_message_new_warning(GST_OBJECT(fake_src), err, NULL));
    g_error_free(err);
    s = wait_element(f.bus, "none", 500 * GST_MSECOND, &errors, &warnings);
    CHECK(s == NULL && warnings == 1 && errors == 0, "source WARNING passes through");
    CHECK(int_prop(uribin, "rtsp-reconnect-interval") == 3,
          "source WARNING resets rtsp-reconnect-interval to init-rtsp-reconnect-interval");

    /* A WARNING from a non-source element leaves the sources alone. */
    errors = warnings = 0;
    g_object_set(uribin, "rtsp-reconnect-interval", 30u, NULL);
    err = g_error_new_literal(GST_CORE_ERROR, GST_CORE_ERROR_FAILED, "mux warning");
    gst_element_post_message(mux, gst_message_new_warning(GST_OBJECT(mux), err, NULL));
    g_error_free(err);
    s = wait_element(f.bus, "none", 500 * GST_MSECOND, &errors, &warnings);
    CHECK(warnings == 1 && int_prop(uribin, "rtsp-reconnect-interval") == 30,
          "mux WARNING passes through, source untouched");

    errors = warnings = 0;
    err = g_error_new_literal(GST_STREAM_ERROR, GST_STREAM_ERROR_DECODE, "decoder failed");
    gst_element_post_message(fake_src, gst_message_new_error(GST_OBJECT(fake_src), err, NULL));
    g_error_free(err);
    err = g_error_new_literal(GST_CORE_ERROR, GST_CORE_ERROR_FAILED, "mux failed");
    gst_element_post_message(mux, gst_message_new_error(GST_OBJECT(mux), err, NULL));
    g_error_free(err);
    gst_element_post_message(
        uribin, gst_message_new_element(GST_OBJECT(uribin),
                                        gst_structure_new("attempt-exceeded", "source-id",
                                                          G_TYPE_UINT, 0u, "attempt_exceeded",
                                                          G_TYPE_BOOLEAN, FALSE, NULL)));
    s = wait_element(f.bus, "stream-remove", 700 * GST_MSECOND, &errors, &warnings);
    CHECK(s == NULL, "non-source errors / attempt_exceeded=FALSE remove nothing");
    if (s)
        gst_structure_free(s);
    CHECK(errors == 2 && warnings == 0, "non-source errors stay ERROR");
    CHECK(count_children(f.src, "nvurisrcbin") == 1, "source kept");

    errors = warnings = 0;
    err = g_error_new_literal(GST_CORE_ERROR, GST_CORE_ERROR_STATE_CHANGE,
                              "GStreamer error: state change failed");
    gst_element_post_message(fake_source,
                             gst_message_new_error(GST_OBJECT(fake_source), err, NULL));
    g_error_free(err);
    s = wait_element(f.bus, "stream-remove", 3 * GST_SECOND, &errors, &warnings);
    check_sensor_msg(s, 0, "camA", NULL, URI_A, "source element failure removes the source");
    if (s)
        gst_structure_free(s);
    CHECK(errors == 0 && warnings == 1, "source element failure reported as WARNING");
out:
    if (uribin)
        gst_object_unref(uribin);
    if (mux)
        gst_object_unref(mux);
    fixture_down(&f);
}

/* REST add failures besides duplicates / max-batch-size: an add without a
 * camera_url (a bad request), and with sensorID-padID-mapping a sensor id
 * whose number is already a source id, are refused with STREAM_ADD_FAIL. */
static void test_rest_add_failures(void)
{
    Fixture f;
    gchar *r;

    if (!fixture_up(&f, "sensorID-padID-mapping=true uri-list=" URI_A " sensor-id-list=cam4",
                    GST_STATE_READY)) {
        CHECK(FALSE, "add-failures pipeline READY");
        fixture_down(&f);
        return;
    }
    r = stream_req(f.port, TRUE, "camera_add", "other4", URI_B);
    if (!r) {
        printf("SKIP REST server not reachable on 127.0.0.1:%u\n", f.port);
        fixture_down(&f);
        return;
    }
    CHECK(status_is(r, 500) && has(r, "STREAM_ADD_FAIL"), "mapped id 4 already in use -> 500");
    g_free(r);
    r = stream_req(f.port, TRUE, "camera_add", "cam6", "");
    CHECK(status_is(r, 400) && has(r, "STREAM_ADD_FAIL"), "add without camera_url -> 400");
    g_free(r);
    CHECK(count_children(f.src, "nvurisrcbin") == 1, "failed adds created no source");
    r = stream_req(f.port, TRUE, "camera_add", "cam6", URI_B);
    CHECK(status_is(r, 200) && has(r, "STREAM_ADD_SUCCESS"), "mapped id 6 added");
    g_free(r);
    fixture_down(&f);
}

/* s_get_source_id: ids go round robin over [0, max-batch-size) and skip
 * ids still in use. With 0 and 1 taken and 1 then freed, the next adds get
 * 2 (continuing after the last id), then 1 (0 is still in use). */
static void test_round_robin_skips_busy_ids(void)
{
    Fixture f;
    GstStructure *s;
    gchar *r;

    if (!fixture_up(&f, "max-batch-size=3 uri-list=" URI_A "," URI_B " sensor-id-list=camA,camB",
                    GST_STATE_READY)) {
        CHECK(FALSE, "round-robin pipeline READY");
        fixture_down(&f);
        return;
    }
    r = stream_req(f.port, FALSE, "camera_remove", "camB", URI_B);
    if (!r) {
        printf("SKIP REST server not reachable on 127.0.0.1:%u\n", f.port);
        fixture_down(&f);
        return;
    }
    CHECK(status_is(r, 200), "remove camB (source 1)");
    g_free(r);
    while ((s = wait_element(f.bus, "stream-add", 200 * GST_MSECOND, NULL, NULL)))
        gst_structure_free(s);
    r = stream_req(f.port, TRUE, "camera_add", "camC", URI_C);
    g_free(r);
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 2, "camC", NULL, NULL, "next id after the last one: 2");
    if (s)
        gst_structure_free(s);
    r = stream_req(f.port, TRUE, "camera_add", "camD", URI_B);
    g_free(r);
    s = wait_element(f.bus, "stream-add", 2 * GST_SECOND, NULL, NULL);
    check_sensor_msg(s, 1, "camD", NULL, NULL, "wraps, skips busy 0, takes free 1");
    if (s)
        gst_structure_free(s);
    fixture_down(&f);
}

/* A REST port that is already taken does not stop the element: it still
 * reaches READY and creates its uri-list sources. */
static void test_rest_port_busy(void)
{
    struct sockaddr_in addr;
    socklen_t alen = sizeof(addr);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    GError *err = NULL;
    GstElement *pipe, *src;
    gchar *desc;
    guint port = 0;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 1) != 0 ||
        getsockname(fd, (struct sockaddr *)&addr, &alen) != 0) {
        if (fd >= 0)
            close(fd);
        printf("note: cannot hold a loopback port; busy-port case skipped\n");
        return;
    }
    port = ntohs(addr.sin_port);
    desc = g_strdup_printf("nvmultiurisrcbin name=src ip-address=127.0.0.1 port=%u uri-list=" URI_A
                           " ! fakesink async=false",
                           port);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "busy-port pipeline parse");
    if (pipe) {
        CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
              "busy REST port: element still READY");
        src = gst_bin_get_by_name(GST_BIN(pipe), "src");
        CHECK(src && count_children(src, "nvurisrcbin") == 1, "busy REST port: source created");
        if (src)
            gst_object_unref(src);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(pipe);
    }
    g_clear_error(&err);
    close(fd);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    if (!have_factory("nvmultiurisrcbin")) {
        printf("SKIP nvmultiurisrcbin factory missing (GST_PLUGIN_PATH?)\n");
        return 0;
    }
    if (!have_factory("nvurisrcbin") || !have_factory("nvstreammux")) {
        printf("SKIP no nvurisrcbin / nvstreammux\n");
        return 0;
    }
    test_stream_messages();
    test_sensor_id_mapping();
    test_rest_stream_rules();
    test_attempt_exceeded();
    test_source_error_removed();
    test_message_branches();
    test_rest_add_failures();
    test_rest_port_busy();
    test_round_robin_skips_busy_ids();
#ifdef MS_TEST_NVDS_REST
    test_nvds_rest_routes();
    test_nvds_rest_property_routes();
#else
    printf("note: built without jsoncpp; nvds_rest_server routes not exercised\n");
#endif
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultiurisrcbin parity ok\n");
    return 0;
}
