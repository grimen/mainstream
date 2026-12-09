/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvtracker (packet nvtracker, Closes #74, Refs #55).
 *
 * Derived from NVIDIA DS 9.1 open gst-nvtracker/gstnvtracker.cpp GObject
 * table and includes/nvdsmeta.h (object_id / tracker_bbox_info /
 * UNTRACKED_OBJECT_ID) BEFORE implementation.
 *
 * CPU CI has no GPU tracker: property surface, dummy videotestsrc EOS, and
 * linked nvmot_iou (or dummy if ll-lib-file is missing) must pass.
 */
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <glib/gstdio.h>

#include "gstnvdsmeta.h"
#include "gst-nvdscustomevent.h"
#include "gst-nvevent.h"
#include "gstnvtracker.h"

#ifndef NVMOT_MOCK_SO
#define NVMOT_MOCK_SO ""
#endif

#ifndef NVMOT_IOU_SO
#define NVMOT_IOU_SO ""
#endif
#ifndef NVMOT_MASKTRACKER_SO
#define NVMOT_MASKTRACKER_SO ""
#endif
#ifndef NVMOT_MASK_CONSUMER_SO
#define NVMOT_MASK_CONSUMER_SO ""
#endif

uint64_t nvtracker_mask_alloc_bytes(void);

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_tr(void)
{
    GstElement *e = gst_element_factory_make("nvtracker", NULL);
    CHECK(e != NULL, "factory nvtracker");
    return e;
}

/* Exact GObject names from open gstnvtracker.cpp (DS 9.1). */
static const char *k_md_props[] = {
    "tracker-width",
    "tracker-height",
    "gpu-id",
    "ll-config-file",
    "ll-lib-file",
    "tracking-surface-type",
    "compute-hw",
    "display-tracking-id",
    "tracking-id-reset-mode",
    "input-tensor-meta",
    "tensor-meta-gie-id",
    "user-meta-pool-size",
    "sub-batches",
    "sub-batch-err-recovery-trial-cnt",
    "operate-on-class-ids",
};

static GstBuffer *alloc_frame(GstVideoFormat fmt, gint w, gint h, guint8 fill)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, fmt, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    CHECK(buf != NULL, "alloc frame");
    gst_buffer_memset(buf, 0, fill, info.size);
    return buf;
}

static NvDsObjectMeta *attach_obj(GstBuffer *buf, gint class_id, float left, float top, float width,
                                  float height)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = 64;
    frame->source_frame_height = 64;
    frame->pipeline_width = 64;
    frame->pipeline_height = 64;
    frame->bInferDone = TRUE;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->class_id = class_id;
    obj->rect_params.left = left;
    obj->rect_params.top = top;
    obj->rect_params.width = width;
    obj->rect_params.height = height;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach batch meta");
    return obj;
}

static GstBuffer *push_frame(GstElement *tr, GstBuffer *in, const char *fmt, int w, int h)
{
    char caps[192];
    g_snprintf(caps, sizeof(caps), "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1", fmt,
               w, h);
    GstHarness *harness = gst_harness_new_with_element(tr, "sink", "src");
    CHECK(harness != NULL, "harness");
    gst_harness_set_caps_str(harness, caps, caps);
    GstFlowReturn fr = gst_harness_push(harness, in);
    CHECK(fr == GST_FLOW_OK, "harness push");
    GstBuffer *out = gst_harness_try_pull(harness);
    CHECK(out != NULL, "harness pull");
    gst_harness_teardown(harness);
    return out;
}

static void wait_eos(GstElement *pipe, const char *tag, GstClockTime to)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, tag);
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, to, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg != NULL, tag);
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "%s error: %s (%s)\n", tag, e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, tag);
        }
        else {
            CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, tag);
        }
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
}

static void test_factory_name(void)
{
    GstElement *e = make_tr();
    if (!e)
        return;
    CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(e), "GstNvTracker") == 0, "GType name GstNvTracker");
    gst_object_unref(e);
}

