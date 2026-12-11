/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdslogger.
 *
 * Sources: the public Gst-nvdslogger guide (a pass-through element that logs
 * FPS without modifying buffers; properties fps-measurement-interval-sec,
 * an unsigned integer in 0..4294967295, and show-fps, a boolean that turns
 * the FPS prints on or off), the Apache call sites in src/apps
 * (deepstream-server sets fps-measurement-interval-sec=1 and show-fps=1;
 * the pose-classification app sets the interval to 1), and the GStreamer
 * rules for a filter element: buffers, metadata, serialized events and
 * upstream events pass through, and a caps query result is a subset of the
 * query filter.
 *
 * The element is loaded from its plugin module (argv[1]) so that the factory
 * name and plugin registration are part of what is checked.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define FRAME_DUR (GST_SECOND / 30)
#define CAPS_RGBA "video/x-raw,format=RGBA,width=8,height=4,framerate=30/1"

/* ---- print capture: nvdslogger writes its FPS lines to the console ---- */

typedef struct {
    GMutex lock;
    GPtrArray *lines; /* gchar* */
    GArray *times_us; /* gint64 monotonic time of each print */
} PrintLog;

static PrintLog g_prints;

static void capture_print(const gchar *text)
{
    g_mutex_lock(&g_prints.lock);
    if (g_prints.lines) {
        gint64 now = g_get_monotonic_time();
        g_ptr_array_add(g_prints.lines, g_strdup(text));
        g_array_append_val(g_prints.times_us, now);
    }
    g_mutex_unlock(&g_prints.lock);
    fputs(text, stdout);
}

static void log_reset(void)
{
    g_mutex_lock(&g_prints.lock);
    if (g_prints.lines)
        g_ptr_array_unref(g_prints.lines);
    if (g_prints.times_us)
        g_array_unref(g_prints.times_us);
    g_prints.lines = g_ptr_array_new_with_free_func(g_free);
    g_prints.times_us = g_array_new(FALSE, FALSE, sizeof(gint64));
    g_mutex_unlock(&g_prints.lock);
}

/* An FPS report is a line that names fps and carries a number after it. */
static gboolean parse_fps_line(const gchar *line, gdouble *fps)
{
    gchar *lower = g_ascii_strdown(line, -1);
    const gchar *p = strstr(lower, "fps");
    gboolean ok = FALSE;
    if (p) {
        p += 3;
        while (*p && !g_ascii_isdigit(*p))
            p++;
        if (*p) {
            *fps = g_ascii_strtod(p, NULL);
            ok = TRUE;
        }
    }
    g_free(lower);
    return ok;
}

/* ---- pipeline helpers ---- */

typedef struct {
    GstElement *pipe, *src, *logger, *sink;
} Pipe;

static gboolean pipe_open(Pipe *p, const gchar *logger_props, const gchar *caps)
{
    GError *err = NULL;
    gchar *desc = g_strdup_printf("appsrc name=s format=time is-live=false block=true caps=%s ! "
                                  "nvdslogger name=l %s ! "
                                  "appsink name=out sync=false drop=false emit-signals=false",
                                  caps, logger_props ? logger_props : "");
    memset(p, 0, sizeof(*p));
    p->pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(p->pipe != NULL && err == NULL, "parse appsrc ! nvdslogger ! appsink");
    if (err) {
        fprintf(stderr, "  parse: %s\n", err->message);
        g_clear_error(&err);
    }
    if (!p->pipe)
        return FALSE;
    p->src = gst_bin_get_by_name(GST_BIN(p->pipe), "s");
    p->logger = gst_bin_get_by_name(GST_BIN(p->pipe), "l");
    p->sink = gst_bin_get_by_name(GST_BIN(p->pipe), "out");
    CHECK(gst_element_set_state(p->pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "pipeline PLAYING");
    return TRUE;
}

static void pipe_close(Pipe *p)
{
    if (!p->pipe)
        return;
    gst_element_set_state(p->pipe, GST_STATE_NULL);
    gst_clear_object(&p->src);
    gst_clear_object(&p->logger);
    gst_clear_object(&p->sink);
    gst_clear_object(&p->pipe);
}

static GstBuffer *make_buf(guint index)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 8 * 4 * 4, NULL);
    GstMapInfo map;
    guint i;
    gst_buffer_map(buf, &map, GST_MAP_WRITE);
    for (i = 0; i < map.size; i++)
        map.data[i] = (guint8)(index * 31 + i);
    gst_buffer_unmap(buf, &map);
    GST_BUFFER_PTS(buf) = index * FRAME_DUR;
    GST_BUFFER_DTS(buf) = index * FRAME_DUR;
    GST_BUFFER_DURATION(buf) = FRAME_DUR;
    GST_BUFFER_OFFSET(buf) = index;
    return buf;
}

