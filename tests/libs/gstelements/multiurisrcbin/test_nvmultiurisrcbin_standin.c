/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultiurisrcbin against stand-in nvstreammux / nvurisrcbin factories.
 *
 * The stand-ins sit at the GStreamer element boundary the bin builds on and
 * fail in chosen ways; no decoder, GPU or network is involved. Expected
 * behaviour comes from the DS 9.1 Apache call sites already cited by
 * test_nvmultiurisrcbin_parity.c (gstdsnvmultiurisrcbin.cpp,
 * gst-nvmultiurisrcbincreator.cpp, gst-nvdscustommessage.c):
 *  - REST stream add answers 500 when no source can be created;
 *  - source ids are round-robin over [0, max-batch-size), skipping ids whose
 *    nvstreammux sink pad is in use;
 *  - an "attempt-exceeded" source is removed once, with one "stream-remove";
 *  - a source ERROR without a GError is not a source-open failure;
 *  - the bin's always "src" pad is the nvstreammux src ghost;
 *  - REST stream remove flushes the source's nvstreammux sink pad before it
 *    waits for that pad's streaming thread (gst-nvmultiurisrcbincreator.cpp
 *    s_nvmultiurisrcbincreator_remove_source_impl: flush-start on muxSinkPad
 *    and the uribin, then the NULL state change), so a source parked inside
 *    nvstreammux on backpressure cannot stall the REST answer;
 * plus the GStreamer rules that a failed NULL->READY can be retried and that
 * unknown GObject property ids warn.
 *
 * The REST seam (rest.h) is called directly, as the nvds_rest_server
 * callbacks do.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvmultiurisrcbin.h"
#include "rest.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- gst_iterator_next() stand-in (-Wl,--wrap): one RESYNC on request ---- */

static gboolean g_resync_once;
GstIteratorResult __real_gst_iterator_next(GstIterator *it, GValue *elem);
GstIteratorResult __wrap_gst_iterator_next(GstIterator *it, GValue *elem);
GstIteratorResult __wrap_gst_iterator_next(GstIterator *it, GValue *elem)
{
    if (g_resync_once) {
        g_resync_once = FALSE;
        return GST_ITERATOR_RESYNC;
    }
    return __real_gst_iterator_next(it, elem);
}

/* ---- stand-in nvstreammux ---- */

static gboolean g_mux_no_src;         /* no "src" pad */
static gboolean g_mux_src_linked;     /* "src" linked elsewhere once in the bin */
static gboolean g_mux_fail_ready;     /* NULL->READY fails */
static gboolean g_mux_refuse_request; /* sink_%u requests fail */
static gboolean g_mux_hold_chain;     /* chain parks until its pad is flushing */
static gint g_mux_in_chain;           /* atomic: a chain is parked */

typedef struct {
    GstElement parent;
    GstPad *srcpad;
    GstPad *elsewhere;
} Mux;
typedef struct {
    GstElementClass parent_class;
} MuxClass;
GType mux_get_type(void);
G_DEFINE_TYPE(Mux, mux, GST_TYPE_ELEMENT)

static GstStaticPadTemplate mux_sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS("video/x-raw"));
static GstStaticPadTemplate mux_src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static gboolean mux_sink_event(GstPad *pad, GstObject *parent, GstEvent *ev)
{
    (void)pad;
    (void)parent;
    gst_event_unref(ev);
    return TRUE;
}

/* With g_mux_hold_chain the chain behaves like nvstreammux on a full pad
 * queue: it keeps the sink STREAM_LOCK until the pad is flushed (bounded so a
 * missing flush fails the test instead of hanging it). */
static GstFlowReturn mux_sink_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)parent;
    gst_buffer_unref(buf);
    if (!g_mux_hold_chain)
        return GST_FLOW_OK;
    gint64 end = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    g_atomic_int_set(&g_mux_in_chain, TRUE);
    while (!GST_PAD_IS_FLUSHING(pad) && g_get_monotonic_time() < end)
        g_usleep(1000);
    g_atomic_int_set(&g_mux_in_chain, FALSE);
    return GST_PAD_IS_FLUSHING(pad) ? GST_FLOW_FLUSHING : GST_FLOW_OK;
}

