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
 * The same guide documents the properties silent (suppress console output),
 * show-latency (frame-level latency prints when latency tracking is enabled
 * on the pipeline) and latency (microseconds to delay the initial packet),
 * each 0..4294967295 or boolean, and per-stream FPS measured from the
 * NvDsBatchMeta the buffers carry. Latency tracking is the
 * NVDS_ENABLE_LATENCY_MEASUREMENT switch of includes/nvds_latency_meta.h,
 * whose nvds_measure_buffer_latency reports one latency per frame of a batch.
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

#include "gstnvdsmeta.h"
#include "nvds_audio_meta.h"
#include "nvds_latency_meta.h"
#include "nvds_latency_meta_internal.h"
#include "nvdsmeta.h"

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

/* silent, show-latency and latency are documented properties. The guide also
 * spells the interval fps_measurement_interval_sec; GObject treats '_' and '-'
 * alike in property names, so that spelling must work in a launch line. */
static void test_documented_properties(void)
{
    GstElement *e = gst_element_factory_make("nvdslogger", NULL);
    GParamSpec *ps;
    gboolean b = TRUE;
    guint u = 1;
    GError *err = NULL;
    GstElement *pipe;
    if (!e)
        return;
    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "silent");
    CHECK(ps && G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_BOOLEAN &&
              (ps->flags & G_PARAM_READWRITE) == G_PARAM_READWRITE,
          "silent is a read/write boolean");
    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "show-latency");
    CHECK(ps && G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_BOOLEAN &&
              (ps->flags & G_PARAM_READWRITE) == G_PARAM_READWRITE,
          "show-latency is a read/write boolean");
    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "latency");
    CHECK(ps && G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_UINT &&
              (ps->flags & G_PARAM_READWRITE) == G_PARAM_READWRITE,
          "latency is a read/write unsigned integer");
    if (ps && G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_UINT)
        CHECK(G_PARAM_SPEC_UINT(ps)->minimum == 0 && G_PARAM_SPEC_UINT(ps)->maximum == G_MAXUINT,
              "latency range is 0..4294967295");
    if (!ps) {
        gst_object_unref(e);
        return;
    }
    /* The guide's examples: silent=0, latency=0. */
    g_object_get(e, "silent", &b, "latency", &u, NULL);
    CHECK(!b && u == 0, "silent and latency start at 0");
    g_object_set(e, "silent", TRUE, "show-latency", TRUE, "latency", G_MAXUINT, NULL);
    g_object_get(e, "silent", &b, NULL);
    CHECK(b, "silent=1 read back");
    b = FALSE;
    g_object_get(e, "show-latency", &b, "latency", &u, NULL);
    CHECK(b && u == G_MAXUINT, "show-latency=1 latency=max read back");
    gst_object_unref(e);

    pipe = gst_parse_launch("nvdslogger name=l fps_measurement_interval_sec=5 ! fakesink", &err);
    CHECK(pipe && !err, "fps_measurement_interval_sec=5 in a launch line");
    g_clear_error(&err);
    if (pipe) {
        GstElement *l = gst_bin_get_by_name(GST_BIN(pipe), "l");
        g_object_get(l, "fps-measurement-interval-sec", &u, NULL);
        CHECK(u == 5, "underscore spelling sets the interval");
        gst_object_unref(l);
        gst_object_unref(pipe);
    }
}

/* silent suppresses the console output, FPS reports included. */
static void test_silent_prints_nothing(void)
{
    guint printed;
    Run r = run_for("silent=true show-fps=true fps-measurement-interval-sec=1", 1300);
    if (!r.pushed)
        return;
    g_mutex_lock(&g_prints.lock);
    printed = g_prints.lines->len;
    g_mutex_unlock(&g_prints.lock);
    CHECK(printed == 0, "silent=1: nothing printed");
}

