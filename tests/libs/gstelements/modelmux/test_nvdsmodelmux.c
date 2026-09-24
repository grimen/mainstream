/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsmodelmux (issue #262).
 *
 * Derived from PARITY §4 ("metadata join"), CLOSED-SET factory name
 * nvdsmodelmux, and the packet In: two sink pads carrying NvDsBatchMeta
 * produce one buffer whose object list is the union of both models
 * (inference-oriented; not a rewrite of nvdsmetamux #212). Written before
 * the CPU implementation.
 *
 * Issue #344 (remainder), written before the fix. nvdsmodelmux has no public
 * DS page; the contract is #262's "join inference metadata from N pads" read
 * against the public Gst-nvdsmetamux merge rule (the nearest documented
 * DeepStream metadata join): the output buffer is the primary (sink_0)
 * buffer; for each source id, meta of the *same frame* (same PTS) on the
 * other pads is merged into it, meta of other frames is not; frame-level
 * inference output (frame user meta, display meta) is merged along with the
 * objects. Output EOS follows the primary pad: once sink_0 is drained the
 * element reaches EOS even if another branch still has buffers queued.
 */
#include <stdio.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvdsmodelmux.h"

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

static int count_objects(NvDsBatchMeta *b)
{
    int n = 0;
    NvDsMetaList *lf, *lo;
    if (!b)
        return 0;
    for (lf = b->frame_meta_list; lf; lf = lf->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)lf->data;
        for (lo = f->obj_meta_list; lo; lo = lo->next)
            n++;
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
    GstElement *e = gst_element_factory_make("nvdsmodelmux", NULL);
    CHECK(e != NULL, "factory nvdsmodelmux");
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
              "nvdsmodelmux rank PRIMARY");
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

static GstFlowReturn push_meta_buf(GstElement *src, const char *label, gint unique_id,
                                   GstClockTime pts)
{
    GstBuffer *buf = make_rgba_buf(64, 64, pts);
    attach_obj(buf, 0, unique_id, label, pts);
    return gst_app_src_push_buffer(GST_APP_SRC(src), buf);
}

static void test_two_sink_combined_objects(void)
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
        "nvdsmodelmux name=mux ! appsink name=out sync=false drop=false "
        "appsrc name=s1 format=time is-live=false block=true "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! mux.sink_1",
        &err);
    CHECK(pipe != NULL, "parse two-sink modelmux pipeline");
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
    CHECK(count_label(bm, "person") == 1, "combined person from sink_0");
    CHECK(count_label(bm, "car") == 1, "combined car from sink_1");
    CHECK(count_objects(bm) == 2, "union of both model object lists");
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

/* ---- #344: frame matching, frame-level meta, EOS ---------------------- */

#define FRAME_NS (GST_SECOND / 30)
#define TEST_USER_META_TYPE ((NvDsMetaType)(NVDS_START_USER_META + 344))

typedef struct {
    GstClockTime pts;
    const char *label;   /* object label for this frame; NULL = no object */
    gboolean frame_meta; /* add one frame user meta + one display meta */
} PushSpec;

static gchar g_user_payload[] = "segmentation";

static GstBuffer *make_frame_buf(const PushSpec *sp, gint unique_id)
{
    GstBuffer *buf = make_rgba_buf(64, 64, sp->pts);
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    NvDsMeta *m;
    f->source_id = 0;
    f->frame_num = (gint)(sp->pts / FRAME_NS);
    f->buf_pts = sp->pts;
    nvds_add_frame_meta_to_batch(b, f);
    if (sp->label) {
        NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(b);
        o->unique_component_id = unique_id;
        o->class_id = unique_id;
        g_strlcpy(o->obj_label, sp->label, MAX_LABEL_SIZE);
        nvds_add_obj_meta_to_frame(f, o, NULL);
    }
    if (sp->frame_meta) {
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(b);
        NvDsDisplayMeta *dm = nvds_acquire_display_meta_from_pool(b);
        um->user_meta_data = g_user_payload;
        um->base_meta.meta_type = TEST_USER_META_TYPE;
        nvds_add_user_meta_to_frame(f, um);
        dm->num_labels = 1;
        nvds_add_display_meta_to_frame(f, dm);
    }
    m = gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach NvDsBatchMeta");
    return buf;
}

typedef struct {
    int n_out;
    GstClockTime pts[8];
    char labels[8][64]; /* comma-joined object labels of each output buffer */
    int user_meta[8];   /* TEST_USER_META_TYPE frame user metas per output */
    int display_meta[8];
    gboolean eos;
} RunResult;

static void describe_output(GstBuffer *out, RunResult *r)
{
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
    NvDsMetaList *lf, *l;
    int i = r->n_out;
    r->pts[i] = GST_BUFFER_PTS(out);
    r->labels[i][0] = '\0';
    r->user_meta[i] = 0;
    r->display_meta[i] = 0;
    if (!bm)
        return;
    for (lf = bm->frame_meta_list; lf; lf = lf->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)lf->data;
        for (l = f->obj_meta_list; l; l = l->next) {
            NvDsObjectMeta *o = (NvDsObjectMeta *)l->data;
            if (r->labels[i][0])
                g_strlcat(r->labels[i], ",", sizeof(r->labels[i]));
            g_strlcat(r->labels[i], o->obj_label, sizeof(r->labels[i]));
        }
        for (l = f->frame_user_meta_list; l; l = l->next) {
            NvDsUserMeta *um = (NvDsUserMeta *)l->data;
            if (um->base_meta.meta_type == TEST_USER_META_TYPE &&
                um->user_meta_data == g_user_payload)
                r->user_meta[i]++;
        }
        for (l = f->display_meta_list; l; l = l->next)
            r->display_meta[i]++;
    }
}