static GstPad *mux_request(GstElement *e, GstPadTemplate *t, const gchar *name, const GstCaps *c)
{
    (void)c;
    if (g_mux_refuse_request)
        return NULL;
    GstPad *p = gst_pad_new_from_template(t, name);
    gst_pad_set_event_function(p, mux_sink_event);
    gst_pad_set_chain_function(p, mux_sink_chain);
    gst_element_add_pad(e, p);
    return p;
}

static void mux_release(GstElement *e, GstPad *p)
{
    gst_element_remove_pad(e, p);
}

static GstStateChangeReturn mux_change_state(GstElement *e, GstStateChange t)
{
    if (t == GST_STATE_CHANGE_NULL_TO_READY && g_mux_fail_ready)
        return GST_STATE_CHANGE_FAILURE;
    return GST_ELEMENT_CLASS(mux_parent_class)->change_state(e, t);
}

static void mux_finalize(GObject *o)
{
    Mux *m = (Mux *)o;
    /* dispose already removed (and so unlinked) the src pad. */
    if (m->elsewhere)
        gst_object_unref(m->elsewhere);
    G_OBJECT_CLASS(mux_parent_class)->finalize(o);
}

/* gst_bin_add() unlinks pads, so the link is made once the mux is a child. */
static void link_mux_src_elsewhere(GstBin *bin, GstElement *child, gpointer data)
{
    (void)bin;
    (void)data;
    if (!g_mux_src_linked || !G_TYPE_CHECK_INSTANCE_TYPE(child, mux_get_type()))
        return;
    Mux *m = (Mux *)child;
    m->elsewhere = gst_object_ref_sink(gst_pad_new("elsewhere", GST_PAD_SINK));
    gst_pad_link_full(m->srcpad, m->elsewhere, GST_PAD_LINK_CHECK_NOTHING);
}

static void mux_class_init(MuxClass *k)
{
    GstElementClass *e = GST_ELEMENT_CLASS(k);
    G_OBJECT_CLASS(k)->finalize = mux_finalize;
    e->request_new_pad = mux_request;
    e->release_pad = mux_release;
    e->change_state = mux_change_state;
    gst_element_class_add_static_pad_template(e, &mux_sink_tmpl);
    gst_element_class_add_static_pad_template(e, &mux_src_tmpl);
    gst_element_class_set_static_metadata(e, "stand-in mux", "Generic", "stand-in", "mainstream");
}

static void mux_init(Mux *m)
{
    if (g_mux_no_src)
        return;
    m->srcpad = gst_pad_new_from_static_template(&mux_src_tmpl, "src");
    gst_element_add_pad(GST_ELEMENT(m), m->srcpad);
}

/* ---- stand-in nvurisrcbin ---- */

static gboolean g_uri_static_vsrc; /* vsrc_0 exists before the bin sees the element */
static gboolean g_uri_audio;       /* vsrc pads carry audio caps */
static void (*g_uri_init_hook)(GstElement *uribin);
static void (*g_uri_down_hook)(GstElement *uribin);

typedef struct {
    GstBin parent;
    gchar *uri;
} Uri;
typedef struct {
    GstBinClass parent_class;
} UriClass;
GType uri_get_type(void);
G_DEFINE_TYPE(Uri, uri, GST_TYPE_BIN)

static void uri_set_property(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    (void)id;
    (void)p;
    g_free(((Uri *)o)->uri);
    ((Uri *)o)->uri = g_value_dup_string(v);
}

static void uri_get_property(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    (void)id;
    (void)p;
    g_value_set_string(v, ((Uri *)o)->uri);
}

static void uri_finalize(GObject *o)
{
    g_free(((Uri *)o)->uri);
    G_OBJECT_CLASS(uri_parent_class)->finalize(o);
}

static GstStateChangeReturn uri_change_state(GstElement *e, GstStateChange t)
{
    if (t == GST_STATE_CHANGE_READY_TO_NULL && g_uri_down_hook)
        g_uri_down_hook(e);
    return GST_ELEMENT_CLASS(uri_parent_class)->change_state(e, t);
}

static void uri_class_init(UriClass *k)
{
    GObjectClass *g = G_OBJECT_CLASS(k);
    GstElementClass *e = GST_ELEMENT_CLASS(k);
    g->set_property = uri_set_property;
    g->get_property = uri_get_property;
    g->finalize = uri_finalize;
    e->change_state = uri_change_state;
    g_object_class_install_property(
        g, 1, g_param_spec_string("uri", "uri", "uri", NULL, G_PARAM_READWRITE));
    gst_element_class_set_static_metadata(e, "stand-in uri", "Source", "stand-in", "mainstream");
}