/* A batch as nvstreammux leaves it: one frame meta per source in the batch. */
static GstBuffer *make_batch(guint index, const guint *sources, guint n)
{
    GstBuffer *buf = make_buf(index);
    NvDsBatchMeta *batch = nvds_create_batch_meta(n);
    NvDsMeta *meta;
    guint i;
    for (i = 0; i < n; i++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = i;
        frame->source_id = sources[i];
        frame->pad_index = sources[i];
        frame->frame_num = (gint)index;
        nvds_add_frame_meta_to_batch(batch, frame);
    }
    meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                    nvds_batch_meta_release_func);
    meta->meta_type = NVDS_BATCH_GST_META;
    return buf;
}

/* Per-stream FPS: each interval reports every stream of the batches, with the
 * rate of that stream's frames. Stream 0 is in every batch, stream 3 in every
 * second one. */
static void test_per_stream_fps(void)
{
    Pipe p;
    gint64 t0, t1;
    guint pushed = 0, i, reports[2] = {0, 0};
    gdouble sum[2] = {0, 0}, rate;
    if (!pipe_open(&p, "show-fps=true fps-measurement-interval-sec=1", CAPS_RGBA))
        return;
    log_reset();
    t0 = g_get_monotonic_time();
    while (g_get_monotonic_time() - t0 < 2500 * 1000) {
        static const guint both[2] = {0, 3};
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src),
                                      make_batch(pushed, both, pushed % 2 ? 1 : 2)) == GST_FLOW_OK,
              "push batch");
        pushed++;
        g_usleep(10000);
    }
    t1 = g_get_monotonic_time();
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    CHECK(drain(p.sink) == pushed, "batches pass");
    pipe_close(&p);
    rate = (gdouble)pushed * G_USEC_PER_SEC / (gdouble)(t1 - t0);

    g_mutex_lock(&g_prints.lock);
    for (i = 0; i < g_prints.lines->len; i++) {
        const gchar *line = g_ptr_array_index(g_prints.lines, i);
        const gchar *st = strstr(line, "stream");
        gdouble fps;
        guint id;
        if (!st || !parse_fps_line(line, &fps))
            continue;
        while (*st && !g_ascii_isdigit(*st))
            st++;
        id = (guint)g_ascii_strtoull(st, NULL, 10);
        CHECK(id == 0 || id == 3, "only streams present in the batches are reported");
        if (id == 0 || id == 3) {
            reports[id ? 1 : 0]++;
            sum[id ? 1 : 0] += fps;
        }
    }
    g_mutex_unlock(&g_prints.lock);
    CHECK(reports[0] == 2 && reports[1] == 2, "one report per stream per elapsed interval");
    if (reports[0] && reports[1]) {
        gdouble f0 = sum[0] / reports[0], f3 = sum[1] / reports[1];
        CHECK(f0 > 0.6 * rate && f0 < 1.4 * rate, "stream 0 reports the batch rate");
        CHECK(f3 > 0.3 * rate && f3 < 0.7 * rate, "stream 3 reports half the batch rate");
        if (!(f3 > 0.3 * rate && f3 < 0.7 * rate) || !(f0 > 0.6 * rate && f0 < 1.4 * rate))
            fprintf(stderr, "  stream0 %.2f stream3 %.2f batch rate %.2f\n", f0, f3, rate);
    }
    else {
        fprintf(stderr, "  reports: stream0 %u stream3 %u\n", reports[0], reports[1]);
    }
}

/* An audio batch keeps its frames in the same list: they are counted per
 * stream too. A list entry that is not a frame meta is not a stream. */