static void test_md_property_names_present(void)
{
    GstElement *e = make_tr();
    if (!e)
        return;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    for (size_t i = 0; i < G_N_ELEMENTS(k_md_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_md_props[i]);
        CHECK(ps != NULL, k_md_props[i]);
    }
    CHECK(g_object_class_find_property(klass, "enable-batch-process") == NULL,
          "enable-batch-process absent in DS 9.1");
    CHECK(g_object_class_find_property(klass, "selective-tracking") == NULL,
          "selective-tracking is tracking-surface-type in DS 9.1");
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_tr();
    if (!e)
        return;
    guint tw = 0, th = 0, gpu = 99, surf = 99, reset = 99, gie = 99, pool = 0;
    gint compute = -1, recov = 99;
    gboolean disp = FALSE, itm = TRUE;
    gchar *llcfg = (gchar *)(gpointer)1, *lllib = (gchar *)(gpointer)1;
    gchar *sub = (gchar *)(gpointer)1, *ids = (gchar *)(gpointer)1;
    g_object_get(e, "tracker-width", &tw, "tracker-height", &th, "gpu-id", &gpu, "ll-config-file",
                 &llcfg, "ll-lib-file", &lllib, "tracking-surface-type", &surf, "compute-hw",
                 &compute, "display-tracking-id", &disp, "tracking-id-reset-mode", &reset,
                 "input-tensor-meta", &itm, "tensor-meta-gie-id", &gie, "user-meta-pool-size",
                 &pool, "sub-batches", &sub, "sub-batch-err-recovery-trial-cnt", &recov,
                 "operate-on-class-ids", &ids, NULL);
    CHECK(tw == 960, "tracker-width default 960");
    CHECK(th == 544, "tracker-height default 544");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(llcfg == NULL, "ll-config-file default NULL");
    CHECK(lllib == NULL, "ll-lib-file default NULL");
    CHECK(surf == 0, "tracking-surface-type default 0 (NONE)");
    CHECK(compute == 0, "compute-hw default 0");
    CHECK(disp == TRUE, "display-tracking-id default true");
    CHECK(reset == 1, "tracking-id-reset-mode default NewIdAfterStreamReset");
    CHECK(itm == FALSE, "input-tensor-meta default false");
    CHECK(gie == 0, "tensor-meta-gie-id default 0");
    CHECK(pool == 32, "user-meta-pool-size default 32");
    CHECK(sub == NULL || sub[0] == 0, "sub-batches default empty");
    CHECK(recov == 0, "sub-batch-err-recovery-trial-cnt default 0");
    CHECK(ids && ids[0] == 0, "operate-on-class-ids default empty");
    g_free(llcfg);
    g_free(lllib);
    g_free(sub);
    g_free(ids);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_tr();
    if (!e)
        return;
    guint tw = 0, th = 0, gpu = 0, surf = 0, reset = 0, gie = 0, pool = 0;
    gint compute = 0, recov = 0;
    gboolean disp = TRUE, itm = FALSE;
    gchar *llcfg = NULL, *lllib = NULL, *sub = NULL, *ids = NULL;
    g_object_set(e, "tracker-width", 640, "tracker-height", 384, "gpu-id", 1, "ll-config-file",
                 "/tmp/iou.yml", "ll-lib-file", "/tmp/libnvds_nvmot_iou.so",
                 "tracking-surface-type", 2, "compute-hw", 1, "display-tracking-id", FALSE,
                 "tracking-id-reset-mode", 3, "input-tensor-meta", TRUE, "tensor-meta-gie-id", 7,
                 "user-meta-pool-size", 8, "sub-batches", "0,1;2",
                 "sub-batch-err-recovery-trial-cnt", -1, "operate-on-class-ids", "1;2", NULL);
    g_object_get(e, "tracker-width", &tw, "tracker-height", &th, "gpu-id", &gpu, "ll-config-file",
                 &llcfg, "ll-lib-file", &lllib, "tracking-surface-type", &surf, "compute-hw",
                 &compute, "display-tracking-id", &disp, "tracking-id-reset-mode", &reset,
                 "input-tensor-meta", &itm, "tensor-meta-gie-id", &gie, "user-meta-pool-size",
                 &pool, "sub-batches", &sub, "sub-batch-err-recovery-trial-cnt", &recov,
                 "operate-on-class-ids", &ids, NULL);
    CHECK(tw == 640 && th == 384, "tracker size roundtrip");
    CHECK(gpu == 1, "gpu-id roundtrip");
    CHECK(llcfg && strcmp(llcfg, "/tmp/iou.yml") == 0, "ll-config-file roundtrip");
    CHECK(lllib && strcmp(lllib, "/tmp/libnvds_nvmot_iou.so") == 0, "ll-lib-file roundtrip");
    CHECK(surf == 2, "tracking-surface-type roundtrip");
    CHECK(compute == 1, "compute-hw roundtrip");
    CHECK(disp == FALSE, "display-tracking-id roundtrip");
    CHECK(reset == 3, "tracking-id-reset-mode roundtrip");
    CHECK(itm == TRUE, "input-tensor-meta roundtrip");
    CHECK(gie == 7, "tensor-meta-gie-id roundtrip");
    CHECK(pool == 8, "user-meta-pool-size roundtrip");
    CHECK(sub && strcmp(sub, "0,1;2") == 0, "sub-batches roundtrip");
    CHECK(recov == -1, "sub-batch-err-recovery-trial-cnt roundtrip");
    CHECK(ids && strstr(ids, "1") && strstr(ids, "2"), "operate-on-class-ids roundtrip");
    g_free(llcfg);
    g_free(lllib);
    g_free(sub);
    g_free(ids);
    gst_object_unref(e);
}

