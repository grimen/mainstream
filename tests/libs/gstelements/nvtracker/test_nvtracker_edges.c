/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvtracker edge contracts, from the open DS 9.1 gstnvtracker.cpp property
 * table (operate-on-class-ids, sub-batches, ll-config-file lists, ll-lib-file),
 * includes/nvdstracker.h (NvMOT_Init/Process/UpdateParams results,
 * associatedObjectIn, bbox3DWorld, ptWorldFeet), includes/nvdsmeta.h
 * (UNTRACKED_OBJECT_ID, NVDS_OBJ_WORLD_FOOT_LOCATION, NVDS_OBJ_3D_META,
 * text_params.display_text) and includes/gst-nvevent.h stream events.
 *
 * The NvMOT stand-in (nvmot_subbatch_mock.cpp) reads words in its config path:
 * "init-fail", "process-fail", "world", "unassociated".
 */
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <glib/gstdio.h>

#include "gst-nvdscustomevent.h"
#include "gst-nvevent.h"
#include "gstnvdsmeta.h"
#include "gstnvtracker.h"
#include "nvds_tracker_meta.h"

#ifndef NVMOT_MOCK_SO
#define NVMOT_MOCK_SO ""
#endif
#ifndef NVMOT_MASK_CONSUMER_SO
#define NVMOT_MASK_CONSUMER_SO ""
#endif
#ifndef NVTRACKER_PLUGIN_SO
#define NVTRACKER_PLUGIN_SO ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define CAPS64 "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1"

typedef struct {
    guint pad;
    guint source;
    gint class_id;
    float left, top, width, height;
    guint src_w, src_h, pipe_w, pipe_h;
    const char *text;
} FrameSpec;

static FrameSpec frame_spec(guint pad, guint source)
{
    FrameSpec f = {pad, source, 0, 8.f, 8.f, 16.f, 16.f, 64, 64, 64, 64, NULL};
    return f;
}

static GstBuffer *make_batch(const FrameSpec *specs, guint count)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 64 * 64 * 4, NULL);
    NvDsBatchMeta *batch = nvds_create_batch_meta(count ? count : 1);
    for (guint i = 0; i < count; ++i) {
        const FrameSpec *s = &specs[i];
        NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(batch);
        f->pad_index = s->pad;
        f->source_id = s->source;
        f->batch_id = i;
        f->source_frame_width = s->src_w;
        f->source_frame_height = s->src_h;
        f->pipeline_width = s->pipe_w;
        f->pipeline_height = s->pipe_h;
        f->bInferDone = TRUE;
        nvds_add_frame_meta_to_batch(batch, f);
        NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(batch);
        o->class_id = s->class_id;
        o->object_id = UNTRACKED_OBJECT_ID;
        o->rect_params.left = s->left;
        o->rect_params.top = s->top;
        o->rect_params.width = s->width;
        o->rect_params.height = s->height;
        if (s->text)
            o->text_params.display_text = g_strdup(s->text);
        nvds_add_obj_meta_to_frame(f, o, NULL);
    }
    CHECK(gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                   nvds_batch_meta_release_func) != NULL,
          "attach batch meta");
    return buf;
}

static NvDsObjectMeta *nth_object(GstBuffer *buf, guint n)
{
    NvDsBatchMeta *b = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    guint i = 0;
    for (NvDsFrameMetaList *l = b ? b->frame_meta_list : NULL; l; l = l->next, ++i) {
        NvDsFrameMeta *f = l->data;
        if (i == n)
            return f->obj_meta_list ? f->obj_meta_list->data : NULL;
    }
    return NULL;
}

static GstHarness *open_harness(GstElement *e)
{
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, CAPS64, CAPS64);
    return h;
}

/* Pushes one batch and records each frame's first object_id. */
static void push_ids(GstHarness *h, const FrameSpec *specs, guint count, guint64 *ids)
{
    CHECK(gst_harness_push(h, make_batch(specs, count)) == GST_FLOW_OK, "push batch");
    GstBuffer *out = gst_harness_try_pull(h);
    CHECK(out != NULL, "pull batch");
    for (guint i = 0; i < count; ++i) {
        NvDsObjectMeta *o = out ? nth_object(out, i) : NULL;
        ids[i] = o ? o->object_id : UNTRACKED_OBJECT_ID;
    }
    if (out)
        gst_buffer_unref(out);
}

