/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsmetamux (issue #212).
 *
 * Derived from GREEN gstnvdsmetamux.h / gstnvdsmetamux.cpp property installs
 * (active-pad, pts-tolerance, config-file), README pad names sink_%u, and
 * the public DS metamux doc: same source_id + PTS merge of NvDsObjectMeta
 * onto the active pad's buffer. Written before the CPU implementation.
 */
#include <stdio.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "gstnvdsmetamux.h"

#ifndef METAMUX_FIXTURE_DIR
#define METAMUX_FIXTURE_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int count_label(NvDsBatchMeta *b, const char *label)
{
    int n = 0;
    NvDsMetaList *lf, *lo;
    if (!b)
        return 0;
    for (lf = b->frame_meta_list; lf; lf = lf->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)lf->data;
        for (lo = f->obj_meta_list; lo; lo = lo->next) {
            NvDsObjectMeta *o = (NvDsObjectMeta *)lo->data;
            if (g_strcmp0(o->obj_label, label) == 0)
                n++;
        }
    }
    return n;
}

static GstBuffer *make_rgba_buf(guint w, guint h, GstClockTime pts)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)w * h * 4, NULL);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void add_labeled_frame(NvDsBatchMeta *b, guint source_id, gint unique_id, const char *label,
                              GstClockTime pts)
{
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(b);
    f->source_id = source_id;
    f->frame_num = 1;
    f->buf_pts = pts;
    nvds_add_frame_meta_to_batch(b, f);
    o->unique_component_id = unique_id;
    o->class_id = unique_id;
    g_strlcpy(o->obj_label, label, MAX_LABEL_SIZE);
    nvds_add_obj_meta_to_frame(f, o, NULL);
}

static void attach_obj(GstBuffer *buf, guint source_id, gint unique_id, const char *label,
                       GstClockTime pts)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(b);
    NvDsMeta *m;
    f->source_id = source_id;
    f->frame_num = 1;
    f->buf_pts = pts;
    nvds_add_frame_meta_to_batch(b, f);
    o->unique_component_id = unique_id;
    o->class_id = unique_id;
    g_strlcpy(o->obj_label, label, MAX_LABEL_SIZE);
    nvds_add_obj_meta_to_frame(f, o, NULL);
    m = gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach NvDsBatchMeta");
}

static GstElement *make_mux(void)
{
    GstElement *e = gst_element_factory_make("nvdsmetamux", NULL);
    CHECK(e != NULL, "factory nvdsmetamux");
    return e;
}

static void test_factory_and_pads(void)
{
    GstElement *e = make_mux();
    GstPad *src, *s0, *s1;
    GstElementFactory *f;
    if (!e)
        return;
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory handle");
    if (f)
        CHECK(gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              "nvdsmetamux rank PRIMARY");
    src = gst_element_get_static_pad(e, "src");
    CHECK(src != NULL, "src pad");
    s0 = gst_element_request_pad_simple(e, "sink_0");
    s1 = gst_element_request_pad_simple(e, "sink_1");
    CHECK(s0 != NULL && g_strcmp0(GST_PAD_NAME(s0), "sink_0") == 0, "sink_0");
    CHECK(s1 != NULL && g_strcmp0(GST_PAD_NAME(s1), "sink_1") == 0, "sink_1");
    if (src)
        gst_object_unref(src);
    if (s0)
        gst_object_unref(s0);
    if (s1)
        gst_object_unref(s1);
    gst_object_unref(e);
}