static void test_caps_templates(void)
{
    GstElement *e = make_tr();
    if (!e)
        return;
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    CHECK(sink != NULL, "sink pad");
    GstCaps *caps = gst_pad_get_pad_template_caps(sink);
    CHECK(caps != NULL, "sink template caps");
    gchar *s = gst_caps_to_string(caps);
    CHECK(s && strstr(s, "NV12"), "sink NV12");
    CHECK(s && strstr(s, "RGBA"), "sink RGBA");
    CHECK(s && strstr(s, "I420"), "sink I420");
    g_free(s);
    gst_caps_unref(caps);
    gst_object_unref(sink);
    gst_object_unref(e);
}

static void test_dummy_passthrough(void)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                                        "video/x-raw,format=NV12,width=160,height=120,framerate=30/"
                                        "1 ! "
                                        "nvtracker name=tracker ! fakesink sync=false",
                                        &err);
    CHECK(pipe != NULL, "parse dummy nvtracker");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "dummy nvtracker EOS", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

static void test_missing_ll_lib_still_eos(void)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch("videotestsrc num-buffers=2 pattern=ball ! "
                                        "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 "
                                        "! "
                                        "nvtracker name=tracker ll-lib-file=/no/such/nvmot.so ! "
                                        "fakesink sync=false",
                                        &err);
    CHECK(pipe != NULL, "parse missing ll-lib-file");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "missing ll-lib-file EOS", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