static GstPad *uri_add_vsrc(GstElement *e, const char *name)
{
    GstCaps *caps = gst_caps_from_string(g_uri_audio ? "audio/x-raw" : "video/x-raw");
    GstPadTemplate *t = gst_pad_template_new("vsrc_%u", GST_PAD_SRC, GST_PAD_SOMETIMES, caps);
    GstPad *p = gst_pad_new_from_template(t, name);
    gst_object_unref(t);
    gst_caps_unref(caps);
    gst_pad_set_active(p, TRUE);
    gst_element_add_pad(e, p);
    return p;
}

static void uri_init(Uri *u)
{
    if (g_uri_static_vsrc)
        uri_add_vsrc(GST_ELEMENT(u), "vsrc_0");
    if (g_uri_init_hook)
        g_uri_init_hook(GST_ELEMENT(u));
}

static void uri_reset(void)
{
    g_uri_static_vsrc = TRUE;
    g_uri_audio = FALSE;
    g_uri_init_hook = NULL;
    g_uri_down_hook = NULL;
    g_mux_refuse_request = FALSE;
}

/* ---- helpers ---- */

static GstElement *make_bin(GstBus **bus)
{
    GstElement *e = gst_element_factory_make("nvmultiurisrcbin", NULL);
    CHECK(e != NULL, "nvmultiurisrcbin factory");
    g_object_set(e, "max-batch-size", 4u, NULL);
    if (bus) {
        *bus = gst_bus_new();
        gst_element_set_bus(e, *bus);
    }
    return e;
}

static guint rest_add(GstElement *bin, const char *url, const char *id)
{
    const gchar *log = NULL;
    return gst_nv_multi_uri_src_bin_rest_stream(bin, "camera_add", url, id, "cam", &log);
}

static guint n_sources(GstElement *bin, guint *first_id)
{
    GList *l = gst_nv_multi_uri_src_bin_rest_sources(bin);
    guint n = g_list_length(l);
    if (first_id && l)
        *first_id = ((GstNvMultiUriSourceInfo *)l->data)->source_id;
    g_list_free_full(l, gst_nv_multi_uri_source_info_free);
    return n;
}

static GstElement *uribin_of(GstElement *bin, guint index)
{
    GstElement *found = NULL;
    GList *children = NULL;
    GST_OBJECT_LOCK(bin);
    for (GList *l = GST_BIN_CHILDREN(bin); l; l = l->next)
        if (G_TYPE_CHECK_INSTANCE_TYPE(l->data, uri_get_type()))
            children = g_list_prepend(children, gst_object_ref(l->data));
    GST_OBJECT_UNLOCK(bin);
    /* GST_BIN_CHILDREN is newest first: prepend restores the add order. */
    GList *nth = g_list_nth(children, index);
    if (nth)
        found = gst_object_ref(nth->data);
    g_list_free_full(children, gst_object_unref);
    return found;
}

/* Element messages named `name` for source `id` within `ms`. */
static guint count_messages(GstBus *bus, const char *name, guint id, guint ms)
{
    guint n = 0;
    GstMessage *m;
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < end) {
        m = gst_bus_timed_pop_filtered(bus, 20 * GST_MSECOND, GST_MESSAGE_ELEMENT);
        if (!m)
            continue;
        const GstStructure *s = gst_message_get_structure(m);
        guint sid = G_MAXUINT;
        if (s && gst_structure_has_name(s, name) && gst_structure_get_uint(s, "source-id", &sid) &&
            sid == id)
            n++;
        gst_message_unref(m);
    }
    return n;
}

static void post_attempt_exceeded(GstElement *uribin, guint id)
{
    gst_element_post_message(
        uribin, gst_message_new_element(GST_OBJECT(uribin),
                                        gst_structure_new("attempt-exceeded", "attempt_exceeded",
                                                          G_TYPE_BOOLEAN, TRUE, "source-id",
                                                          G_TYPE_UINT, id, NULL)));
}

static void finish(GstElement *bin, GstBus *bus)
{
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);
    if (bus) {
        gst_bus_set_flushing(bus, TRUE);
        gst_object_unref(bus);
    }
}

/* ---- tests without a source factory ---- */