/* Pull until EOS; returns the number of samples. */
static guint drain(GstElement *sink)
{
    guint n = 0;
    GstSample *s;
    while ((s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND)) != NULL) {
        n++;
        gst_sample_unref(s);
    }
    return n;
}

/* ---- tests ---- */

static void test_factory_and_pads(void)
{
    GstElementFactory *f = gst_element_factory_find("nvdslogger");
    GstElement *e;
    GstPad *sink, *src;
    CHECK(f != NULL, "plugin module registers factory nvdslogger");
    if (!f)
        return;
    CHECK(gst_element_factory_get_num_pad_templates(f) == 2, "one sink and one src template");
    gst_object_unref(f);
    e = gst_element_factory_make("nvdslogger", NULL);
    CHECK(e != NULL, "make nvdslogger");
    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    CHECK(sink != NULL && GST_PAD_DIRECTION(sink) == GST_PAD_SINK, "always sink pad");
    CHECK(src != NULL && GST_PAD_DIRECTION(src) == GST_PAD_SRC, "always src pad");
    gst_clear_object(&sink);
    gst_clear_object(&src);
    gst_object_unref(e);
}

static void test_properties(void)
{
    GstElement *e = gst_element_factory_make("nvdslogger", NULL);
    GParamSpec *ps;
    guint interval = 0;
    gboolean show = FALSE;
    if (!e)
        return;

    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "fps-measurement-interval-sec");
    CHECK(ps != NULL && G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_UINT,
          "fps-measurement-interval-sec is an unsigned integer");
    if (ps && G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_UINT) {
        GParamSpecUInt *u = G_PARAM_SPEC_UINT(ps);
        CHECK((ps->flags & G_PARAM_READWRITE) == G_PARAM_READWRITE, "interval is read/write");
        /* Documented range: 0 .. 4294967295. */
        CHECK(u->minimum == 0, "interval range starts at 0");
        CHECK(u->maximum == G_MAXUINT, "interval range ends at 4294967295");
    }
    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "show-fps");
    CHECK(ps != NULL && G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_BOOLEAN, "show-fps is a boolean");
    CHECK(ps != NULL && (ps->flags & G_PARAM_READWRITE) == G_PARAM_READWRITE,
          "show-fps is read/write");

    /* Values used by the Apache call sites, plus the documented range ends. */
    g_object_set(e, "fps-measurement-interval-sec", 1u, "show-fps", TRUE, NULL);
    g_object_get(e, "fps-measurement-interval-sec", &interval, "show-fps", &show, NULL);
    CHECK(interval == 1 && show, "interval=1 show-fps=1 read back");
    g_object_set(e, "fps-measurement-interval-sec", 0u, NULL);
    g_object_get(e, "fps-measurement-interval-sec", &interval, NULL);
    CHECK(interval == 0, "interval=0 (documented minimum) read back");
    g_object_set(e, "fps-measurement-interval-sec", G_MAXUINT, "show-fps", FALSE, NULL);
    g_object_get(e, "fps-measurement-interval-sec", &interval, "show-fps", &show, NULL);
    CHECK(interval == G_MAXUINT && !show, "interval=max show-fps=0 read back");
    gst_object_unref(e);
}

static guint g_warnings;
static GString *g_warning_text;

static void count_warning(const gchar *domain, GLogLevelFlags level, const gchar *msg,
                          gpointer data)
{
    (void)domain;
    (void)level;
    (void)data;
    g_warnings++;
    g_string_assign(g_warning_text, msg);
}

/* GObject rule: an unknown property id is reported with a warning and changes nothing. */
static void test_invalid_property_id(void)
{
    GstElement *e = gst_element_factory_make("nvdslogger", NULL);
    if (!e)
        return;
    GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "show-fps");
    GObjectClass *owner = g_type_class_peek(ps->owner_type);
    GValue v = G_VALUE_INIT;
    /* G_OBJECT_WARN_INVALID_PROPERTY_ID logs in the element's (default) domain. */
    guint handler = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_warning, NULL);
    g_warning_text = g_string_new(NULL);
    g_value_init(&v, G_TYPE_BOOLEAN);
    g_value_set_boolean(&v, TRUE);
    g_warnings = 0;
    owner->set_property(G_OBJECT(e), 77, &v, ps);
    CHECK(g_warnings == 1 && strstr(g_warning_text->str, "invalid"),
          "set_property with an unknown id warns");
    gboolean show = TRUE;
    g_object_get(e, "show-fps", &show, NULL);
    CHECK(!show, "unknown id leaves show-fps unchanged");
    g_warnings = 0;
    owner->get_property(G_OBJECT(e), 77, &v, ps);
    CHECK(g_warnings == 1 && strstr(g_warning_text->str, "invalid"),
          "get_property with an unknown id warns");
    CHECK(g_value_get_boolean(&v), "unknown id leaves the value untouched");
    g_value_unset(&v);
    g_log_remove_handler(NULL, handler);
    g_string_free(g_warning_text, TRUE);
    gst_object_unref(e);
}

