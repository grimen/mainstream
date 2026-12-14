/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract: DeepStream 9.1 Gst-nvmsgconv element behaviour, derived from the
 * public element documentation, the Apache-2.0 element call sites
 * (src/apps/common/src/deepstream_sink_bin.c, deepstream-test4/test5 configs),
 * the nvds_msg2p_* API of nvmsgconv.h and includes/nvdsmeta*.h:
 *
 *  - properties config, msg2p-lib, payload-type, comp-id, debug-payload-dir,
 *    multiple-payloads, msg2p-newapi, frame-interval (default 30, min 1),
 *    dummy-payload, embedding-filter exist and round-trip;
 *  - old API (msg2p-newapi=false): payloads come from the NvDsEventMsgMeta the
 *    app attached as NVDS_EVENT_MSG_META frame user meta.  MINIMAL / PROTOBUF:
 *    all events of a frame go to one nvds_msg2p_generate call; DEEPSTREAM /
 *    CUSTOM: one call (one payload) per event.  comp-id != 0 keeps only events
 *    whose componentId matches.  No events and no dummy-payload: no payload;
 *  - dummy-payload: a frame without events still gets a payload built from
 *    that frame (frameId = frame_num, sensorId = source_id);
 *  - new API (msg2p-newapi=true): nvds_msg2p_generate_new with
 *    NvDsMsg2pMetaInfo{frameMeta, mediaType "video"} only on frames with
 *    frame_num % frame-interval == 0; MINIMAL / PROTOBUF: one payload per
 *    frame (objMeta NULL); DEEPSTREAM: one per object;
 *  - multiple-payloads uses nvds_msg2p_generate_multiple(_new) and attaches
 *    every returned payload;
 *  - msg2p-lib dlopens a converter exporting nvds_msg2p_*; config reaches its
 *    nvds_msg2p_ctx_create; start fails when the library cannot be opened or
 *    the context cannot be created;
 *  - each payload is NvDsUserMeta NVDS_PAYLOAD_META on the frame's
 *    frame_user_meta_list with componentId = comp-id, released through the
 *    converter's nvds_msg2p_release even after the element is gone;
 *  - debug-payload-dir: payloads are also written to a file in that directory;
 *    start fails when the directory does not exist.
 */
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif
#ifndef CUSTOM_MSG2P_LIB
#define CUSTOM_MSG2P_LIB "custom_msg2p.so"
#endif

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

enum {
    T_DEEPSTREAM = NVDS_PAYLOAD_DEEPSTREAM,
    T_MINIMAL = NVDS_PAYLOAD_DEEPSTREAM_MINIMAL,
    T_PROTOBUF = NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF,
    T_CUSTOM = NVDS_PAYLOAD_CUSTOM
};

/* ---- input construction ------------------------------------------------ */

typedef struct {
    const char *object_id; /* NvDsEventMsgMeta.objectId */
    gint component_id;     /* NvDsEventMsgMeta.componentId */
} EventSpec;

static gpointer event_copy(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsEventMsgMeta *src = (NvDsEventMsgMeta *)um->user_meta_data;
    NvDsEventMsgMeta *dst = g_memdup2(src, sizeof *src);
    dst->objectId = g_strdup(src->objectId);
    return dst;
}

static void event_release(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsEventMsgMeta *m = (NvDsEventMsgMeta *)um->user_meta_data;
    if (m) {
        g_free(m->objectId);
        g_free(m);
    }
    um->user_meta_data = NULL;
}

/* One frame per entry of frame_nums; every frame gets n_objects objects
 * (object_id 100 + k) and the same events. */
