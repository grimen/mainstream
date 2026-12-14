/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvreplay, written BEFORE the implementation.
 *
 * Derived from the DS 9.1 contract only:
 *   - Apache-2.0 source in tree: src/gst-plugins/gst-nvreplay/gstnvreplay.cpp,
 *     gstnvreplay.h and README (MOT label format, label-dir + file-names,
 *     max-frame-nums, label-width/height, interval).
 *   - Apache-2.0 call site: src/apps/common/src/deepstream_replay_bin.c
 *     (factory "nvreplay", ghosted "sink" and "src" pads, the six properties).
 *   - docs/research/ELEMENTS.md: nvreplay, GST_RANK_PRIMARY, properties
 *     file-names, label-dir, max-frame-nums, interval, label-height, label-width.
 *   - Public doc DS_plugin_gst-nvreplay (9.1): replaces PGIE with MOT labels,
 *     scales label space to frame size, bInferDone=TRUE, class 1 "Person",
 *     UNTRACKED_OBJECT_ID, missing frames handled gracefully.
 *
 * Contract points checked:
 *   1. GstBaseTransform, in place + passthrough; ALWAYS "sink" and "src"
 *      pads; NVMM NV12/RGBA/I420 caps (system memory accepted as well:
 *      portable pipelines carry batches in system memory).
 *   2. Property specs and defaults (label-width 1920, label-height 1080,
 *      interval 0..32 default 1; strings default NULL).
 *   3. Label file = label-dir + file name (plain concatenation, nested paths
 *      allowed); one file per stream in pad_index order.
 *   4. MOT line: frame(1-based),id,left,top,width,height,confidence[,...];
 *      tokens 2..6 make a box, lines with fewer tokens are ignored.
 *   5. Per frame: label index = frame_num % max_frame_nums[pad_index];
 *      max frame defaults to the highest frame in the file, max-frame-nums
 *      overrides per stream (";"-separated, empty keeps the default).
 *   6. Object meta: rect scaled by frame/label size, confidence, class_id 1,
 *      obj_label "Person", object_id UNTRACKED_OBJECT_ID,
 *      unique_component_id 15, border 3 px red, no bg, display_text "Person"
 *      at (left, top - 10); frame bInferDone = TRUE.
 *   7. interval: labels on batch 0, then every (interval + 1)th batch.
 *   8. Errors: missing file / frame < 1 / missing batch meta post a
 *      GST_STREAM_ERROR; frames whose pad_index has no label file are
 *      skipped without crashing.
 */
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <gst/base/gstbasetransform.h>
#include <gst/check/gstharness.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvreplay.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define NEAR(a, b) (fabs((double)(a) - (double)(b)) < 1e-3)

#define CAPS_960 "video/x-raw, format=RGBA, width=960, height=540, framerate=30/1"
#define CAPS_NVMM_960 "video/x-raw(memory:NVMM), format=RGBA, width=960, height=540, framerate=30/1"

static gchar *g_dir;     /* with trailing '/', as in the README config */
static gchar *g_dir_raw; /* without */

static void write_file(const char *rel, const char *text)
{
    gchar *path = g_build_filename(g_dir_raw, rel, NULL);
    gchar *parent = g_path_get_dirname(path);
    g_mkdir_with_parents(parent, 0755);
    CHECK(g_file_set_contents(path, text, -1, NULL), "write label file");
    g_free(parent);
    g_free(path);
}

/* stream 0: frame 1 has two boxes, frame 2 none, frame 3 one box; a 6-token
 * line (no confidence) is ignored; a 10-column MOT gt line is accepted. */
static const char *k_s0 = "1,-1,100,200,50,80,0.9\n"
                          "1,-1,10,20,30,40,0.5\n"
                          "\n"
                          "2,-1,1,2,3,4\n"
                          "3,7,0,0,192,108,0.7,-1,-1,-1\n";
/* stream 1 (nested path): frame 2 one box. */
static const char *k_s1 = "2,-1,960,540,96,54,0.8\n";

static GstElement *make_replay(void)
{
    GstElement *e = gst_element_factory_make("nvreplay", NULL);
    CHECK(e != NULL, "nvreplay factory");
    /* own a plain reference: the harness takes its own and drops only that */
    return e ? gst_object_ref_sink(e) : NULL;
}