static void test_properties(void)
{
    GstElement *e = make_mux();
    gchar *active = (gchar *)"unset";
    gchar *cfg = (gchar *)"unset";
    gint64 tol = 0;
    const char *names[] = {"active-pad", "pts-tolerance", "config-file"};
    guint i;
    if (!e)
        return;
    for (i = 0; i < G_N_ELEMENTS(names); i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }
    g_object_get(e, "active-pad", &active, "pts-tolerance", &tol, "config-file", &cfg, NULL);
    CHECK(active == NULL, "active-pad default NULL");
    CHECK(tol == 60000, "pts-tolerance default 60000 us");
    CHECK(cfg == NULL, "config-file default NULL");
    g_free(active);
    g_free(cfg);
    g_object_set(e, "active-pad", "sink_1", "pts-tolerance", (gint64)90000, NULL);
    g_object_get(e, "active-pad", &active, "pts-tolerance", &tol, NULL);
    CHECK(g_strcmp0(active, "sink_1") == 0, "set active-pad");
    CHECK(tol == 90000, "set pts-tolerance");
    g_free(active);
    gst_object_unref(e);
}

static void test_config_file(void)
{
    GstElement *e = make_mux();
    gchar *path = g_build_filename(METAMUX_FIXTURE_DIR, "config_metamux.txt", NULL);
    gchar *active = NULL;
    gchar *cfg = NULL;
    gint64 tol = 0;
    if (!e) {
        g_free(path);
        return;
    }
    CHECK(g_file_test(path, G_FILE_TEST_EXISTS), "config fixture exists");
    g_object_set(e, "config-file", path, NULL);
    g_object_get(e, "config-file", &cfg, "active-pad", &active, "pts-tolerance", &tol, NULL);
    CHECK(g_strcmp0(cfg, path) == 0, "config-file stored");
    CHECK(g_strcmp0(active, "sink_0") == 0, "config active-pad");
    CHECK(tol == 120000, "config pts-tolerance");
    g_free(cfg);
    g_free(active);
    g_free(path);
    gst_object_unref(e);
}

static GstFlowReturn push_meta_buf(GstElement *src, const char *label, gint unique_id,
                                   GstClockTime pts)
{
    GstBuffer *buf = make_rgba_buf(64, 64, pts);
    attach_obj(buf, 0, unique_id, label, pts);
    return gst_app_src_push_buffer(GST_APP_SRC(src), buf);
}