static void test_synthetic_bbox_gets_track_id(void)
{
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "tracker-width", 64, "tracker-height", 64, NULL);
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, 64, 64, 0);
    NvDsObjectMeta *obj = attach_obj(in, 0, 8.f, 8.f, 16.f, 16.f);
    CHECK(obj->object_id == UNTRACKED_OBJECT_ID, "detector object starts untracked");
    GstBuffer *out = push_frame(e, in, "RGBA", 64, 64);
    if (out) {
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        CHECK(batch != NULL, "batch meta still attached");
        NvDsFrameMeta *frame =
            batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsObjectMeta *o2 = frame && frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
        CHECK(o2 != NULL, "object meta present");
        CHECK(o2->object_id != UNTRACKED_OBJECT_ID, "tracker assigned object_id");
        CHECK(o2->tracker_bbox_info.org_bbox_coords.width > 0.f, "tracker_bbox_info written");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_untracked_when_class_filtered(void)
{
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "tracker-width", 64, "tracker-height", 64, "operate-on-class-ids", "1;2", NULL);
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, 64, 64, 0);
    attach_obj(in, 7, 8.f, 8.f, 16.f, 16.f);
    GstBuffer *out = push_frame(e, in, "RGBA", 64, 64);
    if (out) {
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *frame =
            batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsObjectMeta *o2 = frame && frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
        CHECK(o2 != NULL, "filtered object remains in meta");
        CHECK(o2->object_id == UNTRACKED_OBJECT_ID, "filtered class stays UNTRACKED_OBJECT_ID");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_missing_ll_lib_uses_builtin_tracker(void)
{
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "ll-lib-file", "/no/such/libnvds_nvmot.so", "tracker-width", 64,
                 "tracker-height", 64, NULL);
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, 64, 64, 0);
    attach_obj(in, 0, 8.f, 8.f, 16.f, 16.f);
    GstBuffer *out = push_frame(e, in, "RGBA", 64, 64);
    if (out) {
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *frame =
            batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsObjectMeta *o2 = frame && frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
        CHECK(o2 != NULL, "object remains when external tracker is absent");
        CHECK(o2->object_id != UNTRACKED_OBJECT_ID, "built-in fallback assigns object_id");
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

static void test_ll_lib_file_dlopen_iou(void)
{
    if (!NVMOT_IOU_SO[0])
        return;
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "ll-lib-file", NVMOT_IOU_SO, "tracker-width", 64, "tracker-height", 64, NULL);
    uint64_t mask_bytes = nvtracker_mask_alloc_bytes();
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, 64, 64, 0);
    attach_obj(in, 0, 10.f, 10.f, 12.f, 12.f);
    GstBuffer *out = push_frame(e, in, "RGBA", 64, 64);
    if (out) {
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *frame =
            batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsObjectMeta *o2 = frame && frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
        CHECK(o2 != NULL, "dlopen iou object present");
        CHECK(o2->object_id != UNTRACKED_OBJECT_ID, "ll-lib-file iou assigned object_id");
        gst_buffer_unref(out);
    }
    CHECK(nvtracker_mask_alloc_bytes() == mask_bytes, "IOU allocates no mask storage");
    gst_object_unref(e);
}

static void test_masktracker_allocates_mask_slots(void)
{
    if (!NVMOT_MASKTRACKER_SO[0])
        return;
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "ll-lib-file", NVMOT_MASKTRACKER_SO, "tracker-width", 64, "tracker-height", 64,
                 NULL);
    uint64_t mask_bytes = nvtracker_mask_alloc_bytes();
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, 64, 64, 0);
    attach_obj(in, 0, 10.f, 10.f, 12.f, 12.f);
    GstBuffer *out = push_frame(e, in, "RGBA", 64, 64);
    CHECK(out != NULL, "MaskTracker output frame");
    if (out)
        gst_buffer_unref(out);
    CHECK(nvtracker_mask_alloc_bytes() > mask_bytes,
          "MaskTracker receives mask-capable output slots");
    gst_object_unref(e);
}