static GstElement *make_configured(const char *max_frame_nums, guint interval)
{
    GstElement *e = make_replay();
    if (!e)
        return NULL;
    g_object_set(e, "label-dir", g_dir, "file-names", "s0.txt;sub/s1/det.txt", "label-width", 1920u,
                 "label-height", 1080u, "interval", interval, NULL);
    if (max_frame_nums)
        g_object_set(e, "max-frame-nums", max_frame_nums, NULL);
    return e;
}

typedef struct {
    guint pad_index;
    guint64 frame_num;
} FrameSpec;

static GstBuffer *make_batch(const FrameSpec *frames, guint n)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 960 * 540 * 4, NULL);
    NvDsBatchMeta *batch = nvds_create_batch_meta(n);
    guint i;

    for (i = 0; i < n; i++) {
        NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(batch);
        f->pad_index = frames[i].pad_index;
        f->source_id = frames[i].pad_index;
        f->batch_id = i;
        f->frame_num = (gint)frames[i].frame_num;
        f->source_frame_width = 960;
        f->source_frame_height = 540;
        f->pipeline_width = 960;
        f->pipeline_height = 540;
        f->bInferDone = FALSE;
        nvds_add_frame_meta_to_batch(batch, f);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach batch meta");
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    batch->base_meta.batch_meta = batch;
    batch->base_meta.copy_func = nvds_batch_meta_copy_func;
    batch->base_meta.release_func = nvds_batch_meta_release_func;
    return buf;
}

static NvDsFrameMeta *frame_at(NvDsBatchMeta *b, guint batch_id)
{
    NvDsMetaList *l;
    if (!b)
        return NULL;
    for (l = b->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *f = l->data;
        if (f->batch_id == batch_id)
            return f;
    }
    return NULL;
}

static guint n_objs(NvDsFrameMeta *f)
{
    return f ? g_list_length(f->obj_meta_list) : 0;
}

static NvDsObjectMeta *obj_with_conf(NvDsFrameMeta *f, float conf)
{
    NvDsMetaList *l;
    if (!f)
        return NULL;
    for (l = f->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *o = l->data;
        if (NEAR(o->confidence, conf))
            return o;
    }
    return NULL;
}

/* Push one batch through a fresh harness per call sequence. */
static GstHarness *harness_for(GstElement *e, const char *caps)
{
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    GstHarness *h;

    /* A source-only element cannot be driven; fail the check, don't abort. */
    CHECK(sink != NULL, "sink pad needed to push batches");
    if (!sink)
        return NULL;
    gst_object_unref(sink);
    h = gst_harness_new_with_element(e, "sink", "src");
    CHECK(h != NULL, "harness");
    if (h)
        gst_harness_set_caps_str(h, caps, caps);
    return h;
}

static GstBuffer *push_pull(GstHarness *h, const FrameSpec *frames, guint n)
{
    GstBuffer *in = make_batch(frames, n);
    GstFlowReturn fr = gst_harness_push(h, in);
    CHECK(fr == GST_FLOW_OK, "push batch");
    if (fr != GST_FLOW_OK)
        return NULL;
    GstBuffer *out = gst_harness_try_pull(h);
    CHECK(out != NULL, "pull batch");
    return out;
}

/* --- 1. element type, pads, caps --------------------------------------- */

static void test_type_pads_caps(void)
{
    GstElement *e = make_replay();
    GstElementFactory *f;
    GstElementClass *klass;
    GstPadTemplate *t;
    GstPad *p;
    gchar *s;

    if (!e)
        return;
    CHECK(GST_IS_BASE_TRANSFORM(e), "nvreplay is a GstBaseTransform (not a source bin)");
    if (GST_IS_BASE_TRANSFORM(e)) {
        CHECK(gst_base_transform_is_in_place(GST_BASE_TRANSFORM(e)), "in place");
        CHECK(gst_base_transform_is_passthrough(GST_BASE_TRANSFORM(e)), "passthrough");
    }
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "uri") == NULL,
          "no uri property (loop source is nvreplaysrc)");
    f = gst_element_get_factory(e);
    CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
          "rank PRIMARY");
    klass = GST_ELEMENT_GET_CLASS(e);
    CHECK(g_strcmp0(gst_element_class_get_metadata(klass, GST_ELEMENT_METADATA_LONGNAME),
                    "NvReplay plugin") == 0,
          "long name");
    const char *dirs[] = {"sink", "src"};
    for (guint i = 0; i < 2; i++) {
        t = gst_element_class_get_pad_template(klass, dirs[i]);
        CHECK(t != NULL, dirs[i]);
        if (!t)
            continue;
        CHECK(GST_PAD_TEMPLATE_PRESENCE(t) == GST_PAD_ALWAYS, "ALWAYS pad");
        CHECK(GST_PAD_TEMPLATE_DIRECTION(t) == (i == 0 ? GST_PAD_SINK : GST_PAD_SRC), "direction");
        s = gst_caps_to_string(GST_PAD_TEMPLATE_CAPS(t));
        CHECK(s && strstr(s, "memory:NVMM"), "NVMM caps");
        CHECK(s && strstr(s, "NV12") && strstr(s, "RGBA") && strstr(s, "I420"),
              "NV12/RGBA/I420 caps");
        g_free(s);
        p = gst_element_get_static_pad(e, dirs[i]);
        CHECK(p != NULL, "static pad (deepstream_replay_bin ghosts it)");
        if (p)
            gst_object_unref(p);
    }
    gst_object_unref(e);
}