static void test_audio_and_foreign_entries(void)
{
    Pipe p;
    guint i, pushed = 0, audio = 0, foreign = 0;
    gint64 t0;
    if (!pipe_open(&p, "show-fps=true fps-measurement-interval-sec=1", CAPS_RGBA))
        return;
    log_reset();
    t0 = g_get_monotonic_time();
    while (g_get_monotonic_time() - t0 < 1300 * 1000) {
        GstBuffer *buf = make_buf(pushed);
        NvDsBatchMeta *batch = nvds_create_audio_batch_meta(2);
        NvDsAudioFrameMeta *a = nvds_acquire_audio_frame_meta_from_pool(batch);
        NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(batch);
        NvDsMeta *meta;
        a->source_id = 5;
        nvds_add_audio_frame_meta_to_audio_batch(batch, a);
        f->source_id = 6;
        nvds_add_frame_meta_to_batch(batch, f);
        f->base_meta.meta_type = NVDS_INVALID_META;
        meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                        nvds_batch_meta_release_func);
        meta->meta_type = NVDS_BATCH_GST_META;
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), buf) == GST_FLOW_OK, "push audio batch");
        pushed++;
        g_usleep(10000);
    }
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    CHECK(drain(p.sink) == pushed, "audio batches pass");
    pipe_close(&p);
    g_mutex_lock(&g_prints.lock);
    for (i = 0; i < g_prints.lines->len; i++) {
        const gchar *line = g_ptr_array_index(g_prints.lines, i);
        audio += strstr(line, "stream=5 ") != NULL;
        foreign += strstr(line, "stream=6 ") != NULL;
    }
    g_mutex_unlock(&g_prints.lock);
    CHECK(audio == 1, "audio frames are reported for their stream");
    CHECK(foreign == 0, "an entry that is not a frame meta is not reported");
}

/* A batch whose frame (source 1, frame 7) entered the pipeline 50 ms ago, as
 * the latency meta of the first component records it. */
static GstBuffer *make_latency_batch(void)
{
    static const guint src[1] = {1};
    GstBuffer *buf = make_batch(7, src, 1);
    NvDsUserMeta *um = nvds_set_input_system_timestamp(buf, (gchar *)"decoder");
    if (um) {
        NvDsMetaCompLatency *l = (NvDsMetaCompLatency *)um->user_meta_data;
        l->source_id = 1;
        l->frame_num = 7;
        l->in_system_timestamp = nvds_get_current_system_timestamp() - 50.0;
    }
    CHECK(um != NULL, "latency meta attached (NVDS_ENABLE_LATENCY_MEASUREMENT set)");
    return buf;
}

/* Count latency prints for (source 1, frame 7) and the smallest value seen. */
static guint latency_reports(gdouble *min_ms)
{
    guint i, n = 0;
    *min_ms = G_MAXDOUBLE;
    g_mutex_lock(&g_prints.lock);
    for (i = 0; i < g_prints.lines->len; i++) {
        const gchar *line = g_ptr_array_index(g_prints.lines, i);
        const gchar *src = strstr(line, "source=");
        const gchar *frm = strstr(line, "frame=");
        const gchar *lat = strstr(line, "latency=");
        if (!strstr(line, "latency") || !src || !frm || !lat)
            continue;
        if (g_ascii_strtoull(src + 7, NULL, 10) != 1 || g_ascii_strtoull(frm + 6, NULL, 10) != 7)
            continue;
        n++;
        *min_ms = MIN(*min_ms, g_ascii_strtod(lat + 8, NULL));
    }
    g_mutex_unlock(&g_prints.lock);
    return n;
}

static guint run_latency(const gchar *props, gdouble *min_ms)
{
    Pipe p;
    if (!pipe_open(&p, props, CAPS_RGBA))
        return 0;
    log_reset();
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_latency_batch()) == GST_FLOW_OK,
          "push latency batch");
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    CHECK(drain(p.sink) == 1, "latency batch passes");
    pipe_close(&p);
    return latency_reports(min_ms);
}

/* show-latency=1 prints each frame's latency since it entered the pipeline;
 * show-latency=0 and silent=1 print none. */