static guint g_warnings;
static void count_warning(const gchar *d, GLogLevelFlags l, const gchar *m, gpointer u)
{
    (void)d;
    (void)l;
    (void)u;
    if (strstr(m, "invalid"))
        g_warnings++;
}

static void test_invalid_property_id(void)
{
    GstElement *e = make_bin(NULL);
    GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "max-batch-size");
    GObjectClass *owner = g_type_class_peek(ps->owner_type);
    GValue v = G_VALUE_INIT;
    guint h = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_warning, NULL);
    g_value_init(&v, G_TYPE_UINT);
    g_value_set_uint(&v, 9);
    g_warnings = 0;
    owner->set_property(G_OBJECT(e), 4242, &v, ps);
    owner->get_property(G_OBJECT(e), 4242, &v, ps);
    CHECK(g_warnings == 2, "unknown property ids warn on set and get");
    guint mbs = 0;
    g_object_get(e, "max-batch-size", &mbs, NULL);
    CHECK(mbs == 4 && g_value_get_uint(&v) == 9, "unknown property ids change nothing");
    g_value_unset(&v);
    g_log_remove_handler(NULL, h);
    gst_object_unref(e);
}

/* A port string beyond the unsigned range must not wrap into a small port. */
static void test_port_out_of_range(void)
{
    GstElement *e = make_bin(NULL);
    gchar *port = NULL;
    g_object_set(e, "port", "99999999999", NULL);
    g_object_get(e, "port", &port, NULL);
    CHECK(port && strtoull(port, NULL, 10) > 65535u, "out-of-range port does not wrap");
    g_free(port);
    gst_object_unref(e);
}

/* Before READY there is no nvstreammux: REST stream add and mux updates fail. */
static void test_rest_before_ready(void)
{
    GstElement *e = make_bin(NULL);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 500, "stream add before READY is a 500");
    CHECK(!gst_nv_multi_uri_src_bin_rest_set_mux_prop(e, "batched-push-timeout", "1000"),
          "mux update before READY fails");
    CHECK(!gst_nv_multi_uri_src_bin_rest_set_source_prop(e, NULL, "nvv4l2decoder",
                                                         "drop-frame-interval", NULL, "1"),
          "source update without a stream id fails");
    CHECK(!gst_nv_multi_uri_src_bin_rest_set_source_prop(e, "", "nvv4l2decoder",
                                                         "drop-frame-interval", NULL, "1"),
          "source update with an empty stream id fails");
    gst_object_unref(e);
}

/* The bin's src pad must ghost nvstreammux src; a failure is retryable. */
static gboolean ghosts_mux_src(GstElement *bin)
{
    GstPad *src = gst_element_get_static_pad(bin, "src");
    GstPad *target = src ? gst_ghost_pad_get_target(GST_GHOST_PAD(src)) : NULL;
    gboolean ok = target && GST_PAD_DIRECTION(target) == GST_PAD_SRC &&
                  G_TYPE_CHECK_INSTANCE_TYPE(GST_OBJECT_PARENT(target), mux_get_type());
    if (target)
        gst_object_unref(target);
    if (src)
        gst_object_unref(src);
    return ok;
}

static void test_mux_src_failures_retry(void)
{
    gboolean *modes[] = {&g_mux_no_src, &g_mux_src_linked};
    const char *what[] = {"nvstreammux without src: READY fails",
                          "nvstreammux src that cannot be ghosted: READY fails"};
    for (guint i = 0; i < G_N_ELEMENTS(modes); i++) {
        GstElement *e = make_bin(NULL);
        g_signal_connect(e, "element-added", G_CALLBACK(link_mux_src_elsewhere), NULL);
        *modes[i] = TRUE;
        CHECK(gst_element_set_state(e, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE, what[i]);
        *modes[i] = FALSE;
        CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
              "retry with a working nvstreammux reaches READY");
        CHECK(ghosts_mux_src(e), "after the retry the bin src pad ghosts nvstreammux src");
        finish(e, NULL);
    }

    /* nvstreammux itself refusing NULL->READY, then accepting it. */
    GstElement *e = make_bin(NULL);
    g_mux_fail_ready = TRUE;
    CHECK(gst_element_set_state(e, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "nvstreammux failing NULL->READY fails the bin");
    g_mux_fail_ready = FALSE;
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "retry reaches READY");
    CHECK(ghosts_mux_src(e), "retry keeps the nvstreammux src ghost");
    finish(e, NULL);
}