/* --- 2. properties ------------------------------------------------------ */

static void test_property_specs(void)
{
    GstElement *e = make_replay();
    GObjectClass *k;
    GParamSpec *ps;
    const char *strs[] = {"label-dir", "file-names", "max-frame-nums"};

    if (!e)
        return;
    k = G_OBJECT_GET_CLASS(e);
    for (guint i = 0; i < G_N_ELEMENTS(strs); i++) {
        ps = g_object_class_find_property(k, strs[i]);
        CHECK(ps && G_IS_PARAM_SPEC_STRING(ps), strs[i]);
        if (ps && G_IS_PARAM_SPEC_STRING(ps)) {
            gchar *v = (gchar *)"x";
            CHECK(G_PARAM_SPEC_STRING(ps)->default_value == NULL, "string default NULL");
            g_object_get(e, strs[i], &v, NULL);
            CHECK(v == NULL, "string initially NULL");
        }
    }
    ps = g_object_class_find_property(k, "label-width");
    CHECK(ps && G_IS_PARAM_SPEC_UINT(ps) && G_PARAM_SPEC_UINT(ps)->default_value == 1920,
          "label-width uint default 1920");
    ps = g_object_class_find_property(k, "label-height");
    CHECK(ps && G_IS_PARAM_SPEC_UINT(ps) && G_PARAM_SPEC_UINT(ps)->default_value == 1080,
          "label-height uint default 1080");
    ps = g_object_class_find_property(k, "interval");
    CHECK(ps && G_IS_PARAM_SPEC_UINT(ps), "interval uint");
    if (ps && G_IS_PARAM_SPEC_UINT(ps)) {
        CHECK(G_PARAM_SPEC_UINT(ps)->minimum == 0 && G_PARAM_SPEC_UINT(ps)->maximum == 32,
              "interval range 0..32");
        CHECK(G_PARAM_SPEC_UINT(ps)->default_value == 1, "interval default 1");
    }
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_replay();
    gchar *dir = NULL, *names = NULL, *mf = NULL;
    guint w = 0, h = 0, iv = 0;

    if (!e)
        return;
    g_object_set(e, "label-dir", "/tmp/labels/", "file-names", "a.txt;b/c.txt", "max-frame-nums",
                 "100;;7", "label-width", 1280u, "label-height", 720u, "interval", 3u, NULL);
    g_object_get(e, "label-dir", &dir, "file-names", &names, "max-frame-nums", &mf, "label-width",
                 &w, "label-height", &h, "interval", &iv, NULL);
    CHECK(g_strcmp0(dir, "/tmp/labels/") == 0, "label-dir roundtrip");
    CHECK(g_strcmp0(names, "a.txt;b/c.txt") == 0, "file-names roundtrip");
    CHECK(g_strcmp0(mf, "100;;7") == 0, "max-frame-nums roundtrip");
    CHECK(w == 1280 && h == 720 && iv == 3, "uint roundtrip");
    g_free(dir);
    g_free(names);
    g_free(mf);
    gst_object_unref(e);
}

/* --- 3..6. label load + object meta ------------------------------------- */