static GstBuffer *make_buffer(const gint *frame_nums, guint n_frames, guint n_objects,
                              const EventSpec *events, guint n_events)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
    NvDsBatchMeta *batch = nvds_create_batch_meta(n_frames);
    for (guint f = 0; f < n_frames; f++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->frame_num = frame_nums[f];
        fm->source_id = f;
        fm->batch_id = f;
        fm->pad_index = f;
        for (guint o = 0; o < n_objects; o++) {
            NvDsObjectMeta *om = nvds_acquire_obj_meta_from_pool(batch);
            om->object_id = 100 + o;
            om->class_id = 0;
            om->confidence = 0.5f;
            om->rect_params.left = 1.0f + o;
            om->rect_params.top = 2.0f;
            om->rect_params.width = 3.0f;
            om->rect_params.height = 4.0f;
            nvds_add_obj_meta_to_frame(fm, om, NULL);
        }
        for (guint e = 0; e < n_events; e++) {
            NvDsEventMsgMeta *m = g_new0(NvDsEventMsgMeta, 1);
            m->objectId = g_strdup(events[e].object_id);
            m->componentId = events[e].component_id;
            m->frameId = frame_nums[f];
            m->sensorId = (gint)f;
            NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
            um->user_meta_data = m;
            um->base_meta.meta_type = NVDS_EVENT_MSG_META;
            um->base_meta.copy_func = event_copy;
            um->base_meta.release_func = event_release;
            nvds_add_user_meta_to_frame(fm, um);
        }
        nvds_add_frame_meta_to_batch(batch, fm);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    m->meta_type = NVDS_BATCH_GST_META;
    return buf;
}

/* ---- output inspection ------------------------------------------------- */

typedef struct {
    guint n;         /* payload metas found */
    gchar *text[16]; /* payload bytes as strings */
    gint frame[16];  /* frame_num the payload was attached to (-1: batch) */
    guint comp[16];  /* NvDsPayload.componentId */
    guint per_frame[8];
} Payloads;

static void payloads_clear(Payloads *p)
{
    for (guint i = 0; i < p->n && i < 16; i++)
        g_free(p->text[i]);
    memset(p, 0, sizeof *p);
}

static void collect_list(Payloads *out, NvDsMetaList *list, gint frame_num, guint frame_idx)
{
    for (NvDsMetaList *l = list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDS_PAYLOAD_META)
            continue;
        NvDsPayload *p = (NvDsPayload *)um->user_meta_data;
        if (out->n < 16) {
            out->text[out->n] = p && p->payload
                                    ? g_strndup((const gchar *)p->payload, p->payloadSize)
                                    : g_strdup("");
            out->frame[out->n] = frame_num;
            out->comp[out->n] = p ? p->componentId : 0;
        }
        if (frame_idx < 8)
            out->per_frame[frame_idx]++;
        out->n++;
    }
}

static void collect(Payloads *out, GstBuffer *buf)
{
    memset(out, 0, sizeof *out);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch)
        return;
    guint idx = 0;
    for (NvDsMetaList *f = batch->frame_meta_list; f; f = f->next, idx++) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)f->data;
        collect_list(out, fm->frame_user_meta_list, fm->frame_num, idx);
    }
    collect_list(out, batch->batch_user_meta_list, -1, 7);
}

static gboolean any_contains(const Payloads *p, const char *needle)
{
    for (guint i = 0; i < p->n && i < 16; i++)
        if (strstr(p->text[i], needle))
            return TRUE;
    return FALSE;
}

/* ---- harness ------------------------------------------------------------ */

static GstElement *make_conv(void)
{
    GstElement *e = gst_element_factory_make("nvmsgconv", NULL);
    CHECK(e != NULL, "nvmsgconv factory");
    return e;
}

static GstHarness *start(GstElement *e)
{
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=NV12,width=64,height=64,framerate=30/1",
                             "video/x-raw,format=NV12,width=64,height=64,framerate=30/1");
    gst_harness_play(h);
    return h;
}

/* The harness holds its own element reference; drop ours too so the element
 * is really destroyed here. */
static void finish(GstHarness *h, GstElement *e)
{
    gst_harness_teardown(h);
    gst_object_unref(e);
}

/* Push one buffer through, collect payloads from the output buffer. */
static void run_one(GstHarness *h, GstBuffer *in, Payloads *out)
{
    GstFlowReturn fr = gst_harness_push(h, in);
    CHECK(fr == GST_FLOW_OK, "push");
    GstBuffer *o = gst_harness_try_pull(h);
    CHECK(o != NULL, "pull");
    collect(out, o);
    if (o)
        gst_buffer_unref(o);
}

static const EventSpec k_events[] = {{"car-1", 1}, {"person-2", 2}};

/* ---- tests -------------------------------------------------------------- */