static void test_no_source_factory(void)
{
    GstElement *e = make_bin(NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 500, "no nvurisrcbin: stream add is a 500");
    CHECK(n_sources(e, NULL) == 0, "no source recorded");
    finish(e, NULL);
}

/* ---- tests with the stand-in nvurisrcbin ---- */

static void test_busy_mux_pad_skipped(void)
{
    uri_reset();
    GstElement *e = make_bin(NULL);
    gst_element_set_state(e, GST_STATE_READY);
    GstElement *mux = gst_bin_get_by_name(GST_BIN(e), "mux");
    GstPad *taken = mux ? gst_element_request_pad_simple(mux, "sink_0") : NULL;
    CHECK(taken != NULL, "application holds nvstreammux sink_0");
    guint id = G_MAXUINT;
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add");
    CHECK(n_sources(e, &id) == 1 && id == 1, "source id skips the busy sink_0");
    if (taken) {
        gst_element_release_request_pad(mux, taken);
        gst_object_unref(taken);
    }
    if (mux)
        gst_object_unref(mux);
    finish(e, NULL);
}

/* rest.h: a stream add may carry no camera id; the source has none. */
static void test_add_without_camera_id(void)
{
    uri_reset();
    GstElement *e = make_bin(NULL);
    gst_element_set_state(e, GST_STATE_READY);
    CHECK(rest_add(e, "file:///a.mp4", NULL) == 200, "stream add without a camera id");
    CHECK(rest_add(e, "file:///b.mp4", NULL) == 200, "a second one is not a duplicate");
    GList *l = gst_nv_multi_uri_src_bin_rest_sources(e);
    CHECK(g_list_length(l) == 2 && ((GstNvMultiUriSourceInfo *)l->data)->sensor_id == NULL,
          "sources have no sensor id");
    g_list_free_full(l, gst_nv_multi_uri_source_info_free);
    finish(e, NULL);
}

static void test_mux_refuses_sink(void)
{
    uri_reset();
    g_mux_refuse_request = TRUE;
    GstElement *e = make_bin(NULL);
    gst_element_set_state(e, GST_STATE_READY);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add");
    GstElement *u = uribin_of(e, 0);
    GstPad *vsrc = u ? gst_element_get_static_pad(u, "vsrc_0") : NULL;
    CHECK(vsrc && !gst_pad_is_linked(vsrc), "refused nvstreammux sink: vsrc_0 stays unlinked");
    if (vsrc)
        gst_object_unref(vsrc);
    if (u)
        gst_object_unref(u);
    uri_reset();
    finish(e, NULL);
}

static void test_incompatible_vsrc(void)
{
    uri_reset();
    g_uri_audio = TRUE;
    GstElement *e = make_bin(NULL);
    gst_element_set_state(e, GST_STATE_READY);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add");
    GstElement *u = uribin_of(e, 0);
    GstPad *vsrc = u ? gst_element_get_static_pad(u, "vsrc_0") : NULL;
    CHECK(vsrc && !gst_pad_is_linked(vsrc), "caps nvstreammux refuses: vsrc_0 not linked");
    if (vsrc)
        gst_object_unref(vsrc);
    if (u)
        gst_object_unref(u);
    uri_reset();
    finish(e, NULL);
}

/* One nvstreammux sink per source: a second video pad is not batched. */
static void test_second_video_pad_ignored(void)
{
    uri_reset();
    GstElement *e = make_bin(NULL);
    gst_element_set_state(e, GST_STATE_READY);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add");
    GstElement *u = uribin_of(e, 0);
    GstPad *second = u ? uri_add_vsrc(u, "vsrc_1") : NULL;
    CHECK(second && !gst_pad_is_linked(second), "second vsrc pad is not linked to nvstreammux");
    GstElement *mux = gst_bin_get_by_name(GST_BIN(e), "mux");
    CHECK(mux && mux->numsinkpads == 1, "nvstreammux keeps one sink for the source");
    if (mux)
        gst_object_unref(mux);
    if (u)
        gst_object_unref(u);
    finish(e, NULL);
}

/* An ERROR with no GError is not a source-open failure: it stays an ERROR and
 * the source stays. */