static void test_mask_consumer_receives_usable_slots(void)
{
    if (!NVMOT_MASK_CONSUMER_SO[0])
        return;
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "ll-lib-file", NVMOT_MASK_CONSUMER_SO, "tracker-width", 64, "tracker-height",
                 64, NULL);
    GstBuffer *in = alloc_frame(GST_VIDEO_FORMAT_RGBA, 64, 64, 0);
    attach_obj(in, 0, 10.f, 10.f, 12.f, 12.f);
    GstBuffer *out = push_frame(e, in, "RGBA", 64, 64);
    CHECK(out != NULL, "mask consumer output frame");
    if (out) {
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *frame =
            batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
        NvDsObjectMeta *obj = frame && frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
        CHECK(obj != NULL, "mask consumer object");
        if (obj) {
            CHECK(obj->mask_params.width == 2 && obj->mask_params.height == 2,
                  "consumer writes mask dimensions");
            CHECK(obj->mask_params.size == 4 * sizeof(float), "consumer mask byte size");
            CHECK(obj->mask_params.data != NULL && obj->mask_params.data[0] == 1.f &&
                      obj->mask_params.data[3] == 4.f,
                  "consumer mask values reach object metadata");
        }
        gst_buffer_unref(out);
    }
    gst_object_unref(e);
}

/* DS open tracker contract: static "0,2;1" keeps 0/2 in one context with
 * stable sequence positions 0/1; dynamic "1:1" balances new sources. REST
 * reload selects the context containing stream_id, leaving peers unchanged. */
static void push_probe_batch_ids(GstHarness *h, const guint *pad_ids, const guint *source_ids,
                                 guint count, guint64 *tracking_ids)
{
    GstBuffer *buf = alloc_frame(GST_VIDEO_FORMAT_RGBA, 64, 64, 0);
    NvDsBatchMeta *batch = nvds_create_batch_meta(count);
    for (guint i = 0; i < count; ++i) {
        NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(batch);
        f->source_id = source_ids[i];
        f->pad_index = pad_ids[i];
        f->source_frame_width = f->source_frame_height = 64;
        f->pipeline_width = f->pipeline_height = 64;
        f->bInferDone = TRUE;
        nvds_add_frame_meta_to_batch(batch, f);
        NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(batch);
        o->class_id = 0;
        o->rect_params.left = o->rect_params.top = 8.f;
        o->rect_params.width = o->rect_params.height = 16.f;
        nvds_add_obj_meta_to_frame(f, o, NULL);
    }
    CHECK(gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                   nvds_batch_meta_release_func) != NULL,
          "probe batch meta");
    CHECK(gst_harness_push(h, buf) == GST_FLOW_OK, "probe push");
    GstBuffer *out = gst_harness_try_pull(h);
    CHECK(out != NULL, "probe pull");
    if (!out)
        return;
    NvDsBatchMeta *b = gst_buffer_get_nvds_batch_meta(out);
    guint i = 0;
    for (NvDsFrameMetaList *l = b ? b->frame_meta_list : NULL; l && i < count; l = l->next, ++i) {
        NvDsFrameMeta *f = l->data;
        NvDsObjectMeta *o = f && f->obj_meta_list ? f->obj_meta_list->data : NULL;
        tracking_ids[i] = o ? o->object_id : UNTRACKED_OBJECT_ID;
    }
    CHECK(i == count, "probe frame count");
    gst_buffer_unref(out);
}

static void push_probe_batch(GstHarness *h, const guint *ids, guint count, guint64 *tracking_ids)
{
    push_probe_batch_ids(h, ids, ids, count, tracking_ids);
}

/* NvMOTFrame.seq_index is a stream-tenure slot, not the position of a frame
 * in the current batch. A missing peer must not change its identity. */