static GstElement *make_tr(const char *lib, const char *cfg, const char *sub)
{
    GstElement *e = gst_element_factory_make("nvtracker", NULL);
    CHECK(e != NULL, "factory nvtracker");
    if (!e)
        return NULL;
    g_object_set(e, "tracker-width", 64, "tracker-height", 64, NULL);
    if (lib)
        g_object_set(e, "ll-lib-file", lib, NULL);
    if (cfg)
        g_object_set(e, "ll-config-file", cfg, NULL);
    if (sub)
        g_object_set(e, "sub-batches", sub, NULL);
    return e;
}

static guint64 track_one(GstElement *e, const FrameSpec *spec)
{
    guint64 id = UNTRACKED_OBJECT_ID;
    GstHarness *h = open_harness(e);
    push_ids(h, spec, 1, &id);
    gst_harness_teardown(h);
    return id;
}

/* operate-on-class-ids: "Semicolon separated integer array"; an empty or
 * numberless list means every class is tracked. */
static gboolean class_tracked(const char *ids, gint class_id)
{
    GstElement *e = make_tr(NULL, NULL, NULL);
    g_object_set(e, "operate-on-class-ids", ids, NULL);
    FrameSpec s = frame_spec(0, 0);
    s.class_id = class_id;
    guint64 id = track_one(e, &s);
    gst_object_unref(e);
    return id != UNTRACKED_OBJECT_ID;
}

static void test_class_id_lists(void)
{
    CHECK(class_tracked("0;2", 0), "listed class 0 tracked");
    CHECK(!class_tracked("0;2", 1), "unlisted class 1 inside list range stays untracked");
    CHECK(class_tracked("0;2", 2), "listed class 2 tracked");
    CHECK(class_tracked("1;", 1), "trailing separator keeps class 1");
    CHECK(!class_tracked("1;", 0), "trailing separator adds no class");
    CHECK(class_tracked("x", 5), "list without numbers tracks every class");
    CHECK(class_tracked("-1", 5), "only negative ids tracks every class");
    GstElement *e = make_tr(NULL, NULL, NULL);
    g_object_set(e, "operate-on-class-ids", "3", "operate-on-class-ids", "", NULL);
    FrameSpec s = frame_spec(0, 0);
    s.class_id = 1;
    CHECK(track_one(e, &s) != UNTRACKED_OBJECT_ID, "clearing the list tracks every class again");
    gst_object_unref(e);
}

/* Invalid sub-batches fall back to one context for every source. The
 * stand-in issues tracking ids context*100 + sequence slot. */
static void test_invalid_sub_batches(void)
{
    GString *many_static = g_string_new("0");
    GString *many_dynamic = g_string_new("1");
    for (guint i = 1; i <= 1024; ++i) {
        g_string_append_printf(many_static, ";%u", i);
        g_string_append(many_dynamic, ":1");
    }
    const char *specs[] = {"0,,1",
                           "0,a",
                           "99999999999999999999999;1",
                           "1:1;2",
                           "0;;1",
                           "0:1",
                           "2000:1",
                           "a:1",
                           "0;0",
                           "0,0",
                           many_static->str,
                           many_dynamic->str};
    for (guint i = 0; i < G_N_ELEMENTS(specs); ++i) {
        GstElement *e = make_tr(NVMOT_MOCK_SO, NULL, specs[i]);
        GstHarness *h = open_harness(e);
        FrameSpec f[2] = {frame_spec(0, 0), frame_spec(1, 1)};
        guint64 ids[2];
        push_ids(h, f, 2, ids);
        CHECK(ids[0] != UNTRACKED_OBJECT_ID && ids[1] != UNTRACKED_OBJECT_ID,
              "invalid sub-batches still track");
        CHECK(ids[0] / 100 == ids[1] / 100, "invalid sub-batches share one context");
        CHECK(ids[1] == ids[0] + 1, "invalid sub-batches use default sequence slots");
        gst_harness_teardown(h);
        gst_object_unref(e);
    }
    g_string_free(many_static, TRUE);
    g_string_free(many_dynamic, TRUE);
}