static void test_two_source_merge(void)
{
    GError *err = NULL;
    GstElement *pipe, *s0, *s1, *sink;
    GstBuffer *out = NULL;
    GstSample *sample = NULL;
    NvDsBatchMeta *bm;
    GstStateChangeReturn sr;
    GstFlowReturn fr;

    pipe = gst_parse_launch(
        "appsrc name=s0 format=time is-live=false block=true "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! "
        "nvdsmetamux name=mux active-pad=sink_0 ! appsink name=out sync=false drop=false "
        "appsrc name=s1 format=time is-live=false block=true "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! mux.sink_1",
        &err);
    CHECK(pipe != NULL, "parse two-source metamux pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    s0 = gst_bin_get_by_name(GST_BIN(pipe), "s0");
    s1 = gst_bin_get_by_name(GST_BIN(pipe), "s1");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    CHECK(s0 && s1 && sink, "pipeline elements");
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    fr = push_meta_buf(s0, "person", 1, 0);
    CHECK(fr == GST_FLOW_OK, "push sink_0 person");
    fr = push_meta_buf(s1, "car", 2, 0);
    CHECK(fr == GST_FLOW_OK, "push sink_1 car");
    CHECK(gst_app_src_end_of_stream(GST_APP_SRC(s0)) == GST_FLOW_OK, "EOS s0");
    CHECK(gst_app_src_end_of_stream(GST_APP_SRC(s1)) == GST_FLOW_OK, "EOS s1");
    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 8 * GST_SECOND);
    CHECK(sample != NULL, "mux emitted a buffer");
    out = sample ? gst_sample_get_buffer(sample) : NULL;
    bm = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(bm != NULL, "output has NvDsBatchMeta");
    CHECK(count_label(bm, "person") == 1, "merged person from sink_0");
    CHECK(count_label(bm, "car") == 1, "merged car from sink_1");
    if (sample)
        gst_sample_unref(sample);
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (s0)
        gst_object_unref(s0);
    if (s1)
        gst_object_unref(s1);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

/* ---- #318: remainder vs DS 9.1 gst-nvdsmetamux (Apache sources, README) ----
 *
 * README: "nvdsmetamux will try to find the nearest frame PTS of the same
 * source. There is PTS diff tolerance ... Application also can configure to
 * select the source ids which output from one model." The multi-buffer and
 * filter expectations below follow that text and the Apache
 * gstnvdsmetamux.cpp contract (branch buffers are held until they are older
 * than the last merged PTS of their source; classifier and tensor output
 * meta are filtered by model id like object meta; non-EOS serialized events
 * from non-active pads are not forwarded; a config parse failure posts
 * GST_LIBRARY_ERROR_SETTINGS; sink pads accept S16LE/F32LE mono audio).
 */

#define FRAME_PTS(i) ((GstClockTime)(i) * GST_SECOND / 30)

static int count_objs(NvDsBatchMeta *b)
{
    int n = 0;
    NvDsMetaList *lf;
    if (!b)
        return 0;
    for (lf = b->frame_meta_list; lf; lf = lf->next)
        n += (int)g_list_length(((NvDsFrameMeta *)lf->data)->obj_meta_list);
    return n;
}

static GstElement *two_pad_pipe(const char *mux_props, GstElement **s0, GstElement **s1,
                                GstElement **sink)
{
    GError *err = NULL;
    gchar *desc = g_strdup_printf(
        "appsrc name=s0 format=time is-live=false "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! "
        "nvdsmetamux name=mux %s ! appsink name=out sync=false drop=false "
        "appsrc name=s1 format=time is-live=false "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! mux.sink_1",
        mux_props);
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "parse two-pad metamux pipeline");
    if (err) {
        fprintf(stderr, "parse: %s\n", err->message);
        g_clear_error(&err);
    }
    if (!pipe)
        return NULL;
    *s0 = gst_bin_get_by_name(GST_BIN(pipe), "s0");
    *s1 = gst_bin_get_by_name(GST_BIN(pipe), "s1");
    *sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    CHECK(*s0 && *s1 && *sink, "two-pad pipeline elements");
    return pipe;
}

static void push_frame(GstElement *src, const char *label, gint unique_id, guint idx)
{
    GstFlowReturn fr = push_meta_buf(src, label, unique_id, FRAME_PTS(idx));
    CHECK(fr == GST_FLOW_OK, label);
}

static void drop_pipe(GstElement *pipe, GstElement *s0, GstElement *s1, GstElement *sink)
{
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (s0)
        gst_object_unref(s0);
    if (s1)
        gst_object_unref(s1);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

/* Pull n outputs; expected[i] is the branch label that output i must carry
 * (NULL: no branch meta). Every output must also carry its own active label
 * and nothing else. Then the stream must reach EOS. */
static void expect_outputs(GstElement *sink, const char *const *active, const char *const *expected,
                           guint n, const char *what)
{
    guint i;
    for (i = 0; i < n; i++) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND);
        GstBuffer *out = sample ? gst_sample_get_buffer(sample) : NULL;
        NvDsBatchMeta *bm = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
        gchar *msg;
        msg = g_strdup_printf("%s: output %u present with batch meta", what, i);
        CHECK(bm != NULL, msg);
        g_free(msg);
        msg = g_strdup_printf("%s: output %u keeps active %s", what, i, active[i]);
        CHECK(count_label(bm, active[i]) == 1, msg);
        g_free(msg);
        if (expected[i]) {
            msg = g_strdup_printf("%s: output %u merged branch %s", what, i, expected[i]);
            CHECK(count_label(bm, expected[i]) == 1, msg);
            g_free(msg);
        }
        msg = g_strdup_printf("%s: output %u has no other (misaligned) meta", what, i);
        CHECK(count_objs(bm) == (expected[i] ? 2 : 1), msg);
        g_free(msg);
        if (sample)
            gst_sample_unref(sample);
    }
    CHECK(gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND) == NULL,
          "no extra outputs");
    CHECK(gst_app_sink_is_eos(GST_APP_SINK(sink)), "stream reaches EOS");
}