static void check_obj(NvDsObjectMeta *o, float l, float t, float w, float h, const char *what)
{
    CHECK(o != NULL, what);
    if (!o)
        return;
    CHECK(NEAR(o->rect_params.left, l) && NEAR(o->rect_params.top, t) &&
              NEAR(o->rect_params.width, w) && NEAR(o->rect_params.height, h),
          "rect scaled by frame size / label size");
    CHECK(o->class_id == 1, "class_id 1");
    CHECK(g_strcmp0(o->obj_label, "Person") == 0, "obj_label Person");
    CHECK(o->object_id == UNTRACKED_OBJECT_ID, "UNTRACKED_OBJECT_ID");
    CHECK(o->unique_component_id == 15, "unique_component_id 15");
    CHECK(o->rect_params.border_width == 3, "border width 3");
    CHECK(NEAR(o->rect_params.border_color.red, 1) && NEAR(o->rect_params.border_color.green, 0) &&
              NEAR(o->rect_params.border_color.blue, 0) &&
              NEAR(o->rect_params.border_color.alpha, 1),
          "red border");
    CHECK(o->rect_params.has_bg_color == 0, "no bg fill");
    CHECK(g_strcmp0(o->text_params.display_text, "Person") == 0, "display_text Person");
    CHECK(o->text_params.x_offset == (unsigned)l, "text x at left");
    if (t >= 10)
        CHECK(o->text_params.y_offset == (unsigned)(t - 10), "text y 10 px above top");
    CHECK(o->text_params.set_bg_clr == 1, "text bg on");
}