static void test_init_failures_are_passthrough(void)
{
    /* NvMOT_Init failure: buffers pass, objects stay untracked. */
    GstElement *e = make_tr(NVMOT_MOCK_SO, "init-fail", NULL);
    FrameSpec s = frame_spec(0, 0);
    GstHarness *h = open_harness(e);
    guint64 id;
    push_ids(h, &s, 1, &id);
    CHECK(id == UNTRACKED_OBJECT_ID, "failed default Init leaves objects untracked");
    gchar *path = NULL;
    gint fd = g_file_open_tmp("nvtracker-edges-XXXXXX", &path, NULL);
    CHECK(fd >= 0, "temp config");
    if (fd >= 0)
        close(fd);
    CHECK(g_file_set_contents(path, "probe=reload\n", -1, NULL), "config contents");
    CHECK(!gst_harness_push_event(h, gst_nvevent_nvtracker_config_update("0", path)),
          "config update without a live tracker is refused");
    gst_harness_teardown(h);
    gst_object_unref(e);

    /* customConfigFilePathSize is uint16_t: a longer path cannot be passed. */
    GString *long_path = g_string_new("/");
    while (long_path->len <= 65536)
        g_string_append(long_path, "x");
    e = make_tr(NVMOT_MOCK_SO, long_path->str, NULL);
    CHECK(track_one(e, &s) == UNTRACKED_OBJECT_ID, "oversized config path is not initialised");
    gst_object_unref(e);
    g_string_free(long_path, TRUE);

    /* One ll-config-file per sub-batch, or one for all. */
    e = make_tr(NVMOT_MOCK_SO, "a;b;c", "0;1");
    CHECK(track_one(e, &s) == UNTRACKED_OBJECT_ID, "config count mismatch is passthrough");
    gst_object_unref(e);
    e = make_tr(NVMOT_MOCK_SO, "ok;init-fail", "0;1");
    CHECK(track_one(e, &s) == UNTRACKED_OBJECT_ID, "failed sub-batch Init is passthrough");
    gst_object_unref(e);

    e = make_tr(NVMOT_MOCK_SO, "a;b", "0;1");
    h = open_harness(e);
    FrameSpec two[2] = {frame_spec(0, 0), frame_spec(1, 1)};
    guint64 ids[2];
    push_ids(h, two, 2, ids);
    CHECK(ids[0] != UNTRACKED_OBJECT_ID && ids[1] != UNTRACKED_OBJECT_ID,
          "per-sub-batch config list tracks");
    gst_harness_teardown(h);
    gst_object_unref(e);
    e = make_tr(NVMOT_MOCK_SO, "shared", "0;1");
    h = open_harness(e);
    push_ids(h, two, 2, ids);
    CHECK(ids[0] / 100 != ids[1] / 100, "one config path serves every sub-batch context");
    /* NvMOT_UpdateParams failure refuses the event. */
    CHECK(g_file_set_contents(path, "not-the-probe\n", -1, NULL), "bad config contents");
    CHECK(!gst_harness_push_event(h, gst_nvevent_nvtracker_config_update("1", path)),
          "rejected NvMOT_UpdateParams refuses the event");
    gst_harness_teardown(h);
    gst_object_unref(e);
    g_unlink(path);
    g_free(path);
}

static void test_library_without_nvmot_symbols(void)
{
    /* A loadable library without NvMOT_* entry points uses the built-in tracker. */
    GstElement *e = make_tr("libm.so.6", NULL, NULL);
    FrameSpec s = frame_spec(0, 0);
    CHECK(track_one(e, &s) != UNTRACKED_OBJECT_ID, "built-in tracker replaces symbol-less library");
    gst_object_unref(e);
}