/* Active batch carries sources 0 and 1. The branch batch at the same PTS
 * carries only source 1, which is what a parallel-infer branch mux publishes.
 * The active pad must still emit without waiting for source 0 on the branch
 * and without an EOS. */
static void test_branch_omits_unlinked_source(void)
{
    GstElement *s0 = NULL, *s1 = NULL, *sink = NULL;
    GstElement *pipe = two_pad_pipe("active-pad=sink_0 pts-tolerance=60000", &s0, &s1, &sink);
    GstBuffer *active, *branch;
    NvDsBatchMeta *ba, *bb;
    GstSample *sample;
    NvDsBatchMeta *out;
    if (!pipe)
        return;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    active = make_rgba_buf(64, 64, 0);
    ba = nvds_create_batch_meta(4);
    add_labeled_frame(ba, 0, 1, "keep0", 0);
    add_labeled_frame(ba, 1, 1, "keep1", 0);
    CHECK(gst_buffer_add_nvds_meta(active, ba, NULL, nvds_batch_meta_copy_func,
                                   nvds_batch_meta_release_func) != NULL,
          "attach active batch");
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(s0), active) == GST_FLOW_OK, "push active batch");
    branch = make_rgba_buf(64, 64, 0);
    bb = nvds_create_batch_meta(4);
    add_labeled_frame(bb, 1, 2, "from-branch", 0);
    CHECK(gst_buffer_add_nvds_meta(branch, bb, NULL, nvds_batch_meta_copy_func,
                                   nvds_batch_meta_release_func) != NULL,
          "attach branch batch");
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(s1), branch) == GST_FLOW_OK, "push branch batch");
    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 3 * GST_SECOND);
    out = sample ? gst_buffer_get_nvds_batch_meta(gst_sample_get_buffer(sample)) : NULL;
    CHECK(out != NULL, "omitted-source branch still emits");
    CHECK(count_label(out, "keep0") == 1, "active source 0 kept");
    CHECK(count_label(out, "keep1") == 1, "active source 1 kept");
    CHECK(count_label(out, "from-branch") == 1, "branch source 1 merged");
    CHECK(count_objs(out) == 3, "no extra objects");
    if (sample)
        gst_sample_unref(sample);
    gst_app_src_end_of_stream(GST_APP_SRC(s0));
    gst_app_src_end_of_stream(GST_APP_SRC(s1));
    drop_pipe(pipe, s0, s1, sink);
}

static void push_labeled_batch(GstElement *src, GstClockTime pts, guint n, const guint *sources,
                               const char *const *labels, gint unique_id)
{
    GstBuffer *buf = make_rgba_buf(64, 64, pts);
    NvDsBatchMeta *bm = nvds_create_batch_meta(4);
    guint i;
    for (i = 0; i < n; i++)
        add_labeled_frame(bm, sources[i], unique_id, labels[i], pts);
    CHECK(gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                   nvds_batch_meta_release_func) != NULL,
          "attach labeled batch");
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(src), buf) == GST_FLOW_OK, "push labeled batch");
}

/* Source 1 is seen on the branch, then a later same-PTS branch batch lists
 * only source 2. That batch must not stand in for source 1. A pull before
 * the source-1 frame arrives fails; the frame that follows is merged. */