/* Buffers leave unmodified: same bytes, timestamps, offset and attached meta. */
static void test_buffers_pass_unchanged(void)
{
    GstCaps *ts_caps = gst_caps_from_string("timestamp/x-test");
    Pipe p;
    guint i, n = 0;
    GstSample *s;
    if (!pipe_open(&p, "show-fps=true fps-measurement-interval-sec=1", CAPS_RGBA)) {
        gst_caps_unref(ts_caps);
        return;
    }
    for (i = 0; i < 6; i++) {
        GstBuffer *b = make_buf(i);
        gst_buffer_add_reference_timestamp_meta(b, ts_caps, 1000 + i, GST_CLOCK_TIME_NONE);
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), b) == GST_FLOW_OK, "push buffer");
    }
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    while ((s = gst_app_sink_try_pull_sample(GST_APP_SINK(p.sink), 5 * GST_SECOND)) != NULL) {
        GstBuffer *got = gst_sample_get_buffer(s);
        GstBuffer *want = make_buf(n);
        GstMapInfo gm, wm;
        GstReferenceTimestampMeta *meta;
        GstCaps *caps = gst_sample_get_caps(s);
        GstCaps *in_caps = gst_caps_from_string(CAPS_RGBA);
        CHECK(caps && gst_caps_is_equal(caps, in_caps), "output caps equal input caps");
        gst_caps_unref(in_caps);
        CHECK(GST_BUFFER_PTS(got) == GST_BUFFER_PTS(want), "PTS unchanged");
        CHECK(GST_BUFFER_DTS(got) == GST_BUFFER_DTS(want), "DTS unchanged");
        CHECK(GST_BUFFER_DURATION(got) == GST_BUFFER_DURATION(want), "duration unchanged");
        CHECK(GST_BUFFER_OFFSET(got) == GST_BUFFER_OFFSET(want), "offset unchanged");
        gst_buffer_map(got, &gm, GST_MAP_READ);
        gst_buffer_map(want, &wm, GST_MAP_READ);
        CHECK(gm.size == wm.size && memcmp(gm.data, wm.data, gm.size) == 0, "payload unchanged");
        gst_buffer_unmap(want, &wm);
        gst_buffer_unmap(got, &gm);
        meta = gst_buffer_get_reference_timestamp_meta(got, ts_caps);
        CHECK(meta != NULL && meta->timestamp == 1000 + n, "attached buffer meta kept");
        gst_buffer_unref(want);
        gst_sample_unref(s);
        n++;
    }
    CHECK(n == 6, "every buffer reaches the sink, in order");
    pipe_close(&p);
    gst_caps_unref(ts_caps);
}

/* Any caps pass: the element is format-agnostic. */
static void test_any_caps(void)
{
    Pipe p;
    guint i;
    if (!pipe_open(&p, NULL, "application/x-mainstream-test,stream=(int)3"))
        return;
    for (i = 0; i < 3; i++)
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_buf(i)) == GST_FLOW_OK,
              "push non-video buffer");
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    CHECK(drain(p.sink) == 3, "non-video buffers pass");
    pipe_close(&p);
}