static void test_slot_exhaustion(void)
{
    /* Dynamic "1:1" has two slots: a third live source is not tracked. */
    GstElement *e = make_tr(NVMOT_MOCK_SO, NULL, "1:1");
    GstHarness *h = open_harness(e);
    FrameSpec three[3] = {frame_spec(0, 0), frame_spec(1, 1), frame_spec(2, 2)};
    guint64 ids[33];
    push_ids(h, three, 3, ids);
    CHECK(ids[0] != UNTRACKED_OBJECT_ID && ids[1] != UNTRACKED_OBJECT_ID, "two slots tracked");
    CHECK(ids[2] == UNTRACKED_OBJECT_ID, "source beyond dynamic capacity stays untracked");
    gst_harness_teardown(h);
    gst_object_unref(e);

    /* Dynamic "2:1" has three slots: three live sources are all tracked. */
    e = make_tr(NVMOT_MOCK_SO, NULL, "2:1");
    h = open_harness(e);
    push_ids(h, three, 3, ids);
    CHECK(ids[0] != UNTRACKED_OBJECT_ID && ids[1] != UNTRACKED_OBJECT_ID &&
              ids[2] != UNTRACKED_OBJECT_ID,
          "every dynamic slot takes a source");
    gst_harness_teardown(h);
    gst_object_unref(e);

    /* The default context has 32 sequence slots. */
    e = make_tr(NVMOT_MOCK_SO, NULL, NULL);
    h = open_harness(e);
    FrameSpec many[33];
    for (guint i = 0; i < 33; ++i)
        many[i] = frame_spec(100 + i, 100 + i);
    push_ids(h, many, 33, ids);
    CHECK(ids[31] != UNTRACKED_OBJECT_ID, "32nd default source tracked");
    CHECK(ids[32] == UNTRACKED_OBJECT_ID, "33rd default source stays untracked");
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_default_context_stream_events(void)
{
    GstElement *e = make_tr(NVMOT_MOCK_SO, NULL, NULL);
    GstHarness *h = open_harness(e);
    FrameSpec a = frame_spec(10, 100);
    guint64 first, again, moved, reused;
    push_ids(h, &a, 1, &first);
    CHECK(first != UNTRACKED_OBJECT_ID, "default source tracked");
    /* A pad that now carries another camera resets the old NvMOT stream; the
     * stand-in refuses a slot whose stream changes without a reset. */
    a.source = 200;
    push_ids(h, &a, 1, &moved);
    CHECK(moved == first, "pad keeps its slot after its stream id changes");
    a.source = 200;
    push_ids(h, &a, 1, &again);
    CHECK(again == first, "same stream keeps tracking");
    CHECK(gst_harness_push_event(h, gst_nvevent_new_stream_eos(77)),
          "EOS for an unknown source is forwarded");
    CHECK(gst_harness_push_event(h, gst_nvevent_new_pad_deleted(10)), "pad deletion forwarded");
    FrameSpec b = frame_spec(11, 300);
    push_ids(h, &b, 1, &reused);
    CHECK(reused == first, "deleted pad frees its default sequence slot");
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_frame_size_precedence(void)
{
    /* Clip to source size, else pipeline size, else negotiated caps. */
    FrameSpec s = frame_spec(0, 0);
    s.left = 40.f;
    s.width = 50.f;
    s.src_w = s.src_h = 0;
    s.pipe_w = s.pipe_h = 48;
    GstElement *e = make_tr(NVMOT_MOCK_SO, NULL, NULL);
    GstHarness *h = open_harness(e);
    CHECK(gst_harness_push(h, make_batch(&s, 1)) == GST_FLOW_OK, "push pipeline-size frame");
    GstBuffer *out = gst_harness_try_pull(h);
    NvDsObjectMeta *o = nth_object(out, 0);
    CHECK(o && o->rect_params.width > 7.9f && o->rect_params.width < 8.1f,
          "pipeline size bounds the tracked box");
    if (out)
        gst_buffer_unref(out);
    s.pipe_w = s.pipe_h = 0;
    CHECK(gst_harness_push(h, make_batch(&s, 1)) == GST_FLOW_OK, "push caps-size frame");
    out = gst_harness_try_pull(h);
    o = nth_object(out, 0);
    CHECK(o && o->rect_params.width > 23.9f && o->rect_params.width < 24.1f,
          "negotiated caps bound the tracked box");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);

    /* Without caps or frame sizes the tracker size is the frame size. */
    e = make_tr(NVMOT_MOCK_SO, NULL, NULL);
    g_object_set(e, "tracker-width", 56, "tracker-height", 56, NULL);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_GET_CLASS(e);
    CHECK(bt->start(GST_BASE_TRANSFORM(e)), "start without caps");
    GstBuffer *buf = make_batch(&s, 1);
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK, "transform without caps");
    o = nth_object(buf, 0);
    CHECK(o && o->rect_params.width > 15.9f && o->rect_params.width < 16.1f,
          "tracker size bounds the tracked box");
    gst_buffer_unref(buf);
    /* Sizes known to nobody fall back to one pixel; the box is not clipped. */
    g_object_set(e, "tracker-width", 0, "tracker-height", 0, NULL);
    buf = make_batch(&s, 1);
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK, "transform without size");
    o = nth_object(buf, 0);
    CHECK(o && o->object_id != UNTRACKED_OBJECT_ID, "unsized frame still tracked");
    gst_buffer_unref(buf);
    /* No batch meta: the buffer passes untouched. */
    buf = gst_buffer_new_allocate(NULL, 16, NULL);
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK, "buffer without meta");
    gst_buffer_unref(buf);
    /* A batch without frames is a no-op. */
    buf = make_batch(NULL, 0);
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK, "empty batch");
    gst_buffer_unref(buf);
    CHECK(bt->stop(GST_BASE_TRANSFORM(e)), "stop");
    gst_object_unref(e);
}