static void test_seen_source_not_omitted_by_later_batch(void)
{
    GstElement *s0 = NULL, *s1 = NULL, *sink = NULL;
    GstElement *pipe = two_pad_pipe("active-pad=sink_0 pts-tolerance=60000", &s0, &s1, &sink);
    GstSample *sample;
    NvDsBatchMeta *out;
    const guint early_src[] = {0, 1};
    const char *early_labels[] = {"a0s0", "a0s1"};
    const guint early_branch_src[] = {1};
    const char *early_branch_labels[] = {"early"};
    const guint late_src[] = {0, 1};
    const char *late_labels[] = {"a1s0", "a1s1"};
    const guint other_src[] = {2};
    const char *other_labels[] = {"other"};
    const guint seen_src[] = {1};
    const char *seen_labels[] = {"late"};
    if (!pipe)
        return;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    push_labeled_batch(s0, FRAME_PTS(0), 2, early_src, early_labels, 1);
    push_labeled_batch(s1, FRAME_PTS(0), 1, early_branch_src, early_branch_labels, 2);
    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 3 * GST_SECOND);
    out = sample ? gst_buffer_get_nvds_batch_meta(gst_sample_get_buffer(sample)) : NULL;
    CHECK(out != NULL, "first branch frame emits");
    CHECK(out && count_label(out, "early") == 1, "source 1 is seen on the branch");
    if (sample)
        gst_sample_unref(sample);

    push_labeled_batch(s0, FRAME_PTS(1), 2, late_src, late_labels, 1);
    push_labeled_batch(s1, FRAME_PTS(1), 1, other_src, other_labels, 2);
    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 300 * GST_MSECOND);
    CHECK(sample == NULL, "a seen source is not omitted by a later other-source batch");
    if (sample)
        gst_sample_unref(sample);

    push_labeled_batch(s1, FRAME_PTS(1), 1, seen_src, seen_labels, 2);
    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 3 * GST_SECOND);
    out = sample ? gst_buffer_get_nvds_batch_meta(gst_sample_get_buffer(sample)) : NULL;
    CHECK(out != NULL, "source 1 frame completes the merge");
    CHECK(out && count_label(out, "late") == 1, "late source 1 label merged");
    CHECK(out && count_label(out, "a1s1") == 1, "active source 1 kept");
    CHECK(out && count_label(out, "other") == 0, "other source is not attached to source 1");
    if (sample)
        gst_sample_unref(sample);
    gst_app_src_end_of_stream(GST_APP_SRC(s0));
    gst_app_src_end_of_stream(GST_APP_SRC(s1));
    drop_pipe(pipe, s0, s1, sink);
}

/* Branch missed frame 1 (e.g. an inference branch dropped it). Output 1 must
 * carry no branch meta and outputs 2 and 3 must re-align to b2 and b3. */
static void test_branch_missing_frame_realigns(void)
{
    GstElement *s0 = NULL, *s1 = NULL, *sink = NULL;
    GstElement *pipe = two_pad_pipe("active-pad=sink_0 pts-tolerance=1000", &s0, &s1, &sink);
    static const char *const active[] = {"a0", "a1", "a2", "a3"};
    static const char *const expected[] = {"b0", NULL, "b2", "b3"};
    if (!pipe)
        return;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    push_frame(s0, "a0", 1, 0);
    push_frame(s0, "a1", 1, 1);
    push_frame(s0, "a2", 1, 2);
    push_frame(s0, "a3", 1, 3);
    push_frame(s1, "b0", 2, 0);
    push_frame(s1, "b2", 2, 2);
    push_frame(s1, "b3", 2, 3);
    gst_app_src_end_of_stream(GST_APP_SRC(s0));
    gst_app_src_end_of_stream(GST_APP_SRC(s1));
    expect_outputs(sink, active, expected, 4, "missing frame");
    drop_pipe(pipe, s0, s1, sink);
}

/* Branch delivers an extra leading frame the active pad never sees. The
 * mux must skip b0 and pair a1..a3 with b1..b3. */