/* sink_0 (primary) and sink_1 each get their buffers then EOS; collect up to
 * 8 output buffers and whether EOS reached the sink within a bounded wait. */
static void run_mux(const PushSpec *p0, int n0, const PushSpec *p1, int n1, RunResult *r)
{
    GError *err = NULL;
    GstElement *pipe, *s0, *s1, *sink;
    int i;

    memset(r, 0, sizeof(*r));
    pipe = gst_parse_launch(
        "appsrc name=s0 format=time is-live=false block=true "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! "
        "nvdsmodelmux name=mux ! appsink name=out sync=false drop=false "
        "appsrc name=s1 format=time is-live=false block=true "
        "caps=video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! mux.sink_1",
        &err);
    CHECK(pipe != NULL, "parse two-sink modelmux pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    s0 = gst_bin_get_by_name(GST_BIN(pipe), "s0");
    s1 = gst_bin_get_by_name(GST_BIN(pipe), "s1");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    for (i = 0; i < n0; i++)
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(s0), make_frame_buf(&p0[i], 1)) == GST_FLOW_OK,
              "push sink_0");
    for (i = 0; i < n1; i++)
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(s1), make_frame_buf(&p1[i], 2)) == GST_FLOW_OK,
              "push sink_1");
    gst_app_src_end_of_stream(GST_APP_SRC(s0));
    gst_app_src_end_of_stream(GST_APP_SRC(s1));
    while (r->n_out < 8) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 3 * GST_SECOND);
        if (!sample)
            break;
        describe_output(gst_sample_get_buffer(sample), r);
        r->n_out++;
        gst_sample_unref(sample);
    }
    r->eos = gst_app_sink_is_eos(GST_APP_SINK(sink));
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(s0);
    gst_object_unref(s1);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void check_labels(const RunResult *r, int i, const char *want, const char *what)
{
    if (i >= r->n_out || g_strcmp0(r->labels[i], want) != 0) {
        fprintf(stderr, "  output[%d] labels: want \"%s\" got \"%s\"\n", i, want,
                i < r->n_out ? r->labels[i] : "<no buffer>");
        CHECK(0, what);
    }
}

/* Secondary branch skipped frame 1 (e.g. inference interval / frame
 * selector): frame 1 must not receive frame 2's detections, and frame 2 must
 * still receive them. */
static void test_same_frame_only_secondary_gap(void)
{
    const PushSpec p0[] = {
        {0, "person0", FALSE}, {FRAME_NS, "person1", FALSE}, {2 * FRAME_NS, "person2", FALSE}};
    const PushSpec p1[] = {{0, "car0", FALSE}, {2 * FRAME_NS, "car2", FALSE}};
    RunResult r;
    run_mux(p0, 3, p1, 2, &r);
    CHECK(r.n_out == 3, "one output per primary buffer (secondary gap)");
    check_labels(&r, 0, "person0,car0", "frame 0 joined with secondary frame 0");
    check_labels(&r, 1, "person1", "frame 1 gets no meta from another frame");
    check_labels(&r, 2, "person2,car2", "frame 2 joined with secondary frame 2");
    CHECK(r.eos, "EOS after secondary gap");
}