static void test_clip_to_frame(void)
{
    FrameSpec s = frame_spec(0, 0);
    s.left = -4.f;
    s.top = -6.f;
    s.width = 80.f;
    s.height = 90.f;
    GstElement *e = make_tr(NVMOT_MOCK_SO, NULL, NULL);
    GstHarness *h = open_harness(e);
    CHECK(gst_harness_push(h, make_batch(&s, 1)) == GST_FLOW_OK, "push oversized box");
    GstBuffer *out = gst_harness_try_pull(h);
    NvDsObjectMeta *o = nth_object(out, 0);
    CHECK(o != NULL, "oversized object");
    if (o) {
        CHECK(o->rect_params.left == 0.f && o->rect_params.top == 0.f, "box clipped at origin");
        CHECK(o->rect_params.width == 64.f && o->rect_params.height == 64.f,
              "box clipped to frame size");
        CHECK(o->tracker_bbox_info.org_bbox_coords.left == -4.f &&
                  o->tracker_bbox_info.org_bbox_coords.width == 80.f,
              "tracker_bbox_info keeps the unclipped box");
    }
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_process_results(void)
{
    FrameSpec s = frame_spec(0, 0);
    GstElement *e = make_tr(NVMOT_MOCK_SO, "process-fail", NULL);
    CHECK(track_one(e, &s) == UNTRACKED_OBJECT_ID, "failed NvMOT_Process leaves objects untracked");
    gst_object_unref(e);

    /* Output objects without associatedObjectIn have no detector meta to update. */
    e = make_tr(NVMOT_MOCK_SO, "unassociated", NULL);
    CHECK(track_one(e, &s) != UNTRACKED_OBJECT_ID, "associated object still tracked");
    gst_object_unref(e);

    /* display-tracking-id appends the id to existing display text. */
    e = make_tr(NVMOT_MOCK_SO, NULL, NULL);
    s.text = "car";
    GstHarness *h = open_harness(e);
    CHECK(gst_harness_push(h, make_batch(&s, 1)) == GST_FLOW_OK, "push labelled object");
    GstBuffer *out = gst_harness_try_pull(h);
    NvDsObjectMeta *o = nth_object(out, 0);
    if (o) {
        gchar *want = g_strdup_printf("car %lu", (unsigned long)o->object_id);
        CHECK(o->text_params.display_text && strcmp(o->text_params.display_text, want) == 0,
              "display text gains the tracking id");
        g_free(want);
    }
    else {
        CHECK(0, "labelled object");
    }
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);

    /* A mask the tracker size cannot describe (2^32 elements) is not offered;
     * a library that needs one fails Process and objects stay untracked. */
    if (NVMOT_MASK_CONSUMER_SO[0]) {
        e = make_tr(NVMOT_MASK_CONSUMER_SO, NULL, NULL);
        g_object_set(e, "tracker-width", 65536, "tracker-height", 65536, NULL);
        CHECK(track_one(e, &s) == UNTRACKED_OBJECT_ID, "unrepresentable mask size fails closed");
        gst_object_unref(e);
    }
}