static void test_branch_extra_frame_realigns(void)
{
    GstElement *s0 = NULL, *s1 = NULL, *sink = NULL;
    GstElement *pipe = two_pad_pipe("active-pad=sink_0 pts-tolerance=1000", &s0, &s1, &sink);
    static const char *const active[] = {"a1", "a2", "a3"};
    static const char *const expected[] = {"b1", "b2", "b3"};
    if (!pipe)
        return;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    push_frame(s0, "a1", 1, 1);
    push_frame(s0, "a2", 1, 2);
    push_frame(s0, "a3", 1, 3);
    push_frame(s1, "b0", 2, 0);
    push_frame(s1, "b1", 2, 1);
    push_frame(s1, "b2", 2, 2);
    push_frame(s1, "b3", 2, 3);
    gst_app_src_end_of_stream(GST_APP_SRC(s0));
    gst_app_src_end_of_stream(GST_APP_SRC(s1));
    expect_outputs(sink, active, expected, 3, "extra frame");
    drop_pipe(pipe, s0, s1, sink);
}

typedef struct {
    int active_evt;
    int branch_evt;
} EvtCount;

static GstPadProbeReturn count_events(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    EvtCount *c = user;
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
    const GstStructure *st = gst_event_get_structure(ev);
    (void)pad;
    if (GST_EVENT_TYPE(ev) == GST_EVENT_CUSTOM_DOWNSTREAM && st) {
        if (gst_structure_has_name(st, "ms-active-evt"))
            g_atomic_int_inc(&c->active_evt);
        else if (gst_structure_has_name(st, "ms-branch-evt"))
            g_atomic_int_inc(&c->branch_evt);
    }
    return GST_PAD_PROBE_OK;
}

static void test_branch_events_not_forwarded(void)
{
    GstElement *s0 = NULL, *s1 = NULL, *sink = NULL;
    GstElement *pipe = two_pad_pipe("active-pad=sink_0", &s0, &s1, &sink);
    static const char *const active[] = {"a0"};
    static const char *const expected[] = {"b0"};
    EvtCount c = {0, 0};
    GstPad *sinkpad;
    if (!pipe)
        return;
    sinkpad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, count_events, &c, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    gst_element_send_event(s0, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM,
                                                    gst_structure_new_empty("ms-active-evt")));
    gst_element_send_event(s1, gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM,
                                                    gst_structure_new_empty("ms-branch-evt")));
    push_frame(s0, "a0", 1, 0);
    push_frame(s1, "b0", 2, 0);
    gst_app_src_end_of_stream(GST_APP_SRC(s0));
    gst_app_src_end_of_stream(GST_APP_SRC(s1));
    expect_outputs(sink, active, expected, 1, "events");
    CHECK(g_atomic_int_get(&c.active_evt) == 1, "active pad custom event forwarded once");
    CHECK(g_atomic_int_get(&c.branch_evt) == 0, "branch pad custom event not forwarded");
    gst_object_unref(sinkpad);
    drop_pipe(pipe, s0, s1, sink);
}

static gpointer tensor_copy(gpointer data, gpointer user)
{
    NvDsUserMeta *um = data;
    (void)user;
    return g_memdup2(um->user_meta_data, sizeof(NvDsInferTensorMeta));
}

static void tensor_release(gpointer data, gpointer user)
{
    NvDsUserMeta *um = data;
    (void)user;
    g_free(um->user_meta_data);
    um->user_meta_data = NULL;
}

static void add_tensor_meta(NvDsBatchMeta *b, NvDsFrameMeta *f, guint unique_id)
{
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(b);
    NvDsInferTensorMeta *tm = g_new0(NvDsInferTensorMeta, 1);
    tm->unique_id = unique_id;
    um->user_meta_data = tm;
    um->base_meta.meta_type = NVDSINFER_TENSOR_OUTPUT_META;
    um->base_meta.copy_func = tensor_copy;
    um->base_meta.release_func = tensor_release;
    nvds_add_user_meta_to_frame(f, um);
}

static void add_classifier(NvDsBatchMeta *b, NvDsObjectMeta *o, gint unique_id)
{
    NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
    c->unique_component_id = unique_id;
    nvds_add_classifier_meta_to_object(o, c);
}

/* config_filter.txt: model 1 -> source 0; models 3 and 5 -> source 1 only.
 * A source-0 frame must lose model 3's classifier and model 5's tensor. */
