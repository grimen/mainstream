/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & edge-case tests for nvurisrcbin.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "gst-nvdssr.h"
#include "gstnvurisrcbin.h"

/* ---- Fake element with varied property types for set_uint/int/str_prop ---- */

typedef struct {
    GstElement parent;
    gint latency_enum;
    gchar *udp_str;
    guint bufmode_uint;
    gchar *bufmode_str;
} FakePropElem;

typedef struct {
    GstElementClass parent_class;
} FakePropElemClass;

static GType fake_enum_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue vals[] = {{0, "a", "a"}, {100, "b", "b"}, {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("FakeUriPropEnum", vals);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

G_DEFINE_TYPE(FakePropElem, fake_prop_elem, GST_TYPE_ELEMENT);

static void fake_prop_set(GObject *obj, guint id, const GValue *val, GParamSpec *pspec)
{
    FakePropElem *self = (FakePropElem *)obj;
    (void)pspec;
    if (id == 1)
        self->latency_enum = g_value_get_enum(val);
    else if (id == 2) {
        g_free(self->udp_str);
        self->udp_str = g_value_dup_string(val);
    }
    else if (id == 3)
        self->bufmode_uint = g_value_get_uint(val);
}

static void fake_prop_get(GObject *obj, guint id, GValue *val, GParamSpec *pspec)
{
    FakePropElem *self = (FakePropElem *)obj;
    (void)pspec;
    if (id == 1)
        g_value_set_enum(val, self->latency_enum);
    else if (id == 2)
        g_value_set_string(val, self->udp_str);
    else if (id == 3)
        g_value_set_uint(val, self->bufmode_uint);
}

static void fake_prop_finalize(GObject *obj)
{
    FakePropElem *self = (FakePropElem *)obj;
    g_free(self->udp_str);
    G_OBJECT_CLASS(fake_prop_elem_parent_class)->finalize(obj);
}

static void fake_prop_elem_class_init(FakePropElemClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->set_property = fake_prop_set;
    oc->get_property = fake_prop_get;
    oc->finalize = fake_prop_finalize;
    g_object_class_install_property(oc, 1,
                                    g_param_spec_enum("latency", "latency", "latency",
                                                      fake_enum_get_type(), 0, G_PARAM_READWRITE));
    g_object_class_install_property(
        oc, 2, g_param_spec_string("udp-buffer-size", "ubs", "ubs", NULL, G_PARAM_READWRITE));
    g_object_class_install_property(
        oc, 3, g_param_spec_uint("buffer-mode", "bm", "bm", 0, 100, 0, G_PARAM_READWRITE));
}

static void fake_prop_elem_init(FakePropElem *self)
{
    (void)self;
}

typedef struct {
    GstElement parent;
    gchar *bm_str;
} FakePropElem2;
typedef struct {
    GstElementClass parent_class;
} FakePropElem2Class;
G_DEFINE_TYPE(FakePropElem2, fake_prop_elem2, GST_TYPE_ELEMENT);

static void fake_prop2_set(GObject *obj, guint id, const GValue *val, GParamSpec *pspec)
{
    FakePropElem2 *self = (FakePropElem2 *)obj;
    (void)pspec;
    if (id == 1) {
        g_free(self->bm_str);
        self->bm_str = g_value_dup_string(val);
    }
}

static void fake_prop2_get(GObject *obj, guint id, GValue *val, GParamSpec *pspec)
{
    FakePropElem2 *self = (FakePropElem2 *)obj;
    (void)pspec;
    if (id == 1)
        g_value_set_string(val, self->bm_str);
}

static void fake_prop2_finalize(GObject *obj)
{
    g_free(((FakePropElem2 *)obj)->bm_str);
    G_OBJECT_CLASS(fake_prop_elem2_parent_class)->finalize(obj);
}

static void fake_prop_elem2_class_init(FakePropElem2Class *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->set_property = fake_prop2_set;
    oc->get_property = fake_prop2_get;
    oc->finalize = fake_prop2_finalize;
    g_object_class_install_property(
        oc, 1, g_param_spec_string("buffer-mode", "bm", "bm", NULL, G_PARAM_READWRITE));
}

static void fake_prop_elem2_init(FakePropElem2 *self)
{
    (void)self;
}

/* ---- Linker --wrap fault-injection hooks ---- */

static const char *g_fail_factory_find = NULL;
static int g_fail_factory_find_at = 0;
static const char *g_fail_make_factory = NULL;
static const char *g_fail_make_name = NULL;
static const char *g_fail_static_pad_elem = NULL;
static const char *g_fail_static_pad_name = NULL;
static int g_fail_ghost_pad = 0;
static int g_fail_link_at = 0;
static const char *g_fail_link_dest_name = NULL;
static int g_fail_pad_link = 0;
static int g_fail_caps_from_string_at = 0;
static int g_force_caps_empty_at = 0;
static int g_fail_push_seek = 0;
static int g_iter_resync_once = 0;
static int g_iter_seen_ok = 0;

static int g_fail_sr_create = 0;
static int g_fail_sr_start = 0;
static int g_fail_sr_stop = 0;
static NvDsSRCallbackFunc g_captured_sr_cb = NULL;

static GstElementCallAsyncFunc g_captured_async_fn = NULL;
static GstElement *g_captured_async_elem = NULL;
static gpointer g_captured_async_user = NULL;
static int g_defer_async = 0;

static void reset_hooks(void)
{
    g_fail_factory_find = NULL;
    g_fail_factory_find_at = 0;
    g_fail_make_factory = NULL;
    g_fail_make_name = NULL;
    g_fail_static_pad_elem = NULL;
    g_fail_static_pad_name = NULL;
    g_fail_ghost_pad = 0;
    g_fail_link_at = 0;
    g_fail_link_dest_name = NULL;
    g_fail_pad_link = 0;
    g_fail_caps_from_string_at = 0;
    g_force_caps_empty_at = 0;
    g_fail_push_seek = 0;
    g_iter_resync_once = 0;
    g_iter_seen_ok = 0;
    g_fail_sr_create = 0;
    g_fail_sr_start = 0;
    g_fail_sr_stop = 0;
    g_captured_sr_cb = NULL;
    g_captured_async_fn = NULL;
    g_captured_async_elem = NULL;
    g_captured_async_user = NULL;
    g_defer_async = 0;
}

extern GstElementFactory *__real_gst_element_factory_find(const gchar *name);
GstElementFactory *__wrap_gst_element_factory_find(const gchar *name)
{
    if (g_fail_factory_find && name && strcmp(name, g_fail_factory_find) == 0) {
        if (g_fail_factory_find_at <= 1) {
            g_fail_factory_find = NULL;
            g_fail_factory_find_at = 0;
            return NULL;
        }
        g_fail_factory_find_at--;
    }
    return __real_gst_element_factory_find(name);
}

extern GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    if (g_fail_make_factory && factoryname && strcmp(factoryname, g_fail_make_factory) == 0)
        return NULL;
    if (g_fail_make_name && name && strcmp(name, g_fail_make_name) == 0)
        return NULL;
    return __real_gst_element_factory_make(factoryname, name);
}

extern GstPad *__real_gst_element_get_static_pad(GstElement *element, const gchar *name);
GstPad *__wrap_gst_element_get_static_pad(GstElement *element, const gchar *name)
{
    const gchar *ename = element ? GST_ELEMENT_NAME(element) : NULL;
    if (g_fail_static_pad_elem && ename && strcmp(ename, g_fail_static_pad_elem) == 0 &&
        (!g_fail_static_pad_name || (name && strcmp(name, g_fail_static_pad_name) == 0))) {
        g_fail_static_pad_elem = NULL;
        g_fail_static_pad_name = NULL;
        return NULL;
    }
    return __real_gst_element_get_static_pad(element, name);
}

extern GstPad *__real_gst_ghost_pad_new_from_template(const gchar *name, GstPad *target,
                                                      GstPadTemplate *templ);
GstPad *__wrap_gst_ghost_pad_new_from_template(const gchar *name, GstPad *target,
                                               GstPadTemplate *templ)
{
    if (g_fail_ghost_pad > 0) {
        g_fail_ghost_pad--;
        return NULL;
    }
    return __real_gst_ghost_pad_new_from_template(name, target, templ);
}

extern gboolean __real_gst_element_link(GstElement *src, GstElement *dest);
gboolean __wrap_gst_element_link(GstElement *src, GstElement *dest)
{
    if (g_fail_link_dest_name && dest && GST_ELEMENT_NAME(dest) &&
        strcmp(GST_ELEMENT_NAME(dest), g_fail_link_dest_name) == 0) {
        g_fail_link_dest_name = NULL;
        return FALSE;
    }
    if (g_fail_link_at > 0 && --g_fail_link_at == 0)
        return FALSE;
    return __real_gst_element_link(src, dest);
}

extern GstPadLinkReturn __real_gst_pad_link(GstPad *srcpad, GstPad *sinkpad);
GstPadLinkReturn __wrap_gst_pad_link(GstPad *srcpad, GstPad *sinkpad)
{
    if (g_fail_pad_link > 0) {
        g_fail_pad_link--;
        return GST_PAD_LINK_REFUSED;
    }
    return __real_gst_pad_link(srcpad, sinkpad);
}

extern GstCaps *__real_gst_caps_from_string(const gchar *string);
GstCaps *__wrap_gst_caps_from_string(const gchar *string)
{
    if (g_fail_caps_from_string_at > 0 && --g_fail_caps_from_string_at == 0)
        return NULL;
    return __real_gst_caps_from_string(string);
}

extern gboolean __real_gst_caps_is_empty(const GstCaps *caps);
gboolean __wrap_gst_caps_is_empty(const GstCaps *caps)
{
    if (g_force_caps_empty_at > 0 && --g_force_caps_empty_at == 0)
        return TRUE;
    return __real_gst_caps_is_empty(caps);
}

extern gboolean __real_gst_pad_push_event(GstPad *pad, GstEvent *event);
gboolean __wrap_gst_pad_push_event(GstPad *pad, GstEvent *event)
{
    if (g_fail_push_seek > 0 && event && GST_EVENT_TYPE(event) == GST_EVENT_SEEK) {
        g_fail_push_seek--;
        gst_event_unref(event);
        return FALSE;
    }
    return __real_gst_pad_push_event(pad, event);
}

extern GstIteratorResult __real_gst_iterator_next(GstIterator *it, GValue *elem);
GstIteratorResult __wrap_gst_iterator_next(GstIterator *it, GValue *elem)
{
    if (g_iter_resync_once && g_iter_seen_ok) {
        g_iter_resync_once = 0;
        return GST_ITERATOR_RESYNC;
    }
    GstIteratorResult r = __real_gst_iterator_next(it, elem);
    if (g_iter_resync_once && r == GST_ITERATOR_OK)
        g_iter_seen_ok = 1;
    return r;
}

extern void __real_gst_element_call_async(GstElement *element, GstElementCallAsyncFunc func,
                                          gpointer user_data, GDestroyNotify destroy_notify);
void __wrap_gst_element_call_async(GstElement *element, GstElementCallAsyncFunc func,
                                   gpointer user_data, GDestroyNotify destroy_notify)
{
    if (g_defer_async) {
        g_captured_async_fn = func;
        g_captured_async_elem = element;
        g_captured_async_user = user_data;
        if (destroy_notify)
            destroy_notify(user_data);
        return;
    }
    __real_gst_element_call_async(element, func, user_data, destroy_notify);
}

extern NvDsSRStatus __real_NvDsSRCreate(NvDsSRContext **ctx, NvDsSRInitParams *params);
NvDsSRStatus __wrap_NvDsSRCreate(NvDsSRContext **ctx, NvDsSRInitParams *params)
{
    if (params && params->callback)
        g_captured_sr_cb = params->callback;
    if (g_fail_sr_create) {
        g_fail_sr_create = 0;
        return NVDSSR_STATUS_ERROR;
    }
    return __real_NvDsSRCreate(ctx, params);
}

extern NvDsSRStatus __real_NvDsSRStart(NvDsSRContext *ctx, NvDsSRSessionId *sessionId,
                                       guint startTime, guint duration, gpointer userData);
NvDsSRStatus __wrap_NvDsSRStart(NvDsSRContext *ctx, NvDsSRSessionId *sessionId, guint startTime,
                                guint duration, gpointer userData)
{
    if (g_fail_sr_start) {
        g_fail_sr_start = 0;
        return NVDSSR_STATUS_ERROR;
    }
    return __real_NvDsSRStart(ctx, sessionId, startTime, duration, userData);
}

extern NvDsSRStatus __real_NvDsSRStop(NvDsSRContext *ctx, NvDsSRSessionId sessionId);
NvDsSRStatus __wrap_NvDsSRStop(NvDsSRContext *ctx, NvDsSRSessionId sessionId)
{
    if (g_fail_sr_stop) {
        g_fail_sr_stop = 0;
        return NVDSSR_STATUS_ERROR;
    }
    return __real_NvDsSRStop(ctx, sessionId);
}

/* ---- Helpers ---- */

static GstPad *make_pad_with_caps(const char *caps_str, gboolean set_current)
{
    GstPad *pad = gst_pad_new("src_test", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    if (caps_str) {
        GstCaps *c = gst_caps_from_string(caps_str);
        if (set_current)
            gst_pad_set_caps(pad, c);
        else {
            GstPadTemplate *tmpl = gst_pad_template_new("src_test", GST_PAD_SRC, GST_PAD_ALWAYS, c);
            gst_object_unref(pad);
            pad = gst_pad_new_from_template(tmpl, "src_test");
            gst_object_unref(tmpl);
            gst_pad_set_active(pad, TRUE);
        }
        gst_caps_unref(c);
    }
    return pad;
}

static GstElement *make_ready_uri_bin(const char *uri)
{
    GstElement *bin = gst_element_factory_make("nvurisrcbin", NULL);
    assert(bin);
    g_object_set(bin, "uri", uri, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    return bin;
}

static GstElement *get_src_elem(GstElement *bin)
{
    return gst_bin_get_by_name(GST_BIN(bin), "nvurisrc_bin_src_elem");
}

/* ---- Tests ---- */

static void test_plugin_module(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = dlopen(URISRCBIN_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            fprintf(stderr, "dlopen failed: %s\n", dlerror());
            exit(1);
        }
        typedef const GstPluginDesc *(*get_desc_fn)(void);
        typedef void (*reg_fn)(void);
        get_desc_fn gd = (get_desc_fn)dlsym(h, "gst_plugin_nvurisrcbin_get_desc");
        reg_fn rf = (reg_fn)dlsym(h, "gst_plugin_nvurisrcbin_register");
        if (!gd || !rf || !gd())
            exit(2);
        rf();
        dlclose(h);
        exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void test_prop_helpers_and_autoplug(void)
{
    reset_hooks();
    GstElement *bin = make_ready_uri_bin("file:///tmp/nonexistent.mp4");
    GstElement *src_elem = get_src_elem(bin);
    assert(src_elem);

    /* Trigger on_source_setup with FakePropElem (enum latency, string udp-buffer-size,
     * uint buffer-mode) -> hits lines 335-336, 338-339, 357 */
    g_object_set(bin, "latency", 100, "buffer-mode", 1, NULL);
    GstElement *fp1 = GST_ELEMENT(g_object_new(fake_prop_elem_get_type(), NULL));
    g_signal_emit_by_name(src_elem, "source-setup", fp1);
    gst_object_unref(fp1);

    /* Trigger on_source_setup with FakePropElem2 (string buffer-mode) -> hits lines 361-362 */
    GstElement *fp2 = GST_ELEMENT(g_object_new(fake_prop_elem2_get_type(), NULL));
    g_signal_emit_by_name(src_elem, "source-setup", fp2);
    /* Also emit child-added with name "nvv4l2decoder0" lacking "sei-uuid" -> hits line 378 */
    g_signal_emit_by_name(src_elem, "child-added", fp2, "nvv4l2decoder0");
    /* Emit child-added with "fakesink0" -> hits line 493 */
    GstElement *fs = gst_element_factory_make("fakesink", "fakesink0");
    g_signal_emit_by_name(src_elem, "child-added", fs, "fakesink0");
    gst_object_unref(fs);
    gst_object_unref(fp2);

    /* fps_throttle_probe via simulate-fps-interval-ms + nvv4l2decoder child-added (442-449,
     * 466-469) */
    g_object_set(bin, "simulate-fps-interval-ms", 1u, NULL);
    GstElement *id_dec = gst_element_factory_make("identity", "nvv4l2decoder1");
    assert(id_dec);
    g_signal_emit_by_name(src_elem, "child-added", id_dec, "nvv4l2decoder1");
    GstPad *id_sink = gst_element_get_static_pad(id_dec, "sink");
    gst_element_set_state(id_dec, GST_STATE_PLAYING);
    gst_pad_set_active(id_sink, TRUE);
    gst_pad_send_event(id_sink, gst_event_new_stream_start("s"));
    gst_pad_chain(id_sink, gst_buffer_new_allocate(NULL, 16, NULL));
    gst_object_unref(id_sink);
    gst_element_set_state(id_dec, GST_STATE_NULL);
    gst_object_unref(id_dec);
    g_object_set(bin, "simulate-fps-interval-ms", 0u, NULL);

    /* on_autoplug_select paths:
     * 1. factory_exists("nvv4l2decoder") == FALSE -> line 386
     * 2. caps == NULL -> nvv4l2_handles_caps returns FALSE -> line 398
     * 3. factory_exists succeeds, nvv4l2_handles_caps factory_find fails -> line 401
     * 4. Video decoder factory (avdec_h264 or vah264dec or custom) with h264 caps -> SKIP (2)
     *    hits lines 436-437 */
    GstElementFactory *vdec_f = gst_element_factory_find("avdec_h264");
    if (!vdec_f)
        vdec_f = gst_element_factory_find("jpegdec");
    assert(vdec_f);
    GstPad *dummy_pad = gst_pad_new("p", GST_PAD_SRC);
    GstCaps *h264 = gst_caps_from_string("video/x-h264");
    gint res = -1;

    g_fail_factory_find = "nvv4l2decoder";
    g_fail_factory_find_at = 1;
    g_signal_emit_by_name(src_elem, "autoplug-select", dummy_pad, h264, vdec_f, &res);
    assert(res == 0);

    g_signal_emit_by_name(src_elem, "autoplug-select", dummy_pad, NULL, vdec_f, &res);
    assert(res == 0);

    g_fail_factory_find = "nvv4l2decoder";
    g_fail_factory_find_at = 2;
    g_signal_emit_by_name(src_elem, "autoplug-select", dummy_pad, h264, vdec_f, &res);
    assert(res == 0);

    g_signal_emit_by_name(src_elem, "autoplug-select", dummy_pad, h264, vdec_f, &res);
    assert(res == 2);

    gst_caps_unref(h264);
    gst_object_unref(dummy_pad);
    gst_object_unref(vdec_f);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);
    reset_hooks();
}

static void test_loop_probe_and_seek_faults(void)
{
    reset_hooks();
    GstElement *bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/loop.mp4", "file-loop", TRUE, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    GstElement *src_elem = get_src_elem(bin);

    /* Populate video so queue with loop_probe is created */
    GstPad *vpad = make_pad_with_caps("video/x-raw, format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vpad);
    GstElement *queue = gst_bin_get_by_name(GST_BIN(bin), "nvurisrc_bin_queue");
    assert(queue);
    GstPad *qsink = gst_element_get_static_pad(queue, "sink");
    gst_pad_unlink(vpad, qsink);
    gst_element_set_state(queue, GST_STATE_PLAYING);
    gst_pad_set_active(qsink, TRUE);
    gst_pad_send_event(qsink, gst_event_new_stream_start("loop-s"));

    /* Push SEGMENT with FORMAT_BYTES -> line 586 */
    GstSegment bseg;
    gst_segment_init(&bseg, GST_FORMAT_BYTES);
    gst_pad_send_event(qsink, gst_event_new_segment(&bseg));

    /* Push TIME segment with valid stop -> open-ended rewrite */
    GstSegment tseg;
    gst_segment_init(&tseg, GST_FORMAT_TIME);
    tseg.stop = 5 * GST_SECOND;
    gst_pad_send_event(qsink, gst_event_new_segment(&tseg));

    /* Push QOS event (upstream on sink pad) -> lines 597, 599 */
    gst_pad_push_event(qsink, gst_event_new_qos(GST_QOS_TYPE_OVERFLOW, 1.0, 0, 0));

    /* Push buffer with PTS & DURATION so loop_max_end > 0 */
    GstBuffer *b1 = gst_buffer_new_allocate(NULL, 64, NULL);
    GST_BUFFER_PTS(b1) = GST_SECOND;
    GST_BUFFER_DURATION(b1) = GST_SECOND;
    gst_pad_chain(qsink, b1);

    /* Trigger EOS with deferred async so we control loop_seek_to_start!
     * First pass: sets loop_offset = 2*GST_SECOND and loop_started = TRUE */
    g_defer_async = 1;
    gst_pad_send_event(qsink, gst_event_new_eos());
    assert(g_captured_async_fn != NULL);

    /* Push buffer with valid PTS AND DTS while loop_offset > 0 -> line 553 */
    GstBuffer *b2 = gst_buffer_new_allocate(NULL, 64, NULL);
    GST_BUFFER_PTS(b2) = 100;
    GST_BUFFER_DTS(b2) = 50;
    gst_pad_chain(qsink, b2);

    /* Run loop_seek_to_start with failing gst_pad_push_event(SEEK) -> lines 532-534
     * AND sends EOS while loop_give_up == TRUE -> line 570! */
    g_fail_push_seek = 1;
    g_captured_async_fn(g_captured_async_elem, g_captured_async_user);

    /* Now tear down bin (self->queue = NULL) and invoke loop_seek_to_start -> line 527 */
    gst_object_unref(qsink);
    gst_object_unref(queue);
    gst_object_unref(vpad);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    g_captured_async_fn(g_captured_async_elem, g_captured_async_user);

    gst_object_unref(bin);
    reset_hooks();
}

static void test_populate_video_and_audio_faults(void)
{
    /* 1. Empty caps & no-current-caps fallback (lines 885, 887-889) */
    reset_hooks();
    GstElement *bin = make_ready_uri_bin("file:///tmp/a.mp4");
    GstElement *src_elem = get_src_elem(bin);
    GstPad *empty_pad = make_pad_with_caps("EMPTY", FALSE);
    g_signal_emit_by_name(src_elem, "pad-added", empty_pad);
    gst_object_unref(empty_pad);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 2. queue factory make fails -> lines 759, 895 */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    g_fail_make_name = "nvurisrc_bin_queue";
    GstPad *vp = make_pad_with_caps("video/x-raw, format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 3. nvvidconv_accepts(!sink) (622) + videoconvert link fail (793-795) + nvvidconv link fail
     * (801-803) + second video pad (756) */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    g_fail_static_pad_elem = "nvurisrc_bin_nvvidconv_elem";
    g_fail_static_pad_name = "sink";
    g_fail_link_at = 1; /* fail queue->videoconvert (793-795) */
    vp = make_pad_with_caps("video/x-raw, format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    /* Second video pad hits line 756 */
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 4. nvvidconv link fail (801-803) + ghost_src(!src) (640, 835) */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    g_fail_link_at = 1; /* fail queue->nvvidconv */
    g_fail_static_pad_elem = "nvurisrc_bin_queue";
    g_fail_static_pad_name = "src";
    vp = make_pad_with_caps("video/x-raw, format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 5. caps_offer_device_memory empty guard (740) */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    g_force_caps_empty_at = 2; /* 1st in on_pad_added, 2nd in caps_offer_device_memory */
    vp = make_pad_with_caps("video/x-raw(memory:VAMemory), format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 6. device_caps creation fails (811, 813-815) */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    g_fail_make_name = "nvurisrc_bin_nvmm";
    vp = make_pad_with_caps("video/x-raw(memory:VAMemory), format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 7. device_caps nvmm string NULL (811-812, 815) */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    vp = make_pad_with_caps("video/x-raw(memory:VAMemory), format=NV12, width=64, height=64", TRUE);
    g_fail_caps_from_string_at = 1;
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 7b. device_caps normal success (823) */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    vp = make_pad_with_caps("video/x-raw(memory:VAMemory), format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 8. device_caps link fails (822) */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    g_fail_link_at = 2; /* 1st queue->nvvidconv OK, 2nd nvvidconv->device_caps fails */
    vp = make_pad_with_caps("video/x-raw(memory:VAMemory), format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 9. video pad link fails (838-840) */
    reset_hooks();
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    src_elem = get_src_elem(bin);
    g_fail_pad_link = 1;
    vp = make_pad_with_caps("video/x-raw, format=NV12, width=64, height=64", TRUE);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 10. Audio faults: factory make fail (856, 899), link fail (859), ghost fail (646, 863),
     * pad_link fail (866-868), and second audio pad (852) */
    GstPad *ap = make_pad_with_caps("audio/x-raw, format=S16LE, rate=44100, channels=2", TRUE);

    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/a.mp4", "disable-audio", FALSE, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    src_elem = get_src_elem(bin);
    g_fail_make_name = "nvurisrc_bin_audioconvert";
    g_signal_emit_by_name(src_elem, "pad-added", ap);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/a.mp4", "disable-audio", FALSE, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    src_elem = get_src_elem(bin);
    g_fail_link_at = 1;
    g_signal_emit_by_name(src_elem, "pad-added", ap);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/a.mp4", "disable-audio", FALSE, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    src_elem = get_src_elem(bin);
    g_fail_ghost_pad = 1;
    g_signal_emit_by_name(src_elem, "pad-added", ap);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/a.mp4", "disable-audio", FALSE, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    src_elem = get_src_elem(bin);
    g_fail_pad_link = 1;
    g_signal_emit_by_name(src_elem, "pad-added", ap);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* Audio OK + second audio pad (852) + iterator RESYNC on teardown (1001-1003) */
    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/a.mp4", "disable-audio", FALSE, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    src_elem = get_src_elem(bin);
    g_signal_emit_by_name(src_elem, "pad-added", ap);
    g_signal_emit_by_name(src_elem, "pad-added", ap);
    gst_object_unref(src_elem);
    g_iter_resync_once = 1;
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    gst_object_unref(ap);
    reset_hooks();
}

static void test_smart_record_faults(void)
{
    GstPad *vp = make_pad_with_caps("video/x-raw, format=NV12, width=64, height=64", TRUE);

    /* 1. NvDsSRCreate fails -> 695, 832 */
    reset_hooks();
    GstElement *bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/sr.mp4", "smart-record", 2, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    GstElement *src_elem = get_src_elem(bin);
    g_fail_sr_create = 1;
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 2. build_sr_branch element make fails -> 707 */
    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/sr.mp4", "smart-record", 2, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    src_elem = get_src_elem(bin);
    g_fail_make_name = "sr_tee";
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 3. build_sr_branch link fails -> 718 */
    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/sr.mp4", "smart-record", 2, NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    src_elem = get_src_elem(bin);
    g_fail_link_dest_name = "sr_tee";
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 4. build_sr_branch succeeds (if x264enc exists), test start-sr, stop-sr & sr_done
     * (652-656, 666, 669, 672-674) */
    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/sr.mp4", "smart-record", 2, "smart-rec-container", 1,
                 NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    src_elem = get_src_elem(bin);
    g_signal_emit_by_name(src_elem, "pad-added", vp);
    NvDsSRSessionId sess = 0;
    g_fail_sr_start = 1;
    g_signal_emit_by_name(bin, "start-sr", &sess, 0u, 2u, NULL);
    g_fail_sr_stop = 1;
    g_signal_emit_by_name(bin, "stop-sr", sess);
    g_signal_emit_by_name(bin, "stop-sr", sess);
    if (g_captured_sr_cb) {
        NvDsSRRecordingInfo rec_info = {0};
        g_captured_sr_cb(&rec_info, bin);
    }
    gst_object_unref(src_elem);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    gst_object_unref(vp);
    reset_hooks();
}

static void test_ipc_and_property_edges(void)
{
    /* 1. IPC nvunixfdsrc make failure -> 942, 944-945 */
    reset_hooks();
    GstElement *bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "ipc:///tmp/test_a.sock", NULL);
    g_fail_make_factory = "nvunixfdsrc";
    assert(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 2. IPC ghost_src failure -> 953, 955-956 */
    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "ipc:///tmp/test_a.sock", NULL);
    g_fail_ghost_pad = 1;
    assert(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 3. uridecodebin make failure -> 964, 966 */
    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "file:///tmp/x.mp4", NULL);
    g_fail_make_factory = "uridecodebin";
    assert(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 4. Live IPC property updates while READY -> lines 1096-1099, 1201, 1208-1211, 1217, 1223 */
    reset_hooks();
    bin = gst_element_factory_make("nvurisrcbin", NULL);
    g_object_set(bin, "uri", "ipc:///tmp/test_a.sock", NULL);
    assert(gst_element_set_state(bin, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE);
    g_object_set(bin, "uri", "ipc:///tmp/test_b.sock", "ipc-buffer-timestamp-copy", TRUE,
                 "ipc-socket-path", "/tmp/test_c.sock", "ipc-connection-attempts", 3,
                 "ipc-connection-interval", (guint64)500000, "rtsp-reconnect-attempts", 0,
                 "select-rtp-protocol", 4, "leaky", 2, "max-size-buffers", 10u,
                 "disable-passthrough", TRUE, "smart-rec-video-cache", 5u, "smart-rec-cache", 6u,
                 "smart-rec-mode", 1, "smart-rec-default-duration", 10u, "rtsp-reconnect-interval",
                 5u, "init-rtsp-reconnect-interval", 3u, "source-id", 7, "udp-buffer-size", 65536u,
                 "drop-on-latency", TRUE, NULL);
    g_object_set(bin, "ipc-socket-path", NULL, NULL);
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);

    /* 5. Live file:// URI update while READY (line 1094) + invalid property IDs */
    bin = make_ready_uri_bin("file:///tmp/a.mp4");
    g_object_set(bin, "uri", "file:///tmp/b.mp4", NULL);

    /* Invalid property IDs -> 1229-1231, 1353-1355 */
    GObjectClass *oc = G_OBJECT_GET_CLASS(bin);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_INT);
    GParamSpec *ps = g_param_spec_int("bad", "bad", "bad", 0, 10, 0, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(bin), 9999, &v, ps);
    oc->get_property(G_OBJECT(bin), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);

    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);
    reset_hooks();
}

int main(int argc, char **argv)
{
    test_plugin_module();
    gst_init(&argc, &argv);
    assert(gst_nv_uri_src_bin_register(NULL));

    test_prop_helpers_and_autoplug();
    test_loop_probe_and_seek_faults();
    test_populate_video_and_audio_faults();
    test_smart_record_faults();
    test_ipc_and_property_edges();

    printf("test_nvurisrcbin_faults: ALL PASS\n");
    return 0;
}