static void test_properties(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    static const struct {
        const char *name;
        GType type;
    } props[] = {
        {"config", G_TYPE_STRING},
        {"msg2p-lib", G_TYPE_STRING},
        {"comp-id", G_TYPE_UINT},
        {"debug-payload-dir", G_TYPE_STRING},
        {"multiple-payloads", G_TYPE_BOOLEAN},
        {"msg2p-newapi", G_TYPE_BOOLEAN},
        {"frame-interval", G_TYPE_UINT},
        {"dummy-payload", G_TYPE_BOOLEAN},
        {"embedding-filter", G_TYPE_STRING},
    };
    for (guint i = 0; i < G_N_ELEMENTS(props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, props[i].name);
        char msg[96];
        g_snprintf(msg, sizeof msg, "property %s exists with DS type", props[i].name);
        CHECK(ps && G_PARAM_SPEC_VALUE_TYPE(ps) == props[i].type, msg);
    }
    GParamSpec *pt = g_object_class_find_property(klass, "payload-type");
    CHECK(pt && G_TYPE_IS_ENUM(G_PARAM_SPEC_VALUE_TYPE(pt)), "payload-type is enum");
    GParamSpec *fi = g_object_class_find_property(klass, "frame-interval");
    if (fi && G_IS_PARAM_SPEC_UINT(fi)) {
        CHECK(G_PARAM_SPEC_UINT(fi)->default_value == 30, "frame-interval default 30");
        CHECK(G_PARAM_SPEC_UINT(fi)->minimum == 1, "frame-interval minimum 1");
    }

    static const struct {
        const char *name;
        const char *want; /* g_strdup_value_contents of the default */
    } defaults[] = {
        {"config", "NULL"},       {"msg2p-lib", "NULL"},          {"debug-payload-dir", "NULL"},
        {"comp-id", "0"},         {"multiple-payloads", "FALSE"}, {"msg2p-newapi", "FALSE"},
        {"frame-interval", "30"}, {"dummy-payload", "FALSE"},
    };
    for (guint i = 0; i < G_N_ELEMENTS(defaults); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, defaults[i].name);
        gchar *got = ps ? g_strdup_value_contents(g_param_spec_get_default_value(ps)) : NULL;
        char msg[96];
        g_snprintf(msg, sizeof msg, "%s default %s", defaults[i].name, defaults[i].want);
        CHECK(got && strcmp(got, defaults[i].want) == 0, msg);
        g_free(got);
    }
    if (!g_object_class_find_property(klass, "embedding-filter")) {
        gst_object_unref(e);
        return; /* round-trip below needs the full DS property set */
    }

    /* deepstream_sink_bin.c create_msgbroker_sink_bin() call shape. */
    g_object_set(e, "config", "/tmp/cfg_msgconv.txt", "msg2p-lib", NULL, "payload-type", T_PROTOBUF,
                 "comp-id", 3u, "debug-payload-dir", "/tmp", "multiple-payloads", TRUE,
                 "msg2p-newapi", TRUE, "frame-interval", 5u, "dummy-payload", TRUE,
                 "embedding-filter", "Person", NULL);
    gchar *config = NULL, *dir = NULL, *filter = NULL;
    gint type = -1;
    guint comp = 0, interval = 0;
    gboolean multi = FALSE, newapi = FALSE, dummy = FALSE;
    g_object_get(e, "config", &config, "payload-type", &type, "comp-id", &comp, "debug-payload-dir",
                 &dir, "multiple-payloads", &multi, "msg2p-newapi", &newapi, "frame-interval",
                 &interval, "dummy-payload", &dummy, "embedding-filter", &filter, NULL);
    CHECK(config && strcmp(config, "/tmp/cfg_msgconv.txt") == 0, "config round-trip");
    CHECK(type == T_PROTOBUF, "payload-type round-trip");
    CHECK(comp == 3, "comp-id round-trip");
    CHECK(dir && strcmp(dir, "/tmp") == 0, "debug-payload-dir round-trip");
    CHECK(multi && newapi && dummy, "boolean round-trip");
    CHECK(interval == 5, "frame-interval round-trip");
    CHECK(filter && strcmp(filter, "Person") == 0, "embedding-filter round-trip");
    g_free(config);
    g_free(dir);
    g_free(filter);
    gst_object_unref(e);
}