static void test_default_sequence_stays_stable(void)
{
    if (!NVMOT_MOCK_SO[0])
        return;
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "ll-lib-file", NVMOT_MOCK_SO, "tracker-width", 64, "tracker-height", 64, NULL);
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1",
                             "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    const guint both[] = {10, 11};
    const guint one[] = {11};
    const guint reversed[] = {11, 10};
    guint64 first[2] = {0}, alone[1] = {0}, reordered[2] = {0};
    push_probe_batch(h, both, 2, first);
    push_probe_batch(h, one, 1, alone);
    push_probe_batch(h, reversed, 2, reordered);
    CHECK(first[0] != UNTRACKED_OBJECT_ID && first[1] != UNTRACKED_OBJECT_ID,
          "default sources tracked");
    CHECK(alone[0] == first[1] && reordered[0] == first[1] && reordered[1] == first[0],
          "default sequence slot persists across missing and reordered frames");
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_subbatch_static_contract(void)
{
    if (!NVMOT_MOCK_SO[0])
        return;
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "ll-lib-file", NVMOT_MOCK_SO, "sub-batches", "0,2;1", "tracker-width", 64,
                 "tracker-height", 64, NULL);
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1",
                             "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    const guint ids[] = {0, 1, 2};
    guint64 got[3] = {0};
    push_probe_batch(h, ids, 3, got);
    CHECK(got[0] != UNTRACKED_OBJECT_ID && got[1] != UNTRACKED_OBJECT_ID &&
              got[2] != UNTRACKED_OBJECT_ID,
          "all static sources tracked");
    CHECK(got[2] == got[0] + 1, "static group has stable sequence indices");
    CHECK(got[1] / 100 != got[0] / 100, "static groups use distinct contexts");
    gst_harness_teardown(h);
    gst_object_unref(e);
}

static void test_subbatch_dynamic_reload_contract(void)
{
    if (!NVMOT_MOCK_SO[0])
        return;
    GstElement *e = make_tr();
    if (!e)
        return;
    g_object_set(e, "ll-lib-file", NVMOT_MOCK_SO, "sub-batches", "1:1", "tracker-width", 64,
                 "tracker-height", 64, NULL);
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1",
                             "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    const guint ids[] = {10, 11};
    const guint source_ids[] = {100, 101};
    guint64 before[2] = {0}, after[2] = {0};
    push_probe_batch_ids(h, ids, source_ids, 2, before);
    CHECK(before[0] != UNTRACKED_OBJECT_ID && before[1] != UNTRACKED_OBJECT_ID,
          "dynamic sources tracked");
    CHECK(before[0] / 100 != before[1] / 100, "dynamic sources balanced across contexts");
    gchar *path = NULL;
    gint fd = g_file_open_tmp("nvtracker-reload-XXXXXX", &path, NULL);
    CHECK(fd >= 0, "reload temp file");
    if (fd >= 0)
        close(fd);
    if (path) {
        CHECK(g_file_set_contents(path, "probe=reload\n", -1, NULL), "reload file contents");
        CHECK(gst_harness_push_event(h, gst_nvevent_nvtracker_config_update("11", path)),
              "targeted reload succeeds");
        push_probe_batch_ids(h, ids, source_ids, 2, after);
        CHECK(after[0] == before[0], "reload leaves other sub-batch unchanged");
        CHECK(after[1] == before[1] + 10000, "reload updates selected sub-batch");
        CHECK(!gst_harness_push_event(h,
                                      gst_nvevent_nvtracker_config_update("11", "/no/such/config")),
              "unreadable reload rejected");
        CHECK(!gst_harness_push_event(h, gst_nvevent_nvtracker_config_update("99", path)),
              "reload rejects unknown stream");
        GstEvent *eos = gst_event_new_custom(
            (GstEventType)GST_NVEVENT_STREAM_EOS,
            gst_structure_new("nv-stream-eos", "source-id", G_TYPE_UINT, 10, NULL));
        CHECK(gst_harness_push_event(h, eos), "per-stream EOS forwarded");
        const guint replacement_ids[] = {12, 11};
        const guint replacement_source_ids[] = {102, 101};
        guint64 replaced[2] = {0};
        push_probe_batch_ids(h, replacement_ids, replacement_source_ids, 2, replaced);
        CHECK(replaced[0] == before[0],
              "EOS resets the NvMOT stream ID and frees the dynamic slot");
        CHECK(replaced[1] == after[1], "peer remains in original context");
        g_unlink(path);
        g_free(path);
    }
    gst_harness_teardown(h);
    gst_object_unref(e);
}