static NvDsUserMeta *find_user_meta(NvDsObjectMeta *o, NvDsMetaType type)
{
    for (NvDsUserMetaList *l = o ? o->obj_user_meta_list : NULL; l; l = l->next) {
        NvDsUserMeta *um = l->data;
        if (um && um->base_meta.meta_type == type)
            return um;
    }
    return NULL;
}

static void test_world_meta(void)
{
    FrameSpec s = frame_spec(0, 0);
    GstElement *e = make_tr(NVMOT_MOCK_SO, "world", NULL);
    GstHarness *h = open_harness(e);
    CHECK(gst_harness_push(h, make_batch(&s, 1)) == GST_FLOW_OK, "push world frame");
    GstBuffer *out = gst_harness_try_pull(h);
    NvDsObjectMeta *o = nth_object(out, 0);
    NvDsUserMeta *feet = find_user_meta(o, NVDS_OBJ_WORLD_FOOT_LOCATION);
    NvDsUserMeta *box = find_user_meta(o, NVDS_OBJ_3D_META);
    CHECK(feet && feet->user_meta_data && ((float *)feet->user_meta_data)[0] == 5.f &&
              ((float *)feet->user_meta_data)[1] == 6.f,
          "world foot location attached");
    CHECK(box && box->user_meta_data && ((NvDsObj3DBbox *)box->user_meta_data)->xLen == 2.f &&
              ((NvDsObj3DBbox *)box->user_meta_data)->zLen == 4.f,
          "3D world box attached");
    if (out && feet && box) {
        /* Buffer copies deep-copy both payloads. */
        GstBuffer *copy = gst_buffer_copy(out);
        NvDsObjectMeta *co = nth_object(copy, 0);
        NvDsUserMeta *cf = find_user_meta(co, NVDS_OBJ_WORLD_FOOT_LOCATION);
        NvDsUserMeta *cb = find_user_meta(co, NVDS_OBJ_3D_META);
        CHECK(cf && cf->user_meta_data && cf->user_meta_data != feet->user_meta_data &&
                  ((float *)cf->user_meta_data)[1] == 6.f,
              "foot location copied");
        CHECK(cb && cb->user_meta_data && cb->user_meta_data != box->user_meta_data &&
                  ((NvDsObj3DBbox *)cb->user_meta_data)->yLen == 3.f,
              "3D box copied");
        gst_buffer_unref(copy);
        /* A payload already released downstream copies as nothing. */
        {
            feet->base_meta.release_func(feet, NULL);
            box->base_meta.release_func(box, NULL);
            CHECK(feet->user_meta_data == NULL && box->user_meta_data == NULL,
                  "release clears the payload");
            copy = gst_buffer_copy(out);
            co = nth_object(copy, 0);
            cf = find_user_meta(co, NVDS_OBJ_WORLD_FOOT_LOCATION);
            cb = find_user_meta(co, NVDS_OBJ_3D_META);
            CHECK(cf && !cf->user_meta_data && cb && !cb->user_meta_data,
                  "released payloads copy as empty");
            gst_buffer_unref(copy);
            CHECK(feet->base_meta.copy_func(NULL, NULL) == NULL &&
                      box->base_meta.copy_func(NULL, NULL) == NULL,
                  "copying no meta gives nothing");
            feet->base_meta.release_func(NULL, NULL);
            box->base_meta.release_func(NULL, NULL);
        }
    }
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(e);
}

/* Peer events and metadata: a pad-deleted event may name its source as
 * "source_id", carry no structure at all, and batch meta lists may hold
 * empty entries. None of these may stop tracking. */
static GstBuffer *batch_with_holes(const FrameSpec *s)
{
    GstBuffer *buf = make_batch(s, 1);
    NvDsBatchMeta *b = gst_buffer_get_nvds_batch_meta(buf);
    NvDsFrameMeta *f = b->frame_meta_list->data;
    b->frame_meta_list = g_list_append(b->frame_meta_list, NULL);
    f->obj_meta_list = g_list_prepend(f->obj_meta_list, NULL);
    return buf;
}