static void test_labels_attached(const char *caps)
{
    GstElement *e = make_configured(NULL, 0);
    GstHarness *h;
    GstBuffer *out;
    NvDsBatchMeta *b;
    NvDsFrameMeta *f0, *f1;
    const FrameSpec batch[] = {{0, 0}, {1, 1}};

    if (!e)
        return;
    h = harness_for(e, caps);
    if (!h) {
        gst_object_unref(e);
        return;
    }
    out = push_pull(h, batch, 2);
    b = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(b != NULL, "batch meta survives");
    f0 = frame_at(b, 0);
    f1 = frame_at(b, 1);
    CHECK(n_objs(f0) == 2, "stream0 frame_num 0 -> label frame 1: two boxes");
    CHECK(f0 && f0->bInferDone, "bInferDone set");
    /* 960x540 frame, 1920x1080 labels -> scale 0.5 */
    check_obj(obj_with_conf(f0, 0.9f), 50, 100, 25, 40, "box conf 0.9");
    check_obj(obj_with_conf(f0, 0.5f), 5, 10, 15, 20, "box conf 0.5");
    CHECK(n_objs(f1) == 1, "stream1 frame_num 1 -> label frame 2: one box");
    check_obj(obj_with_conf(f1, 0.8f), 480, 270, 48, 27, "nested-path box conf 0.8");
    CHECK(f1 && f1->bInferDone, "bInferDone set (stream1)");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_wrap_and_gaps(void)
{
    GstElement *e = make_configured(NULL, 0);
    GstHarness *h;
    GstBuffer *out;
    NvDsBatchMeta *b;

    if (!e)
        return;
    h = harness_for(e, CAPS_960);
    if (!h) {
        gst_object_unref(e);
        return;
    }
    /* stream0 max frame defaults to 3 (highest frame in file). */
    const FrameSpec a[] = {{0, 1}, {0, 2}, {0, 3}, {0, 5}};
    out = push_pull(h, a, 4);
    b = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(n_objs(frame_at(b, 0)) == 0, "label frame 2 has no boxes");
    CHECK(frame_at(b, 0) && frame_at(b, 0)->bInferDone, "empty label frame still bInferDone");
    CHECK(n_objs(frame_at(b, 1)) == 1, "label frame 3 has the 10-column gt box");
    check_obj(obj_with_conf(frame_at(b, 1), 0.7f), 0, 0, 96, 54, "gt line box");
    CHECK(n_objs(frame_at(b, 2)) == 2, "frame_num 3 wraps to label frame 1");
    CHECK(n_objs(frame_at(b, 3)) == 1, "frame_num 5 wraps to label frame 3");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_max_frame_nums_override(void)
{
    GstElement *e = make_configured("2;", 0);
    GstHarness *h;
    GstBuffer *out;
    NvDsBatchMeta *b;

    if (!e)
        return;
    h = harness_for(e, CAPS_960);
    if (!h) {
        gst_object_unref(e);
        return;
    }
    /* stream0 max 2: frame_num 2 -> label frame 1 (two boxes), not frame 3.
     * stream1 entry empty -> default 2: frame_num 3 -> label frame 2. */
    const FrameSpec a[] = {{0, 2}, {1, 3}};
    out = push_pull(h, a, 2);
    b = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(n_objs(frame_at(b, 0)) == 2, "max-frame-nums overrides stream0");
    CHECK(n_objs(frame_at(b, 1)) == 1, "empty max-frame-nums entry keeps file default");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_max_frame_nums_beyond_file(void)
{
    GstElement *e = make_configured("6;2", 0);
    GstHarness *h;
    GstBuffer *out;
    NvDsBatchMeta *b;

    if (!e)
        return;
    h = harness_for(e, CAPS_960);
    if (!h) {
        gst_object_unref(e);
        return;
    }
    /* frame_num 4 -> label frame 5, past the end of the file: no boxes. */
    const FrameSpec a[] = {{0, 4}, {0, 6}};
    out = push_pull(h, a, 2);
    b = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(n_objs(frame_at(b, 0)) == 0, "label frame past file end has no boxes");
    CHECK(frame_at(b, 0) && frame_at(b, 0)->bInferDone, "past-end frame still bInferDone");
    CHECK(n_objs(frame_at(b, 1)) == 2, "frame_num 6 wraps to label frame 1 with max 6");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_unknown_pad_index_skipped(void)
{
    GstElement *e = make_configured(NULL, 0);
    GstHarness *h;
    GstBuffer *out;
    NvDsBatchMeta *b;

    if (!e)
        return;
    h = harness_for(e, CAPS_960);
    if (!h) {
        gst_object_unref(e);
        return;
    }
    const FrameSpec a[] = {{5, 0}, {0, 0}};
    out = push_pull(h, a, 2);
    b = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(n_objs(frame_at(b, 0)) == 0, "pad_index without label file is skipped");
    CHECK(n_objs(frame_at(b, 1)) == 2, "other frames in the batch still labelled");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);
}

/* --- 7. interval --------------------------------------------------------- */

static void run_interval(GstElement *e, guint batches, const gboolean *want)
{
    GstHarness *h = harness_for(e, CAPS_960);
    if (!h) {
        gst_object_unref(e);
        return;
    }
    for (guint i = 0; i < batches; i++) {
        const FrameSpec a[] = {{0, 0}};
        GstBuffer *out = push_pull(h, a, 1);
        NvDsFrameMeta *f = frame_at(out ? gst_buffer_get_nvds_batch_meta(out) : NULL, 0);
        gchar *msg = g_strdup_printf("batch %u labelled=%d", i, want[i]);
        CHECK(f && (n_objs(f) == (want[i] ? 2u : 0u)) && (!!f->bInferDone == !!want[i]), msg);
        g_free(msg);
        if (out)
            gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_interval(void)
{
    const gboolean every[] = {TRUE, TRUE, TRUE};
    const gboolean skip1[] = {TRUE, FALSE, TRUE, FALSE, TRUE};
    const gboolean skip2[] = {TRUE, FALSE, FALSE, TRUE, FALSE, FALSE, TRUE};
    GstElement *e;

    e = make_configured(NULL, 0);
    if (e)
        run_interval(e, G_N_ELEMENTS(every), every);
    e = make_configured(NULL, 2);
    if (e)
        run_interval(e, G_N_ELEMENTS(skip2), skip2);
    /* default interval is 1 */
    e = make_replay();
    if (e) {
        g_object_set(e, "label-dir", g_dir, "file-names", "s0.txt;sub/s1/det.txt", NULL);
        run_interval(e, G_N_ELEMENTS(skip1), skip1);
    }
}

/* --- 8. errors ----------------------------------------------------------- */

static gboolean start_posts_stream_error(GstElement *e)
{
    GstBus *bus = gst_bus_new();
    GstMessage *m;
    gboolean got = FALSE;

    gst_element_set_bus(e, bus);
    gst_element_set_state(e, GST_STATE_PAUSED);
    while ((m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR))) {
        GError *err = NULL;
        gst_message_parse_error(m, &err, NULL);
        if (err && err->domain == GST_STREAM_ERROR)
            got = TRUE;
        g_clear_error(&err);
        gst_message_unref(m);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_element_set_bus(e, NULL);
    gst_object_unref(bus);
    return got;
}

static void test_errors(void)
{
    GstElement *e;

    e = make_replay();
    if (e) {
        g_object_set(e, "label-dir", g_dir, "file-names", "s0.txt;missing.txt", NULL);
        CHECK(start_posts_stream_error(e), "missing label file -> stream error");
        gst_object_unref(e);
    }
    /* label-dir is concatenated, not joined: no separator is inserted. */
    e = make_replay();
    if (e) {
        g_object_set(e, "label-dir", g_dir_raw, "file-names", "s0.txt", NULL);
        CHECK(start_posts_stream_error(e), "label-dir without trailing '/' is concatenated");
        gst_object_unref(e);
    }
    e = make_replay();
    if (e) {
        write_file("bad.txt", "0,-1,1,2,3,4,0.5\n");
        g_object_set(e, "label-dir", g_dir, "file-names", "bad.txt", NULL);
        CHECK(start_posts_stream_error(e), "frame number < 1 -> stream error");
        gst_object_unref(e);
    }
    e = make_replay();
    if (e) {
        write_file("bad_frame.txt", "notanint,-1,1,2,3,4,0.5\n");
        g_object_set(e, "label-dir", g_dir, "file-names", "bad_frame.txt", NULL);
        CHECK(start_posts_stream_error(e), "non-numeric frame number -> stream error");
        gst_object_unref(e);
    }
    e = make_replay();
    if (e) {
        write_file("bad_float.txt", "1,-1,xyz,2,3,4,0.5\n");
        g_object_set(e, "label-dir", g_dir, "file-names", "bad_float.txt", NULL);
        CHECK(start_posts_stream_error(e), "non-numeric box field -> stream error");
        gst_object_unref(e);
    }
    e = make_replay();
    if (e) {
        g_object_set(e, "label-dir", g_dir, "file-names", "sub", NULL);
        CHECK(start_posts_stream_error(e), "directory path as label file -> stream error");
        gst_object_unref(e);
    }
    e = make_replay();
    if (e) {
        g_object_set(e, "label-dir", g_dir, "file-names", "", NULL);
        CHECK(start_posts_stream_error(e), "empty file-names -> stream error");
        gst_object_unref(e);
    }
    e = make_replay();
    if (e) {
        g_object_set(e, "label-dir", g_dir, "file-names", "s0.txt;", "max-frame-nums", "abc", NULL);
        CHECK(start_posts_stream_error(e), "invalid max-frame-nums -> stream error");
        gst_object_unref(e);
    }
    /* Trailing semicolon in file-names produces no empty trailing stream entry. */
    e = make_replay();
    if (e) {
        g_object_set(e, "label-dir", g_dir, "file-names", "s0.txt;", "interval", 0u, NULL);
        GstHarness *h = harness_for(e, CAPS_960);
        if (h) {
            const FrameSpec a[] = {{0, 0}};
            GstBuffer *out = push_pull(h, a, 1);
            NvDsBatchMeta *b = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
            CHECK(n_objs(frame_at(b, 0)) == 2, "trailing semicolon loads stream 0");
            if (out)
                gst_buffer_unref(out);
            gst_harness_teardown(h);
        }
        gst_object_unref(e);
    }
    e = make_replay();
    if (e) {
        CHECK(start_posts_stream_error(e), "no label-dir / file-names -> stream error, no crash");
        gst_object_unref(e);
    }
    e = make_configured(NULL, 0);
    if (e) {
        GstHarness *h = harness_for(e, CAPS_960);
        if (h) {
            GstBuffer *plain = gst_buffer_new_allocate(NULL, 960 * 540 * 4, NULL);
            CHECK(gst_harness_push(h, plain) == GST_FLOW_ERROR, "no NvDsBatchMeta -> flow error");
            gst_harness_teardown(h);
        }
        gst_object_unref(e);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_replay_register(NULL), "register nvreplay");

    g_dir_raw = g_dir_make_tmp("nvreplay-labels-XXXXXX", NULL);
    CHECK(g_dir_raw != NULL, "tmp dir");
    if (!g_dir_raw)
        return 1;
    g_dir = g_strconcat(g_dir_raw, "/", NULL);
    write_file("s0.txt", k_s0);
    write_file("sub/s1/det.txt", k_s1);

    test_type_pads_caps();
    test_property_specs();
    test_property_roundtrip();
    test_labels_attached(CAPS_960);
    test_labels_attached(CAPS_NVMM_960);
    test_wrap_and_gaps();
    test_max_frame_nums_override();
    test_max_frame_nums_beyond_file();
    test_unknown_pad_index_skipped();
    test_interval();
    test_errors();

    {
        const char *files[] = {"s0.txt",        "sub/s1/det.txt", "bad.txt", "bad_frame.txt",
                               "bad_float.txt", "sub/s1",         "sub"};
        for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
            gchar *p = g_build_filename(g_dir_raw, files[i], NULL);
            g_remove(p);
            g_free(p);
        }
        g_rmdir(g_dir_raw);
    }
    g_free(g_dir);
    g_free(g_dir_raw);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvreplay contract ok\n");
    return 0;
}