/* A caps query result never exceeds its filter, and reflects downstream. */
static void test_caps_query(void)
{
    GstElement *pipe, *logger;
    GstPad *sink;
    GstCaps *filter, *got, *want;
    GError *err = NULL;

    logger = gst_element_factory_make("nvdslogger", NULL);
    if (!logger)
        return;
    sink = gst_element_get_static_pad(logger, "sink");
    filter = gst_caps_from_string("video/x-raw,format=NV12; audio/x-raw");
    got = gst_pad_query_caps(sink, filter);
    CHECK(got && gst_caps_is_equal(got, filter), "unlinked: query result equals the filter");
    gst_caps_unref(got);
    got = gst_pad_query_caps(sink, NULL);
    CHECK(got && gst_caps_is_any(got), "unlinked: unfiltered query is ANY");
    gst_caps_unref(got);
    gst_caps_unref(filter);
    gst_object_unref(sink);
    gst_object_unref(logger);

    pipe = gst_parse_launch(
        "nvdslogger name=l ! capsfilter caps=video/x-raw,format=RGBA ! fakesink", &err);
    CHECK(pipe != NULL && err == NULL, "parse nvdslogger ! capsfilter ! fakesink");
    g_clear_error(&err);
    if (!pipe)
        return;
    logger = gst_bin_get_by_name(GST_BIN(pipe), "l");
    sink = gst_element_get_static_pad(logger, "sink");
    filter = gst_caps_from_string("video/x-raw");
    want = gst_caps_from_string("video/x-raw,format=RGBA");
    got = gst_pad_query_caps(sink, filter);
    CHECK(got && gst_caps_is_equal(got, want), "linked: downstream restriction seen upstream");
    CHECK(got && gst_caps_is_subset(got, filter), "linked: result is a subset of the filter");
    gst_caps_unref(got);
    gst_caps_unref(want);
    gst_caps_unref(filter);
    filter = gst_caps_from_string("audio/x-raw");
    got = gst_pad_query_caps(sink, filter);
    CHECK(got && gst_caps_is_empty(got), "linked: disjoint filter gives empty caps");
    gst_caps_unref(got);
    gst_caps_unref(filter);
    gst_object_unref(sink);
    gst_object_unref(logger);
    gst_object_unref(pipe);
}

static GstPadProbeReturn record_event(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
    const GstStructure *st = gst_event_get_structure(ev);
    (void)pad;
    if (st && gst_structure_has_name(st, "mainstream-test"))
        g_atomic_int_inc((gint *)user);
    if (GST_EVENT_TYPE(ev) == GST_EVENT_EOS)
        g_atomic_int_add((gint *)user, 100);
    return GST_PAD_PROBE_OK;
}

/* Serialized downstream events, EOS and upstream events cross the element. */
static void test_events_pass(void)
{
    Pipe p;
    GstPad *sinkpad, *srcpad;
    gint down = 0, up = 0;
    if (!pipe_open(&p, "show-fps=false", CAPS_RGBA))
        return;
    sinkpad = gst_element_get_static_pad(p.sink, "sink");
    srcpad = gst_element_get_static_pad(p.src, "src");
    gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, record_event, &down, NULL);
    gst_pad_add_probe(srcpad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, record_event, &up, NULL);

    CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_buf(0)) == GST_FLOW_OK, "push");
    CHECK(gst_element_send_event(p.src,
                                 gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM,
                                                      gst_structure_new_empty("mainstream-test"))),
          "send custom downstream event");
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_buf(1)) == GST_FLOW_OK, "push");
    gst_element_send_event(p.sink,
                           gst_event_new_custom(GST_EVENT_CUSTOM_UPSTREAM,
                                                gst_structure_new_empty("mainstream-test")));
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    CHECK(drain(p.sink) == 2, "buffers around the events pass");
    CHECK(g_atomic_int_get(&down) == 101, "custom downstream event and EOS reach the sink once");
    CHECK(g_atomic_int_get(&up) == 1, "custom upstream event reaches the source once");
    gst_object_unref(sinkpad);
    gst_object_unref(srcpad);
    pipe_close(&p);
}

typedef struct {
    guint pushed;
    gint64 t0_us, t1_us; /* first push, end of stream */
} Run;

/* Push buffers about every 10 ms of wall time for duration_ms, then EOS. */
static Run run_for(const gchar *props, guint duration_ms)
{
    Run r = {0, 0, 0};
    Pipe p;
    guint pulled;
    if (!pipe_open(&p, props, CAPS_RGBA))
        return r;
    log_reset();
    r.t0_us = g_get_monotonic_time();
    while (g_get_monotonic_time() - r.t0_us < (gint64)duration_ms * 1000) {
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_buf(r.pushed)) == GST_FLOW_OK,
              "push timed buffer");
        r.pushed++;
        g_usleep(10000);
    }
    r.t1_us = g_get_monotonic_time();
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    pulled = drain(p.sink);
    CHECK(pulled == r.pushed, "logging does not drop or add buffers");
    pipe_close(&p);
    return r;
}

/* Collect FPS reports and their print times from the captured console output. */
static guint fps_reports(gdouble *fps, gint64 *at_us, guint max)
{
    guint i, n = 0;
    g_mutex_lock(&g_prints.lock);
    for (i = 0; i < g_prints.lines->len; i++) {
        gdouble v;
        if (parse_fps_line(g_ptr_array_index(g_prints.lines, i), &v)) {
            if (n < max) {
                fps[n] = v;
                at_us[n] = g_array_index(g_prints.times_us, gint64, i);
            }
            n++;
        }
    }
    g_mutex_unlock(&g_prints.lock);
    return n;
}