static void test_show_latency(void)
{
    gdouble ms;
    CHECK(run_latency("show-latency=true", &ms) == 1, "show-latency=1: one print per frame");
    CHECK(ms >= 50.0 && ms < 5000.0, "printed latency covers the time since input");
    CHECK(run_latency("show-latency=false", &ms) == 0, "show-latency=0: no latency print");
    CHECK(run_latency("show-latency=true silent=true", &ms) == 0, "silent=1: no latency print");
}

/* A batch with no frames has no frame latency to print. */
static void test_show_latency_empty_batch(void)
{
    Pipe p;
    guint printed;
    if (!pipe_open(&p, "show-latency=true", CAPS_RGBA))
        return;
    log_reset();
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_batch(0, NULL, 0)) == GST_FLOW_OK,
          "push empty batch");
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    CHECK(drain(p.sink) == 1, "empty batch passes");
    pipe_close(&p);
    g_mutex_lock(&g_prints.lock);
    printed = g_prints.lines->len;
    g_mutex_unlock(&g_prints.lock);
    CHECK(printed == 0, "empty batch: no latency print");
}

/* latency=N holds the initial packet N microseconds; later packets are not held. */
static void test_latency_delays_initial_packet(void)
{
    Pipe p;
    GstSample *s;
    gint64 t0, first_us, second_us;
    if (!pipe_open(&p, "latency=400000", CAPS_RGBA))
        return;
    t0 = g_get_monotonic_time();
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_buf(0)) == GST_FLOW_OK, "push first");
    s = gst_app_sink_try_pull_sample(GST_APP_SINK(p.sink), 5 * GST_SECOND);
    first_us = g_get_monotonic_time() - t0;
    CHECK(s != NULL, "initial packet arrives");
    if (s)
        gst_sample_unref(s);
    CHECK(first_us >= 400000, "initial packet held for latency microseconds");
    t0 = g_get_monotonic_time();
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_buf(1)) == GST_FLOW_OK, "push second");
    s = gst_app_sink_try_pull_sample(GST_APP_SINK(p.sink), 5 * GST_SECOND);
    second_us = g_get_monotonic_time() - t0;
    CHECK(s != NULL, "second packet arrives");
    if (s)
        gst_sample_unref(s);
    CHECK(second_us < 200000, "later packets are not held");
    pipe_close(&p);

    /* Shutting down while the initial packet is held does not wait it out. */
    if (!pipe_open(&p, "latency=4294967295", CAPS_RGBA))
        return;
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_buf(0)) == GST_FLOW_OK, "push held");
    g_usleep(100000);
    t0 = g_get_monotonic_time();
    pipe_close(&p);
    CHECK(g_get_monotonic_time() - t0 < 2 * G_USEC_PER_SEC, "NULL state interrupts the hold");

    /* A flush (as a flushing seek sends) also ends the hold. */
    if (!pipe_open(&p, "latency=4294967295", CAPS_RGBA))
        return;
    {
        GstPad *pad = gst_element_get_static_pad(p.logger, "sink");
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), make_buf(0)) == GST_FLOW_OK, "push held");
        g_usleep(100000);
        t0 = g_get_monotonic_time();
        CHECK(gst_pad_send_event(pad, gst_event_new_flush_start()), "flush-start");
        CHECK(gst_pad_send_event(pad, gst_event_new_flush_stop(TRUE)), "flush-stop");
        CHECK(g_get_monotonic_time() - t0 < 2 * G_USEC_PER_SEC, "flush interrupts the hold");
        gst_object_unref(pad);
    }
    pipe_close(&p);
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

    /* Latency tracking is process configuration (nvds_latency_meta.h). */
    g_setenv("NVDS_ENABLE_LATENCY_MEASUREMENT", "1", TRUE);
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
    test_documented_properties();
    test_silent_prints_nothing();
    test_per_stream_fps();
    test_audio_and_foreign_entries();
    test_show_latency();
    test_show_latency_empty_batch();
    test_latency_delays_initial_packet();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdslogger: all checks passed\n");
    return 0;
}