/* Old API, MINIMAL / PROTOBUF: all events of the frame in one generate call. */
static void test_events_batched(gint type)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "config", "/cfg/a.txt", "payload-type", type,
                 NULL);
    GstHarness *h = start(e);
    const gint fn[] = {7};
    Payloads p;
    run_one(h, make_buffer(fn, 1, 2, k_events, 2), &p);
    CHECK(p.n == 1, "minimal/protobuf: one payload per frame with events");
    CHECK(p.n >= 1 && strstr(p.text[0], "api=generate ") && strstr(p.text[0], "n=2") &&
              strstr(p.text[0], "ids=car-1,person-2"),
          "minimal/protobuf: all frame events in one nvds_msg2p_generate call");
    CHECK(p.n >= 1 && strstr(p.text[0], "cfg=/cfg/a.txt"), "config reaches ctx_create");
    CHECK(p.n >= 1 && p.frame[0] == 7, "payload attached to its frame");
    CHECK(p.n >= 1 && p.comp[0] == 0, "componentId = comp-id (0)");
    payloads_clear(&p);
    finish(h, e);
}

/* Old API, DEEPSTREAM / CUSTOM: one payload per event. */
static void test_events_per_event(gint type)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", type, NULL);
    GstHarness *h = start(e);
    const gint fn[] = {3};
    Payloads p;
    run_one(h, make_buffer(fn, 1, 2, k_events, 2), &p);
    CHECK(p.n == 2, "deepstream/custom: one payload per event");
    CHECK(any_contains(&p, "n=1 ids=car-1 ") && any_contains(&p, "n=1 ids=person-2 "),
          "deepstream/custom: each event converted on its own");
    payloads_clear(&p);
    finish(h, e);
}

static void test_comp_id_filter(void)
{
    const gint types[] = {T_DEEPSTREAM, T_MINIMAL};
    for (guint t = 0; t < G_N_ELEMENTS(types); t++) {
        GstElement *e = make_conv();
        if (!e)
            return;
        g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", types[t], "comp-id", 2u,
                     NULL);
        GstHarness *h = start(e);
        const gint fn[] = {0};
        Payloads p;
        run_one(h, make_buffer(fn, 1, 0, k_events, 2), &p);
        CHECK(p.n == 1, "comp-id: one payload");
        CHECK(p.n >= 1 && strstr(p.text[0], "n=1 ids=person-2 "),
              "comp-id: only the matching event is converted");
        CHECK(p.n >= 1 && p.comp[0] == 2, "comp-id stamped on NvDsPayload.componentId");
        payloads_clear(&p);
        finish(h, e);
    }
}

static void test_no_events_no_payload(void)
{
    const gint types[] = {T_DEEPSTREAM, T_MINIMAL};
    for (guint t = 0; t < G_N_ELEMENTS(types); t++) {
        GstElement *e = make_conv();
        if (!e)
            return;
        g_object_set(e, "payload-type", types[t], NULL);
        GstHarness *h = start(e);
        const gint fn[] = {0, 1};
        Payloads p;
        run_one(h, make_buffer(fn, 2, 3, NULL, 0), &p);
        CHECK(p.n == 0, "objects without NvDsEventMsgMeta (old API): no payload");
        payloads_clear(&p);
        finish(h, e);
    }
}

static void test_dummy_per_frame(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", T_MINIMAL, "dummy-payload", TRUE,
                 NULL);
    GstHarness *h = start(e);
    const gint fn[] = {5, 6};
    Payloads p;
    run_one(h, make_buffer(fn, 2, 0, NULL, 0), &p);
    CHECK(p.n == 2 && p.per_frame[0] == 1 && p.per_frame[1] == 1,
          "dummy-payload: one payload on every frame");
    CHECK(any_contains(&p, "frame=5 sensor=0") && any_contains(&p, "frame=6 sensor=1"),
          "dummy-payload: event built from frame_num / source_id");
    payloads_clear(&p);
    finish(h, e);
}

static void test_newapi_frame_interval(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", T_MINIMAL, "msg2p-newapi", TRUE,
                 "frame-interval", 2u, NULL);
    GstHarness *h = start(e);
    guint total = 0;
    for (gint f = 0; f < 4; f++) {
        const gint fn[] = {f};
        Payloads p;
        run_one(h, make_buffer(fn, 1, 2, NULL, 0), &p);
        total += p.n;
        if (f % 2 == 0) {
            char want[128];
            g_snprintf(want, sizeof want,
                       "CUSTOM api=generate_new cfg=- type=1 frame=%d obj=- media=video", f);
            CHECK(p.n == 1, "newapi minimal: one payload on interval frames");
            CHECK(p.n >= 1 && strcmp(p.text[0], want) == 0,
                  "newapi minimal: generate_new(frameMeta, objMeta NULL, video)");
        }
        else {
            CHECK(p.n == 0, "newapi: no payload between frame-interval frames");
        }
        payloads_clear(&p);
    }
    CHECK(total == 2, "newapi frame-interval=2 over 4 frames: 2 payloads");
    finish(h, e);
}