/* show-fps=1 with a 1 s interval (deepstream-server settings): one FPS report
 * per elapsed interval, each no earlier than one interval after the previous,
 * with a value that matches the rate buffers actually flowed at. */
static void test_fps_reports_at_interval(void)
{
    gdouble fps[8];
    gint64 at[8];
    guint n, i;
    gdouble rate;
    Run r = run_for("show-fps=true fps-measurement-interval-sec=1", 2500);
    if (!r.pushed)
        return;
    rate = (gdouble)r.pushed * G_USEC_PER_SEC / (gdouble)(r.t1_us - r.t0_us);
    n = fps_reports(fps, at, G_N_ELEMENTS(fps));
    CHECK(n == 2, "2.5 s of buffers at a 1 s interval give two FPS reports");
    if (n != 2)
        fprintf(stderr, "  got %u FPS reports\n", n);
    for (i = 0; i < n && i < G_N_ELEMENTS(fps); i++) {
        gint64 since = at[i] - (i == 0 ? r.t0_us : at[i - 1]);
        CHECK(since >= G_USEC_PER_SEC, "FPS report comes after a full interval");
        CHECK(fps[i] > 0.5 * rate && fps[i] < 1.5 * rate, "reported FPS matches the buffer rate");
        if (!(fps[i] > 0.5 * rate && fps[i] < 1.5 * rate))
            fprintf(stderr, "  report %u: fps=%.2f, measured rate %.2f\n", i, fps[i], rate);
    }
}

/* show-fps=0 disables the FPS prints. */
static void test_fps_off_prints_nothing(void)
{
    gdouble fps[1];
    gint64 at[1];
    Run r = run_for("show-fps=false fps-measurement-interval-sec=1", 1300);
    if (!r.pushed)
        return;
    CHECK(fps_reports(fps, at, 1) == 0, "show-fps=0: no FPS report");
}

/* Buffers are counted over the configured interval: no report before it ends. */
static void test_fps_waits_for_interval(void)
{
    gdouble fps[1];
    gint64 at[1];
    Run r = run_for("show-fps=true fps-measurement-interval-sec=60", 1300);
    if (!r.pushed)
        return;
    CHECK(fps_reports(fps, at, 1) == 0, "interval=60: no FPS report within 1.3 s");
}

/* The documented minimum interval is accepted in a running pipeline. */
static void test_interval_zero_passes_buffers(void)
{
    Run r = run_for("show-fps=true fps-measurement-interval-sec=0", 100);
    CHECK(r.pushed > 0, "interval=0 pipeline runs");
}

/* GST_PLUGIN_DEFINE also exports gst_plugin_nvdslogger_register() for applications
 * that link the plugin and register it statically. */
static int run_static(const char *path)
{
    void *dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    void (*reg)(void) = dl ? (void (*)(void))dlsym(dl, "gst_plugin_nvdslogger_register") : NULL;
    CHECK(reg != NULL, "gst_plugin_nvdslogger_register exported");
    if (reg) {
        reg();
        GstPlugin *plugin = gst_registry_find_plugin(gst_registry_get(), "nvdslogger");
        CHECK(plugin != NULL && gst_plugin_get_filename(plugin) == NULL,
              "static registration: plugin without a file");
        if (plugin)
            gst_object_unref(plugin);
        GstElement *e = gst_element_factory_make("nvdslogger", NULL);
        CHECK(e != NULL, "static registration provides nvdslogger");
        if (e)
            gst_object_unref(e);
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdslogger --static: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    GstPlugin *plugin;
    GError *err = NULL;

    gst_init(&argc, &argv);
    if (argc == 3 && strcmp(argv[1], "--static") == 0)
        return run_static(argv[2]);
    if (argc < 2) {
        fprintf(stderr, "usage: %s [--static] <gstnvdslogger.so>\n", argv[0]);
        return 2;
    }
    plugin = gst_plugin_load_file(argv[1], &err);
    CHECK(plugin != NULL, "load nvdslogger plugin module");
    if (!plugin) {
        fprintf(stderr, "  %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    gst_object_unref(plugin);
    g_mutex_init(&g_prints.lock);
    g_set_print_handler(capture_print);

    test_factory_and_pads();
    test_properties();
    test_invalid_property_id();
    test_buffers_pass_unchanged();
    test_any_caps();
    test_caps_query();
    test_events_pass();
    test_fps_reports_at_interval();
    test_fps_off_prints_nothing();
    test_fps_waits_for_interval();
    test_interval_zero_passes_buffers();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdslogger: all checks passed\n");
    return 0;
}