static void test_error_without_gerror(void)
{
    uri_reset();
    GstBus *bus = NULL;
    GstElement *e = make_bin(&bus);
    gst_element_set_state(e, GST_STATE_READY);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add");
    GstElement *u = uribin_of(e, 0);
    if (u) {
        gst_element_post_message(u, gst_message_new_error(GST_OBJECT(u), NULL, "no detail"));
        gst_object_unref(u);
    }
    GstMessage *m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR | GST_MESSAGE_WARNING);
    CHECK(m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR, "the ERROR is not turned into a WARNING");
    if (m)
        gst_message_unref(m);
    CHECK(n_sources(e, NULL) == 1, "the source is not removed");
    finish(e, bus);
}

/* A child name already taken: the new source cannot join the bin. */
static void test_source_name_clash(void)
{
    uri_reset();
    g_uri_static_vsrc = FALSE;
    GstElement *probe = gst_element_factory_make("nvurisrcbin", NULL);
    const gchar *name = GST_OBJECT_NAME(probe);
    gsize digits = strspn(name + strcspn(name, "0123456789"), "0123456789");
    guint n = (guint)strtoul(name + strcspn(name, "0123456789"), NULL, 10);
    gchar *prefix = g_strndup(name, strcspn(name, "0123456789"));
    gchar *next = g_strdup_printf("%s%u", prefix, n + 1);
    CHECK(digits > 0, "default element names end in a counter");
    gst_object_unref(gst_object_ref_sink(probe));
    GstElement *e = make_bin(NULL);
    gst_element_set_state(e, GST_STATE_READY);
    gst_bin_add(GST_BIN(e), gst_element_factory_make("identity", next));
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 500, "source that cannot join: stream add 500");
    CHECK(n_sources(e, NULL) == 0, "no source recorded");
    g_free(prefix);
    g_free(next);
    finish(e, NULL);
}

/* A decoder update iterates the source's children; a concurrent change of
 * that child list (RESYNC) restarts the walk. */
static void test_source_prop_resync(void)
{
    uri_reset();
    GstElement *e = make_bin(NULL);
    gst_element_set_state(e, GST_STATE_READY);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add");
    GstElement *u = uribin_of(e, 0);
    GstElement *child = gst_element_factory_make("identity", NULL);
    if (u)
        gst_bin_add(GST_BIN(u), child);
    g_resync_once = TRUE;
    CHECK(
        gst_nv_multi_uri_src_bin_rest_set_source_prop(e, "0", "identity", "silent", NULL, "false"),
        "source property update succeeds across a RESYNC");
    gboolean silent = TRUE;
    g_object_get(child, "silent", &silent, NULL);
    CHECK(!silent, "the element inside the source got the value");
    g_resync_once = FALSE;
    if (u)
        gst_object_unref(u);
    finish(e, NULL);
}

static GstFlowReturn keep_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)parent;
    g_object_set_data_full(G_OBJECT(pad), "buf", buf, (GDestroyNotify)gst_buffer_unref);
    return GST_FLOW_OK;
}

/* Buffers without NvDsBatchMeta leave the bin as they are. */
static void test_buffer_without_batch_meta(void)
{
    uri_reset();
    GstElement *e = make_bin(NULL);
    GstPad *out = gst_pad_new("out", GST_PAD_SINK);
    gst_pad_set_chain_function(out, keep_chain);
    GstPad *src = gst_element_get_static_pad(e, "src");
    gst_pad_link(src, out);
    gst_pad_set_active(out, TRUE);
    gst_element_set_state(e, GST_STATE_PAUSED);
    GstElement *mux = gst_bin_get_by_name(GST_BIN(e), "mux");
    GstPad *muxsrc = gst_element_get_static_pad(mux, "src");
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(muxsrc, gst_event_new_stream_start("s"));
    gst_pad_push_event(muxsrc, gst_event_new_segment(&seg));
    GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
    CHECK(gst_pad_push(muxsrc, gst_buffer_ref(b)) == GST_FLOW_OK, "buffer flows");
    GstBuffer *got = g_object_get_data(G_OBJECT(out), "buf");
    CHECK(got == b, "buffer without batch meta passes unchanged");
    gst_buffer_unref(b);
    gst_object_unref(muxsrc);
    gst_object_unref(mux);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_unlink(src, out);
    gst_object_unref(src);
    gst_object_unref(out);
    gst_object_unref(e);
}