static void test_newapi_deepstream_per_object(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", T_DEEPSTREAM, "msg2p-newapi",
                 TRUE, "frame-interval", 1u, NULL);
    GstHarness *h = start(e);
    const gint fn[] = {9};
    Payloads p;
    run_one(h, make_buffer(fn, 1, 2, NULL, 0), &p);
    CHECK(p.n == 2, "newapi deepstream: one payload per object");
    CHECK(any_contains(&p, "frame=9 obj=100 ") && any_contains(&p, "frame=9 obj=101 "),
          "newapi deepstream: generate_new with each objMeta");
    payloads_clear(&p);
    finish(h, e);
}

static void test_multiple_payloads(void)
{
    for (int newapi = 0; newapi < 2; newapi++) {
        GstElement *e = make_conv();
        if (!e)
            return;
        g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", T_MINIMAL,
                     "multiple-payloads", TRUE, "msg2p-newapi", (gboolean)newapi, "frame-interval",
                     1u, NULL);
        GstHarness *h = start(e);
        const gint fn[] = {0};
        Payloads p;
        run_one(h, make_buffer(fn, 1, 1, k_events, 2), &p);
        CHECK(p.n == 3, "multiple-payloads: every returned payload attached");
        CHECK(any_contains(&p, newapi ? "api=generate_multiple_new i=2"
                                      : "api=generate_multiple i=2 n=2"),
              newapi ? "multiple-payloads uses generate_multiple_new"
                     : "multiple-payloads uses generate_multiple");
        payloads_clear(&p);
        finish(h, e);
    }
}

/* Default (built-in) converter consumes the app's NvDsEventMsgMeta. */
static void test_builtin_lib_uses_events(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "payload-type", T_MINIMAL, "comp-id", 1u, NULL);
    GstHarness *h = start(e);
    const gint fn[] = {0};
    Payloads p;
    run_one(h, make_buffer(fn, 1, 0, k_events, 2), &p);
    CHECK(p.n == 1, "built-in converter: one payload");
    CHECK(any_contains(&p, "car-1"), "built-in converter: payload from app NvDsEventMsgMeta");
    payloads_clear(&p);
    finish(h, e);
}

static void test_start_failures(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", "/nonexistent/libnope_msg2p.so", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "unloadable msg2p-lib fails start");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);

    e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "config", "/cfg/reject.txt", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvds_msg2p_ctx_create NULL fails start");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);

    e = make_conv();
    if (!e)
        return;
    g_object_set(e, "debug-payload-dir", "/nonexistent/msgconv-dump", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "missing debug-payload-dir fails start");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_debug_payload_dir(void)
{
    gchar *dir = g_dir_make_tmp("msgconv-dump-XXXXXX", NULL);
    CHECK(dir != NULL, "tmp dir");
    if (!dir)
        return;
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", T_MINIMAL, "debug-payload-dir",
                 dir, NULL);
    GstHarness *h = start(e);
    const gint fn[] = {0};
    Payloads p;
    run_one(h, make_buffer(fn, 1, 0, k_events, 2), &p);
    payloads_clear(&p);
    finish(h, e);

    gboolean found = FALSE;
    GDir *d = g_dir_open(dir, 0, NULL);
    const gchar *name;
    while (d && (name = g_dir_read_name(d))) {
        gchar *path = g_build_filename(dir, name, NULL);
        gchar *body = NULL;
        if (g_file_get_contents(path, &body, NULL, NULL) && strstr(body, "ids=car-1,person-2"))
            found = TRUE;
        g_free(body);
        g_unlink(path);
        g_free(path);
    }
    if (d)
        g_dir_close(d);
    g_rmdir(dir);
    g_free(dir);
    CHECK(found, "debug-payload-dir holds a file with the generated payload");
}