/* source_id=0 is a valid camera ID even when the mux pad index is nonzero. */
static void test_zero_source_id(void)
{
    if (!NVMOT_MOCK_SO[0])
        return;
    void *lib = dlopen(NVMOT_MOCK_SO, RTLD_NOW | RTLD_LOCAL);
    CHECK(lib != NULL, "open NvMOT contract mock");
    if (!lib)
        return;
    guint64 (*last_stream_id)(void) = dlsym(lib, "NvMOT_TestLastStreamId");
    CHECK(last_stream_id != NULL, "read observed NvMOT stream ID");
    GstElement *e = make_tr();
    if (!e) {
        dlclose(lib);
        return;
    }
    g_object_set(e, "ll-lib-file", NVMOT_MOCK_SO, "sub-batches", "1:1", "tracker-width", 64,
                 "tracker-height", 64, NULL);
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1",
                             "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    const guint pad[] = {10}, source[] = {0};
    guint64 first[1] = {UNTRACKED_OBJECT_ID};
    push_probe_batch_ids(h, pad, source, 1, first);
    CHECK(first[0] != UNTRACKED_OBJECT_ID, "zero-ID source tracked");
    if (last_stream_id)
        CHECK(last_stream_id() == 0, "NvMOT receives valid source ID zero");
    GstEvent *eos = gst_event_new_custom(
        (GstEventType)GST_NVEVENT_STREAM_EOS,
        gst_structure_new("nv-stream-eos", "source-id", G_TYPE_UINT, 10, NULL));
    CHECK(gst_harness_push_event(h, eos), "zero-ID source EOS forwarded");
    const guint replacement_pad[] = {11}, replacement_source[] = {11};
    guint64 replacement[1] = {UNTRACKED_OBJECT_ID};
    push_probe_batch_ids(h, replacement_pad, replacement_source, 1, replacement);
    CHECK(replacement[0] == first[0], "zero-ID source releases its dynamic slot");
    gst_harness_teardown(h);
    gst_object_unref(e);
    dlclose(lib);
}

static int needed_has(const char *ldd, const char *lib)
{
    return ldd && strstr(ldd, lib) != NULL;
}

static void test_no_closed_link_edges(const char *self)
{
    char cmd[512];
    snprintf(cmd, sizeof cmd, "ldd %s 2>/dev/null", self);
    FILE *p = popen(cmd, "r");
    CHECK(p != NULL, "ldd");
    if (!p)
        return;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof buf - 1, p);
    buf[n] = 0;
    pclose(p);
    CHECK(!needed_has(buf, "libnvds_nvmultiobjecttracker"), "no NVIDIA multiobjecttracker");
    CHECK(!needed_has(buf, "libnvinfer.so"), "no TensorRT nvinfer");
    CHECK(!needed_has(buf, "libmigraphx_c"), "no linked libmigraphx_c");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvtracker_register(NULL), "register nvtracker");
    test_factory_name();
    test_md_property_names_present();
    test_property_defaults();
    test_property_roundtrip();
    test_caps_templates();
    test_dummy_passthrough();
    test_missing_ll_lib_still_eos();
    test_synthetic_bbox_gets_track_id();
    test_untracked_when_class_filtered();
    test_missing_ll_lib_uses_builtin_tracker();
    test_ll_lib_file_dlopen_iou();
    test_masktracker_allocates_mask_slots();
    test_mask_consumer_receives_usable_slots();
    test_subbatch_static_contract();
    test_subbatch_dynamic_reload_contract();
    test_default_sequence_stays_stable();
    test_zero_source_id();
    test_no_closed_link_edges(argv[0]);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvtracker: all checks passed\n");
    return 0;
}