/* "attempt-exceeded" and EOS for the same source: removed once. The second
 * source is created while the bin holds its source lock, so both reasons
 * arrive before the removal worker can tear source 0 down. */
static GstElement *g_first;
static void race_attempt_and_eos(GstElement *uribin)
{
    (void)uribin;
    g_uri_init_hook = NULL;
    GstPad *vsrc = gst_element_get_static_pad(g_first, "vsrc_0");
    post_attempt_exceeded(g_first, 0);
    gst_pad_push_event(vsrc, gst_event_new_eos());
    gst_object_unref(vsrc);
}

static void test_attempt_exceeded_and_eos_remove_once(void)
{
    uri_reset();
    GstBus *bus = NULL;
    GstElement *e = make_bin(&bus);
    gst_element_set_state(e, GST_STATE_PAUSED);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add 0");
    g_first = uribin_of(e, 0);
    GstPad *vsrc = g_first ? gst_element_get_static_pad(g_first, "vsrc_0") : NULL;
    CHECK(vsrc && gst_pad_is_linked(vsrc), "source 0 linked to nvstreammux");
    if (vsrc) {
        GstSegment seg;
        gst_segment_init(&seg, GST_FORMAT_TIME);
        gst_pad_push_event(vsrc, gst_event_new_stream_start("s0"));
        gst_pad_push_event(vsrc, gst_event_new_segment(&seg));
        gst_object_unref(vsrc);
    }
    g_uri_init_hook = race_attempt_and_eos;
    CHECK(rest_add(e, "file:///b.mp4", "cam1") == 200, "stream add 1");
    CHECK(count_messages(bus, "stream-remove", 0, 500) == 1, "source 0 removed exactly once");
    CHECK(n_sources(e, NULL) == 1, "source 1 remains");
    if (g_first)
        gst_object_unref(g_first);
    g_first = NULL;
    finish(e, bus);
}

/* A source that gives up while the bin is shutting down is still removed once. */
static void give_up_on_shutdown(GstElement *uribin)
{
    g_uri_down_hook = NULL;
    post_attempt_exceeded(uribin, 0);
}

static void test_attempt_exceeded_during_shutdown(void)
{
    uri_reset();
    GstBus *bus = NULL;
    GstElement *e = make_bin(&bus);
    gst_element_set_state(e, GST_STATE_READY);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add");
    count_messages(bus, "stream-add", 0, 50);
    g_uri_down_hook = give_up_on_shutdown;
    gst_element_set_state(e, GST_STATE_NULL);
    CHECK(count_messages(bus, "stream-remove", 0, 200) == 1, "source removed exactly once");
    CHECK(n_sources(e, NULL) == 0, "no source left");
    uri_reset();
    finish(e, bus);
}

/* REST stream remove while the source's streaming thread is parked inside
 * nvstreammux (full pad queue, slow downstream): DS flushes the mux sink pad
 * first, so the answer comes at once. Without the flush the removal waits on
 * the sink STREAM_LOCK the parked chain holds. */
static gpointer push_one(gpointer data)
{
    GstPad *vsrc = data;
    return GINT_TO_POINTER(gst_pad_push(vsrc, gst_buffer_new_allocate(NULL, 16, NULL)));
}

typedef struct {
    GstElement *bin;
    guint http;
    gint done; /* atomic */
} RemoveJob;

static gpointer remove_thread(gpointer data)
{
    RemoveJob *job = data;
    const gchar *log = NULL;
    job->http = gst_nv_multi_uri_src_bin_rest_stream(job->bin, "camera_remove", "file:///a.mp4",
                                                     "cam0", "cam", &log);
    g_atomic_int_set(&job->done, TRUE);
    return NULL;
}