/* Primary branch skipped frame 1: secondary frame 1 is stale and must be
 * discarded, primary frame 2 must get secondary frame 2. */
static void test_same_frame_only_primary_gap(void)
{
    const PushSpec p0[] = {{0, "person0", FALSE}, {2 * FRAME_NS, "person2", FALSE}};
    const PushSpec p1[] = {
        {0, "car0", FALSE}, {FRAME_NS, "car1", FALSE}, {2 * FRAME_NS, "car2", FALSE}};
    RunResult r;
    run_mux(p0, 2, p1, 3, &r);
    CHECK(r.n_out == 2, "one output per primary buffer (primary gap)");
    check_labels(&r, 0, "person0,car0", "frame 0 joined with secondary frame 0");
    check_labels(&r, 1, "person2,car2", "frame 2 joined with secondary frame 2, not frame 1");
    if (r.n_out == 2)
        CHECK(r.pts[1] == 2 * FRAME_NS, "output PTS is the primary buffer's PTS");
    CHECK(r.eos, "EOS after primary gap");
}

/* Frame-level inference output from the secondary model (tensor /
 * segmentation user meta, display meta) is part of the join. The primary's
 * own frame meta is kept exactly once. */
static void test_frame_level_meta_joined(void)
{
    const PushSpec p0[] = {{0, "person0", FALSE}, {FRAME_NS, "person1", TRUE}};
    const PushSpec p1[] = {{0, "car0", TRUE}, {FRAME_NS, "car1", FALSE}};
    RunResult r;
    run_mux(p0, 2, p1, 2, &r);
    CHECK(r.n_out == 2, "two outputs (frame-level meta)");
    CHECK(r.n_out > 0 && r.user_meta[0] == 1, "secondary frame user meta joined");
    CHECK(r.n_out > 0 && r.display_meta[0] == 1, "secondary display meta joined");
    CHECK(r.n_out > 1 && r.user_meta[1] == 1, "primary frame user meta kept once");
    CHECK(r.n_out > 1 && r.display_meta[1] == 1, "primary display meta kept once");
    CHECK(r.eos, "EOS (frame-level meta)");
}

/* Primary drains first while the secondary branch still has buffers queued:
 * the element must reach EOS (not wait for sink_1 forever). */
static void test_eos_follows_primary(void)
{
    const PushSpec p0[] = {{0, "person0", FALSE}};
    const PushSpec p1[] = {{0, "car0", FALSE},
                           {FRAME_NS, "car1", FALSE},
                           {2 * FRAME_NS, "car2", FALSE},
                           {3 * FRAME_NS, "car3", FALSE}};
    RunResult r;
    run_mux(p0, 1, p1, 4, &r);
    CHECK(r.n_out == 1, "only primary buffers are output");
    check_labels(&r, 0, "person0,car0", "frame 0 joined before EOS");
    CHECK(r.eos, "EOS once primary is drained while sink_1 still has data");
}

/* Secondary drains first: primary buffers keep flowing, unjoined. */
static void test_primary_continues_after_secondary_eos(void)
{
    const PushSpec p0[] = {{0, "person0", FALSE}, {FRAME_NS, "person1", FALSE}};
    const PushSpec p1[] = {{0, "car0", FALSE}};
    RunResult r;
    run_mux(p0, 2, p1, 1, &r);
    CHECK(r.n_out == 2, "primary keeps flowing after secondary EOS");
    check_labels(&r, 0, "person0,car0", "frame 0 joined");
    check_labels(&r, 1, "person1", "frame 1 passes through");
    CHECK(r.eos, "EOS after both drained");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsmodelmux_register(NULL), "register nvdsmodelmux");
    test_factory_and_pads();
    test_two_sink_combined_objects();
    test_same_frame_only_secondary_gap();
    test_same_frame_only_primary_gap();
    test_frame_level_meta_joined();
    test_eos_follows_primary();
    test_primary_continues_after_secondary_eos();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsmodelmux: all checks passed\n");
    return 0;
}