static void test_filter_classifier_and_tensor_meta(void)
{
    GError *err = NULL;
    gchar *path = g_build_filename(METAMUX_FIXTURE_DIR, "config_filter.txt", NULL);
    GstElement *pipe, *src, *mux, *sink;
    GstBuffer *buf;
    NvDsBatchMeta *b;
    NvDsFrameMeta *f;
    NvDsObjectMeta *keep, *drop;
    GstSample *sample;
    GstBuffer *out;
    NvDsBatchMeta *bm;
    int n_cls = 0, n_cls_uid1 = 0, n_tensor = 0, n_tensor_uid1 = 0;
    NvDsMetaList *lf, *lo, *l;

    pipe = gst_parse_launch("appsrc name=s0 format=time is-live=false "
                            "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! "
                            "nvdsmetamux name=mux ! appsink name=out sync=false",
                            &err);
    CHECK(pipe != NULL && err == NULL, "parse filter pipeline");
    g_clear_error(&err);
    if (!pipe) {
        g_free(path);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "s0");
    mux = gst_bin_get_by_name(GST_BIN(pipe), "mux");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    g_object_set(mux, "config-file", path, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");

    buf = make_rgba_buf(64, 64, 0);
    b = nvds_create_batch_meta(1);
    f = nvds_acquire_frame_meta_from_pool(b);
    f->source_id = 0;
    f->buf_pts = 0;
    nvds_add_frame_meta_to_batch(b, f);
    keep = nvds_acquire_obj_meta_from_pool(b);
    keep->unique_component_id = 1;
    g_strlcpy(keep->obj_label, "keep", MAX_LABEL_SIZE);
    nvds_add_obj_meta_to_frame(f, keep, NULL);
    add_classifier(b, keep, 1);
    add_classifier(b, keep, 3);
    drop = nvds_acquire_obj_meta_from_pool(b);
    drop->unique_component_id = 3;
    g_strlcpy(drop->obj_label, "drop", MAX_LABEL_SIZE);
    nvds_add_obj_meta_to_frame(f, drop, NULL);
    add_tensor_meta(b, f, 1);
    add_tensor_meta(b, f, 5);
    gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func, nvds_batch_meta_release_func);
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(src), buf) == GST_FLOW_OK, "push filter buffer");
    gst_app_src_end_of_stream(GST_APP_SRC(src));

    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND);
    out = sample ? gst_sample_get_buffer(sample) : NULL;
    bm = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(bm != NULL, "filter output batch meta");
    CHECK(count_label(bm, "keep") == 1, "model-1 object kept for source 0");
    CHECK(count_label(bm, "drop") == 0, "model-3 object dropped for source 0");
    for (lf = bm ? bm->frame_meta_list : NULL; lf; lf = lf->next) {
        NvDsFrameMeta *of = lf->data;
        for (lo = of->obj_meta_list; lo; lo = lo->next) {
            for (l = ((NvDsObjectMeta *)lo->data)->classifier_meta_list; l; l = l->next) {
                n_cls++;
                if (((NvDsClassifierMeta *)l->data)->unique_component_id == 1)
                    n_cls_uid1++;
            }
        }
        for (l = of->frame_user_meta_list; l; l = l->next) {
            NvDsUserMeta *um = l->data;
            if (um->base_meta.meta_type != NVDSINFER_TENSOR_OUTPUT_META)
                continue;
            n_tensor++;
            if (((NvDsInferTensorMeta *)um->user_meta_data)->unique_id == 1)
                n_tensor_uid1++;
        }
    }
    CHECK(n_cls == 1 && n_cls_uid1 == 1, "model-3 classifier dropped, model-1 classifier kept");
    CHECK(n_tensor == 1 && n_tensor_uid1 == 1, "model-5 tensor dropped, model-1 tensor kept");
    if (sample)
        gst_sample_unref(sample);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(src);
    gst_object_unref(mux);
    gst_object_unref(sink);
    gst_object_unref(pipe);
    g_free(path);
}