static guint64 push_with_holes(GstHarness *h, const FrameSpec *s)
{
    CHECK(gst_harness_push(h, batch_with_holes(s)) == GST_FLOW_OK, "push batch with holes");
    GstBuffer *out = gst_harness_try_pull(h);
    guint64 id = UNTRACKED_OBJECT_ID;
    NvDsBatchMeta *b = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    if (b) {
        b->frame_meta_list = g_list_remove(b->frame_meta_list, NULL);
        NvDsFrameMeta *f = b->frame_meta_list->data;
        f->obj_meta_list = g_list_remove(f->obj_meta_list, NULL);
        NvDsObjectMeta *o = f->obj_meta_list ? f->obj_meta_list->data : NULL;
        id = o ? o->object_id : UNTRACKED_OBJECT_ID;
    }
    if (out)
        gst_buffer_unref(out);
    return id;
}

static void test_peer_input_edges(void)
{
    const char *subs[2] = {NULL, "1:1"};
    for (int k = 0; k < 2; ++k) {
        GstElement *e = make_tr(NVMOT_MOCK_SO, NULL, subs[k]);
        GstHarness *h = open_harness(e);
        FrameSpec a = frame_spec(10, 100);
        guint64 first = push_with_holes(h, &a);
        CHECK(first != UNTRACKED_OBJECT_ID, "empty list entries are skipped");
        FrameSpec c = frame_spec(13, 500);
        guint64 other = UNTRACKED_OBJECT_ID;
        if (k) {
            push_ids(h, &c, 1, &other);
            CHECK(other != UNTRACKED_OBJECT_ID, "second dynamic slot taken");
        }
        CHECK(gst_harness_push_event(
                  h, gst_event_new_custom((GstEventType)GST_NVEVENT_PAD_DELETED, NULL)),
              "pad deletion without a structure is forwarded");
        CHECK(gst_harness_push_event(
                  h, gst_event_new_custom(
                         (GstEventType)GST_NVEVENT_PAD_DELETED,
                         gst_structure_new("nv-pad-deleted", "source_id", G_TYPE_UINT, 10u, NULL))),
              "pad deletion naming source_id is forwarded");
        guint64 ids[2];
        FrameSpec two[2] = {frame_spec(11, 300), c};
        push_ids(h, two, k ? 2 : 1, ids);
        if (k)
            CHECK(ids[0] != UNTRACKED_OBJECT_ID && ids[1] == other,
                  "source_id freed the full sub-batch's slot");
        else
            CHECK(ids[0] == first, "source_id freed the default sequence slot");
        gst_harness_teardown(h);
        gst_object_unref(e);
    }
}

/* nvdsmeta.h does not promise that a pool acquire succeeds. The test binary
 * wraps nvds_acquire_user_meta_from_pool (linker --wrap) to refuse it. */
/* Acquires left before the pool refuses; negative means unlimited. */
static int g_user_meta_budget = -1;
NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_user_meta_budget == 0)
        return NULL;
    if (g_user_meta_budget > 0)
        g_user_meta_budget--;
    return __real_nvds_acquire_user_meta_from_pool(batch_meta);
}

/* A refused user meta leaves the object without that 3D meta; the next
 * frame attaches both again. Round 0 refuses the foot location, round 1
 * the 3D box. */