/* A payload that outlives the element is still released by the converter. */
static void test_payload_outlives_element(void)
{
    gchar *log = g_build_filename(g_get_tmp_dir(), "msgconv-release-XXXXXX", NULL);
    gint fd = g_mkstemp(log);
    if (fd >= 0)
        close(fd);
    g_setenv("CUSTOM_MSG2P_RELEASE_LOG", log, TRUE);

    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", T_DEEPSTREAM, NULL);
    GstHarness *h = start(e);
    const gint fn[] = {0};
    gst_harness_push(h, make_buffer(fn, 1, 0, k_events, 2));
    GstBuffer *held = gst_harness_try_pull(h);
    CHECK(held != NULL, "pull held buffer");
    finish(h, e); /* element stopped and destroyed */

    Payloads p;
    collect(&p, held);
    CHECK(p.n == 2 && any_contains(&p, "ids=car-1"), "payload readable after element teardown");
    payloads_clear(&p);
    if (held)
        gst_buffer_unref(held); /* runs NVDS_PAYLOAD_META release_func */

    gchar *body = NULL;
    g_file_get_contents(log, &body, NULL, NULL);
    guint releases = 0;
    for (const char *s = body; s && (s = strstr(s, "release")); s++)
        releases++;
    CHECK(releases == 2, "each payload released through the converter's nvds_msg2p_release");
    g_free(body);
    g_unsetenv("CUSTOM_MSG2P_RELEASE_LOG");
    g_unlink(log);
    g_free(log);
}

static void test_payload_deep_copy_and_bad_dump_dir(void)
{
    /* Missing debug-payload-dir fails state change cleanly. */
    GstElement *bad = make_conv();
    if (bad) {
        g_object_set(bad, "msg2p-lib", CUSTOM_MSG2P_LIB, "debug-payload-dir",
                     "/tmp/no-such-msgconv-dir-mainstream/sub", NULL);
        CHECK(gst_element_set_state(bad, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE,
              "missing debug-payload-dir fails PLAYING");
        gst_element_set_state(bad, GST_STATE_NULL);
        gst_object_unref(bad);
    }

    /* Deep copy of payload meta + non-directory debug-payload-dir warning path + dummy without
     * batch. */
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "msg2p-lib", CUSTOM_MSG2P_LIB, "payload-type", T_DEEPSTREAM,
                 "debug-payload-dir", "/dev/null", "dummy-payload", TRUE, NULL);
    GstHarness *h = start(e);
    const gint fn[] = {0};
    gst_harness_push(h, make_buffer(fn, 1, 0, k_events, 1));
    GstBuffer *orig = gst_harness_try_pull(h);
    CHECK(orig != NULL, "pull orig for deep copy");
    if (orig) {
        GstBuffer *copy = gst_buffer_copy_deep(orig);
        CHECK(copy != NULL, "deep copy payload buffer");
        if (copy) {
            Payloads pc;
            collect(&pc, copy);
            CHECK(pc.n == 1 && any_contains(&pc, "ids=car-1"),
                  "deep copied NVDS_PAYLOAD_META keeps payload");
            payloads_clear(&pc);
            gst_buffer_unref(copy);
        }
        gst_buffer_unref(orig);
    }

    /* Buffer without batch meta with dummy-payload=TRUE still flows cleanly. */
    GstBuffer *raw = gst_buffer_new_allocate(NULL, 16, NULL);
    CHECK(gst_harness_push(h, raw) == GST_FLOW_OK, "dummy payload without batch flows");
    GstBuffer *raw_out = gst_harness_try_pull(h);
    CHECK(raw_out != NULL, "pull dummy without batch");
    if (raw_out)
        gst_buffer_unref(raw_out);

    finish(h, e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char path[512];
    snprintf(path, sizeof path, "%s/gstnvmsgconv.so", GST_PLUGIN_DIR);
    GError *err = NULL;
    GstPlugin *pl = gst_plugin_load_file(path, &err);
    CHECK(pl != NULL, "load plugin");
    if (!pl) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        return 1;
    }
    gst_object_unref(pl);

    test_properties();
    test_events_batched(T_MINIMAL);
    test_events_batched(T_PROTOBUF);
    test_events_per_event(T_DEEPSTREAM);
    test_events_per_event(T_CUSTOM);
    test_comp_id_filter();
    test_no_events_no_payload();
    test_dummy_per_frame();
    test_newapi_frame_interval();
    test_newapi_deepstream_per_object();
    test_multiple_payloads();
    test_builtin_lib_uses_events();
    test_start_failures();
    test_debug_payload_dir();
    test_payload_outlives_element();
    test_payload_deep_copy_and_bad_dump_dir();

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("gst nvmsgconv meta: ok\n");
    return 0;
}