static void expect_config_error(const char *fixture, gboolean want_error)
{
    GstElement *pipe = gst_pipeline_new(NULL);
    GstElement *mux = make_mux();
    gchar *path = g_build_filename(METAMUX_FIXTURE_DIR, fixture, NULL);
    GstBus *bus;
    GstMessage *msg;
    gchar *what;
    if (!mux) {
        gst_object_unref(pipe);
        g_free(path);
        return;
    }
    gst_bin_add(GST_BIN(pipe), mux);
    bus = gst_element_get_bus(pipe);
    g_object_set(mux, "config-file", path, NULL);
    msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    what =
        g_strdup_printf("%s: config parse error %s", fixture, want_error ? "posted" : "not posted");
    CHECK((msg != NULL) == want_error, what);
    g_free(what);
    if (msg) {
        GError *err = NULL;
        gst_message_parse_error(msg, &err, NULL);
        what = g_strdup_printf("%s: GST_LIBRARY_ERROR_SETTINGS", fixture);
        CHECK(err && err->domain == GST_LIBRARY_ERROR && err->code == GST_LIBRARY_ERROR_SETTINGS,
              what);
        g_free(what);
        g_clear_error(&err);
        gst_message_unref(msg);
    }
    gst_object_unref(bus);
    gst_object_unref(pipe);
    g_free(path);
}

static void test_config_parse_errors(void)
{
    expect_config_error("config_metamux.txt", FALSE);
    expect_config_error("config_no_property.txt", TRUE);
    expect_config_error("config_bad_value.txt", TRUE);
    expect_config_error("does_not_exist.txt", TRUE);
}

static gboolean template_accepts(GstElement *e, const char *templ, const char *caps_str)
{
    GstPadTemplate *t = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(e), templ);
    GstCaps *want = gst_caps_from_string(caps_str);
    GstCaps *have = t ? gst_pad_template_get_caps(t) : NULL;
    gboolean ok = have && gst_caps_can_intersect(have, want);
    if (have)
        gst_caps_unref(have);
    gst_caps_unref(want);
    return ok;
}

static void test_audio_caps(void)
{
    GstElement *e = make_mux();
    GError *err = NULL;
    GstElement *pipe;
    if (e) {
        CHECK(template_accepts(e, "sink_%u",
                               "audio/x-raw(memory:NVMM), format=S16LE, layout=interleaved, "
                               "channels=1, rate=16000"),
              "sink_%u accepts NVMM S16LE mono audio");
        CHECK(template_accepts(e, "sink_%u",
                               "audio/x-raw, format=F32LE, layout=interleaved, channels=1, "
                               "rate=48000"),
              "sink_%u accepts F32LE mono audio");
        CHECK(template_accepts(e, "src",
                               "audio/x-raw, format=S16LE, layout=interleaved, channels=1, "
                               "rate=16000"),
              "src accepts S16LE mono audio");
        gst_object_unref(e);
    }
    pipe = gst_parse_launch("audiotestsrc num-buffers=3 ! "
                            "audio/x-raw,format=S16LE,layout=interleaved,channels=1,rate=16000 ! "
                            "nvdsmetamux ! fakesink",
                            &err);
    CHECK(pipe != NULL && err == NULL, "audio pipeline links through nvdsmetamux");
    g_clear_error(&err);
    if (pipe) {
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *m;
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        m = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        CHECK(m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS, "audio through nvdsmetamux reaches EOS");
        if (m)
            gst_message_unref(m);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsmetamux_register(NULL), "register nvdsmetamux");
    test_factory_and_pads();
    test_properties();
    test_config_file();
    test_two_source_merge();
    test_branch_omits_unlinked_source();
    test_seen_source_not_omitted_by_later_batch();
    test_branch_missing_frame_realigns();
    test_branch_extra_frame_realigns();
    test_branch_events_not_forwarded();
    test_filter_classifier_and_tensor_meta();
    test_config_parse_errors();
    test_audio_caps();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsmetamux: all checks passed\n");
    return 0;
}