static void test_remove_flushes_parked_mux_chain(void)
{
    uri_reset();
    GstBus *bus = NULL;
    GstElement *e = make_bin(&bus);
    gst_element_set_state(e, GST_STATE_PAUSED);
    CHECK(rest_add(e, "file:///a.mp4", "cam0") == 200, "stream add");
    GstElement *u = uribin_of(e, 0);
    GstPad *vsrc = u ? gst_element_get_static_pad(u, "vsrc_0") : NULL;
    CHECK(vsrc && gst_pad_is_linked(vsrc), "source linked to nvstreammux");
    if (!vsrc) {
        if (u)
            gst_object_unref(u);
        finish(e, bus);
        return;
    }
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(vsrc, gst_event_new_stream_start("s0"));
    gst_pad_push_event(vsrc, gst_event_new_segment(&seg));
    g_mux_hold_chain = TRUE;
    GThread *pusher = g_thread_new("standin-push", push_one, vsrc);
    gint64 end = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (!g_atomic_int_get(&g_mux_in_chain) && g_get_monotonic_time() < end)
        g_usleep(1000);
    CHECK(g_atomic_int_get(&g_mux_in_chain), "source thread parked in nvstreammux chain");
    RemoveJob job = {e, 0, 0};
    GThread *remover = g_thread_new("standin-remove", remove_thread, &job);
    end = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    while (!g_atomic_int_get(&job.done) && g_get_monotonic_time() < end)
        g_usleep(1000);
    CHECK(g_atomic_int_get(&job.done), "REST stream remove answers within 3 s");
    g_thread_join(remover);
    CHECK(job.http == 200, "REST stream remove succeeds");
    CHECK(GPOINTER_TO_INT(g_thread_join(pusher)) == GST_FLOW_FLUSHING,
          "the parked chain leaves with FLUSHING");
    g_mux_hold_chain = FALSE;
    CHECK(count_messages(bus, "stream-remove", 0, 200) == 1, "one stream-remove");
    CHECK(n_sources(e, NULL) == 0, "no source left");
    gst_object_unref(vsrc);
    gst_object_unref(u);
    finish(e, bus);
}

/* GST_PLUGIN_DEFINE also exports gst_plugin_nvmultiurisrcbin_register() for
 * applications that link the plugin and register it statically. */
static int run_static(const char *path)
{
    void *dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    void (*reg)(void) =
        dl ? (void (*)(void))dlsym(dl, "gst_plugin_nvmultiurisrcbin_register") : NULL;
    CHECK(reg != NULL, "gst_plugin_nvmultiurisrcbin_register exported");
    if (reg) {
        reg();
        GstPlugin *plugin = gst_registry_find_plugin(gst_registry_get(), "nvmultiurisrcbin");
        CHECK(plugin != NULL && gst_plugin_get_filename(plugin) == NULL,
              "static registration: plugin without a file");
        if (plugin)
            gst_object_unref(plugin);
        GstElement *e = gst_element_factory_make("nvmultiurisrcbin", NULL);
        CHECK(e != NULL, "static registration provides nvmultiurisrcbin");
        if (e)
            gst_object_unref(e);
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultiurisrcbin --static: all checks passed\n");
    return 0;
}

#define RUN(t)                                                                                     \
    do {                                                                                           \
        fprintf(stderr, "-- %s\n", #t);                                                            \
        t();                                                                                       \
    } while (0)

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc == 3 && strcmp(argv[1], "--static") == 0)
        return run_static(argv[2]);
    CHECK(gst_nv_multi_uri_src_bin_register(NULL), "register nvmultiurisrcbin");
    CHECK(gst_element_factory_find("nvstreammux") == NULL &&
              gst_element_factory_find("nvurisrcbin") == NULL,
          "no real nvstreammux / nvurisrcbin in this process");
    CHECK(gst_element_register(NULL, "nvstreammux", GST_RANK_PRIMARY, mux_get_type()),
          "register stand-in nvstreammux");
    RUN(test_invalid_property_id);
    RUN(test_port_out_of_range);
    RUN(test_rest_before_ready);
    RUN(test_mux_src_failures_retry);
    RUN(test_no_source_factory);
    CHECK(gst_element_register(NULL, "nvurisrcbin", GST_RANK_PRIMARY, uri_get_type()),
          "register stand-in nvurisrcbin");
    RUN(test_busy_mux_pad_skipped);
    RUN(test_add_without_camera_id);
    RUN(test_mux_refuses_sink);
    RUN(test_incompatible_vsrc);
    RUN(test_second_video_pad_ignored);
    RUN(test_error_without_gerror);
    RUN(test_source_name_clash);
    RUN(test_source_prop_resync);
    RUN(test_buffer_without_batch_meta);
    RUN(test_attempt_exceeded_and_eos_remove_once);
    RUN(test_attempt_exceeded_during_shutdown);
    RUN(test_remove_flushes_parked_mux_chain);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultiurisrcbin_standin: all checks passed\n");
    return 0;
}