static void test_world_meta_pool_refusal(void)
{
    FrameSpec s = frame_spec(0, 0);
    GstElement *e = make_tr(NVMOT_MOCK_SO, "world", NULL);
    GstHarness *h = open_harness(e);
    for (int round = 0; round < 3; ++round) {
        g_user_meta_budget = round < 2 ? round : -1;
        CHECK(gst_harness_push(h, make_batch(&s, 1)) == GST_FLOW_OK, "push world frame");
        g_user_meta_budget = -1;
        GstBuffer *out = gst_harness_try_pull(h);
        NvDsObjectMeta *o = nth_object(out, 0);
        CHECK(o != NULL && o->object_id != UNTRACKED_OBJECT_ID, "object still tracked");
        NvDsUserMeta *feet = find_user_meta(o, NVDS_OBJ_WORLD_FOOT_LOCATION);
        NvDsUserMeta *box = find_user_meta(o, NVDS_OBJ_3D_META);
        if (round == 0)
            CHECK(!feet && !box, "refused pool attaches no 3D meta");
        else if (round == 1)
            CHECK(feet && feet->user_meta_data && !box, "refused box leaves the foot location");
        else
            CHECK(feet && feet->user_meta_data && box && box->user_meta_data,
                  "next frame attaches 3D meta again");
        if (out)
            gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static int g_invalid_warnings;
static void count_invalid(const gchar *domain, GLogLevelFlags level, const gchar *message,
                          gpointer user)
{
    (void)domain;
    (void)level;
    (void)user;
    if (message && strstr(message, "invalid property id"))
        g_invalid_warnings++;
}

static void test_invalid_property_ids(void)
{
    GstElement *e = make_tr(NULL, NULL, NULL);
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    GParamSpec *pspec = g_param_spec_uint("bogus", "bogus", "bogus", 0, 1, 0, G_PARAM_READWRITE);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    guint handler = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_invalid, NULL);
    guint gobject = g_log_set_handler("GLib-GObject", G_LOG_LEVEL_WARNING, count_invalid, NULL);
    g_invalid_warnings = 0;
    klass->set_property(G_OBJECT(e), 999, &v, pspec);
    klass->get_property(G_OBJECT(e), 999, &v, pspec);
    g_log_remove_handler(NULL, handler);
    g_log_remove_handler("GLib-GObject", gobject);
    CHECK(g_invalid_warnings == 2, "invalid property ids warn on set and get");
    g_value_unset(&v);
    g_param_spec_unref(pspec);
    gst_object_unref(e);
}

/* The plugin file registers nvtracker through GST_PLUGIN_DEFINE. */
static int run_plugin_mode(void)
{
    GError *err = NULL;
    GstPlugin *plugin = gst_plugin_load_file(NVTRACKER_PLUGIN_SO, &err);
    CHECK(plugin != NULL, "load nvtracker plugin file");
    g_clear_error(&err);
    if (plugin) {
        CHECK(strcmp(gst_plugin_get_name(plugin), "nvtracker") == 0, "plugin name");
        gst_object_unref(plugin);
    }
    GstElement *e = gst_element_factory_make("nvtracker", NULL);
    CHECK(e != NULL, "plugin provides nvtracker");
    if (e)
        gst_object_unref(e);
    return g_fail ? 1 : 0;
}

static int run_plugin_register_mode(void)
{
    void *module = dlopen(NVTRACKER_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
    CHECK(module != NULL, "open nvtracker plugin module");
    void *symbol = module ? dlsym(module, "gst_plugin_nvtracker_register") : NULL;
    CHECK(symbol != NULL, "plugin exports its static register function");
    if (symbol) {
        ((void (*)(void))symbol)();
        GstPlugin *plugin = gst_registry_find_plugin(gst_registry_get(), "nvtracker");
        CHECK(plugin != NULL, "registered plugin is in the registry");
        if (plugin)
            gst_object_unref(plugin);
        GstElement *e = gst_element_factory_make("nvtracker", NULL);
        CHECK(e != NULL, "statically registered plugin provides nvtracker");
        if (e)
            gst_object_unref(e);
    }
    return g_fail ? 1 : 0;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc > 1 && strcmp(argv[1], "plugin") == 0)
        return run_plugin_mode();
    if (argc > 1 && strcmp(argv[1], "plugin-register") == 0)
        return run_plugin_register_mode();
    CHECK(gst_nvtracker_register(NULL), "register nvtracker");
    test_class_id_lists();
    test_invalid_property_ids();
    test_library_without_nvmot_symbols();
    test_frame_size_precedence();
    test_clip_to_frame();
    if (NVMOT_MOCK_SO[0]) {
        test_invalid_sub_batches();
        test_init_failures_are_passthrough();
        test_slot_exhaustion();
        test_default_context_stream_events();
        test_process_results();
        test_world_meta();
        test_world_meta_pool_refusal();
        test_peer_input_edges();
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvtracker edges: all checks passed\n");
    return 0;
}
