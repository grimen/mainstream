/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdynamicsrcbin — clean-room GstBin matching DS 9.1 gst-nvdsdynamicsrcbin
 * factory / pad / property / signal names. Sequential source queue: one
 * active child (videotestsrc, nvurisrcbin, or uridecodebin) ghosted through
 * an internal queue. add-source / remove-source / terminate are ACTION
 * signals. Do not rewrite nvurisrcbin — factory_make only.
 *
 * Per source N the src pad carries exactly
 *   custom-stream-start-event(N)  buffers(N)  custom-eos-event(N)  GAP
 * and every buffer carries an NvDsMeta of user type
 * "NVIDIA.DECODER.GST_SOURCE" (chunk_id = N, frame_id = 0,1,2,...), as in
 * the Apache gstnvdsdynamicsrcbin.c call sites and the DS 9.1 plugin page.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdynamicsrcbin.h"

#include <string.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#define GST_CAT_DEFAULT gst_nv_dynamic_src_bin_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_dynamic_src_bin_debug);

enum { PROP_0, PROP_CURRENT_FILE, PROP_CURRENT_ID, PROP_GPU_ID };

enum { SIGNAL_ADD_SOURCE, SIGNAL_REMOVE_SOURCE, SIGNAL_TERMINATE, LAST_SIGNAL };

static guint signals[LAST_SIGNAL];

typedef struct _GstNvDynSource GstNvDynSource;
typedef struct _GstNvDynamicSrcBin GstNvDynamicSrcBin;
typedef struct _GstNvDynamicSrcBinClass GstNvDynamicSrcBinClass;

struct _GstNvDynSource {
    GstNvDynamicSrcBin *parent;
    gint id;
    gchar *uri;
    GstElement *elem;
    gulong pad_added_id;
    gulong probe_id;
    GstPad *probe_pad; /* ref; the child pad the probe sits on */
    gboolean linked;
    gboolean removing;
    /* Streaming-thread state (child src pad probe). */
    gboolean start_sent;
    gint frame_id;
    gint eos_sent; /* atomic: custom-eos-event already pushed */
};

/* Source meta payload. chunk_id first: the Apache NvDsSourceMeta layout,
 * so consumers that only read chunk_id keep working. frame_id is the DS
 * docs' per-source frame counter. */
typedef struct {
    gint chunk_id;
    gint frame_id;
} NvDsSourceMeta;

#define SOURCE_META_DESCRIPTOR "NVIDIA.DECODER.GST_SOURCE"
static NvDsMetaType source_meta_type;

struct _GstNvDynamicSrcBinClass {
    GstBinClass parent_class;
    void (*add_source)(GstNvDynamicSrcBin *self, const gchar *uri, gint source_id);
    void (*remove_source)(GstNvDynamicSrcBin *self, gint source_id);
    void (*terminate)(GstNvDynamicSrcBin *self);
};

struct _GstNvDynamicSrcBin {
    GstBin parent;
    GMutex lock;
    /* Serializes add/remove/start/stop so only one caller claims the next
     * source (never taken from a streaming thread). */
    GRecMutex ops_lock;
    GstElement *queue;
    GstPad *srcpad;
    GHashTable *source_map;
    GQueue *order;
    GstNvDynSource *active;
    guint gpu_id;
};

#define GST_TYPE_NV_DYNAMIC_SRC_BIN (gst_nv_dynamic_src_bin_get_type())
#define GST_NV_DYNAMIC_SRC_BIN(obj)                                                                \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_DYNAMIC_SRC_BIN, GstNvDynamicSrcBin))

G_DEFINE_TYPE(GstNvDynamicSrcBin, gst_nv_dynamic_src_bin, GST_TYPE_BIN);

static void gst_nv_dynamic_src_bin_add_source(GstNvDynamicSrcBin *self, const gchar *uri,
                                              gint source_id);
static void gst_nv_dynamic_src_bin_remove_source(GstNvDynamicSrcBin *self, gint source_id);
static void gst_nv_dynamic_src_bin_terminate(GstNvDynamicSrcBin *self);
static gboolean start_source(GstNvDynamicSrcBin *self, GstNvDynSource *src);
static void stop_source(GstNvDynamicSrcBin *self, GstNvDynSource *src);

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean have_prop(GstElement *e, const char *name)
{
    return e && g_object_class_find_property(G_OBJECT_GET_CLASS(e), name) != NULL;
}

static gboolean uri_is_videotestsrc(const gchar *uri)
{
    return uri && (g_strcmp0(uri, "videotestsrc") == 0 || g_str_has_prefix(uri, "videotestsrc://"));
}

static gchar *file_path_from_uri(const gchar *uri)
{
    if (!uri)
        return NULL;
    if (g_str_has_prefix(uri, "file://"))
        return g_filename_from_uri(uri, NULL, NULL);
    return g_strdup(uri);
}

static gboolean uri_is_existing_file(const gchar *uri)
{
    gchar *path;
    gboolean ok;

    if (!uri || uri_is_videotestsrc(uri))
        return FALSE;
    path = file_path_from_uri(uri);
    ok = path && g_file_test(path, G_FILE_TEST_EXISTS);
    g_free(path);
    return ok;
}

static gboolean uri_allowed(const gchar *uri)
{
    gchar *proto;

    if (!uri || !uri[0])
        return FALSE;
    if (uri_is_videotestsrc(uri))
        return TRUE;
    if (uri_is_existing_file(uri))
        return TRUE;
    proto = gst_uri_get_protocol(uri);
    if (proto) {
        gboolean ok = g_strcmp0(proto, "file") != 0;
        g_free(proto);
        return ok;
    }
    return FALSE;
}

static gchar *uri_for_decode(const gchar *uri)
{
    if (!uri)
        return NULL;
    if (gst_uri_is_valid(uri))
        return g_strdup(uri);
    if (g_file_test(uri, G_FILE_TEST_IS_REGULAR) || g_file_test(uri, G_FILE_TEST_EXISTS))
        return g_filename_to_uri(uri, NULL, NULL);
    return g_strdup(uri);
}

static void source_free(GstNvDynSource *src)
{
    if (!src)
        return;
    g_free(src->uri);
    g_free(src);
}

static void post_file_change_message(GstNvDynamicSrcBin *self, gint source_id)
{
    GstStructure *structure;
    GstMessage *message;
    GstBus *bus;

    structure =
        gst_structure_new("dynamic-src-bin-file-change", "source-id", G_TYPE_INT, source_id, NULL);
    message = gst_message_new_application(GST_OBJECT(self), structure);
    bus = gst_element_get_bus(GST_ELEMENT(self));
    if (bus) {
        gst_bus_post(bus, message);
        gst_object_unref(bus);
    }
    else {
        gst_message_unref(message);
    }
}

static gpointer source_meta_copy(gpointer data, gpointer user_data)
{
    NvDsSourceMeta *copy;

    (void)user_data;
    if (!data)
        return NULL;
    copy = g_new(NvDsSourceMeta, 1);
    memcpy(copy, data, sizeof(*copy));
    return copy;
}

static void source_meta_free(gpointer data, gpointer user_data)
{
    (void)user_data;
    g_free(data);
}

/* gst -> nvds: data is the NvDsUserMeta being filled (Apache contract). */
static gpointer source_meta_to_user_meta(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = data;
    return um ? source_meta_copy(um->user_meta_data, user_data) : NULL;
}

static void source_user_meta_release(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = data;
    if (um) {
        source_meta_free(um->user_meta_data, user_data);
        um->user_meta_data = NULL;
    }
}

static void attach_source_meta(GstBuffer *buf, GstNvDynSource *src)
{
    NvDsSourceMeta *payload = g_new0(NvDsSourceMeta, 1);
    NvDsMeta *meta;

    payload->chunk_id = src->id;
    payload->frame_id = src->frame_id++;
    meta = gst_buffer_add_nvds_meta(buf, payload, NULL, source_meta_copy, source_meta_free);
    if (!meta) {
        g_free(payload);
        return;
    }
    meta->meta_type = (GstNvDsMetaType)source_meta_type;
    meta->gst_to_nvds_meta_transform_func = source_meta_to_user_meta;
    meta->gst_to_nvds_meta_release_func = source_user_meta_release;
}

static gboolean tag_list_buffer(GstBuffer **buf, guint idx, gpointer user)
{
    (void)idx;
    *buf = gst_buffer_make_writable(*buf);
    attach_source_meta(*buf, user);
    return TRUE;
}

static GstEvent *custom_source_event(const gchar *name, gint source_id)
{
    return gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM,
                                gst_structure_new(name, "source-id", G_TYPE_INT, source_id, NULL));
}

/* Stream-start side, once per source: before its first buffer. */
static void push_stream_start_once(GstPad *pad, GstNvDynSource *src)
{
    if (src->start_sent)
        return;
    src->start_sent = TRUE;
    src->frame_id = 0;
    gst_pad_push_event(pad, custom_source_event("custom-stream-start-event", src->id));
}

/* custom-eos-event + GAP(0, 1), as the Apache EOS probe does. Exactly once
 * per source; send_into_sink selects gst_pad_send_event (queue sink pad,
 * child already stopped) over gst_pad_push_event (child src pad). */
static void emit_source_eos(GstPad *pad, GstNvDynSource *src, gboolean send_into_sink)
{
    GstEvent *custom;
    GstEvent *gap;

    if (!g_atomic_int_compare_and_exchange(&src->eos_sent, 0, 1))
        return;
    custom = custom_source_event("custom-eos-event", src->id);
    gap = gst_event_new_gap(0, 1);
    if (send_into_sink) {
        gst_pad_send_event(pad, custom);
        gst_pad_send_event(pad, gap);
    }
    else {
        gst_pad_push_event(pad, custom);
        gst_pad_push_event(pad, gap);
    }
}

typedef struct {
    GstNvDynamicSrcBin *self;
    gint id;
} IdleRemove;

static void idle_remove_free(gpointer data)
{
    IdleRemove *ir = data;
    if (ir && ir->self)
        gst_object_unref(ir->self);
    g_free(ir);
}

static void idle_remove_run(GstElement *elem, gpointer user)
{
    IdleRemove *ir = user;
    (void)elem;
    if (ir && ir->self)
        gst_nv_dynamic_src_bin_remove_source(ir->self, ir->id);
}

static GstPadProbeReturn child_src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvDynSource *src = user;
    GstEvent *event;
    GstNvDynamicSrcBin *self;

    if (!src)
        return GST_PAD_PROBE_OK;
    self = src->parent;

    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
        push_stream_start_once(pad, src);
        buf = gst_buffer_make_writable(buf);
        attach_source_meta(buf, src);
        GST_PAD_PROBE_INFO_DATA(info) = buf;
        return GST_PAD_PROBE_OK;
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
        GstBufferList *list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
        push_stream_start_once(pad, src);
        list = gst_buffer_list_make_writable(list);
        gst_buffer_list_foreach(list, tag_list_buffer, src);
        GST_PAD_PROBE_INFO_DATA(info) = list;
        return GST_PAD_PROBE_OK;
    }
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM))
        return GST_PAD_PROBE_OK;
    event = GST_PAD_PROBE_INFO_EVENT(info);
    if (!event)
        return GST_PAD_PROBE_OK;

    if (GST_EVENT_TYPE(event) == GST_EVENT_STREAM_START) {
        push_stream_start_once(pad, src);
        return GST_PAD_PROBE_OK;
    }
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
        IdleRemove *ir;
        emit_source_eos(pad, src, FALSE);
        ir = g_new0(IdleRemove, 1);
        ir->self = GST_NV_DYNAMIC_SRC_BIN(gst_object_ref(self));
        ir->id = src->id;
        gst_element_call_async(GST_ELEMENT(self), idle_remove_run, ir, idle_remove_free);
        return GST_PAD_PROBE_DROP;
    }
    return GST_PAD_PROBE_OK;
}

static void attach_src_pad(GstNvDynSource *src, GstPad *pad)
{
    GstPad *qsink;
    GstPadLinkReturn lr;

    if (!src || !pad || src->linked || src->removing || !src->parent || !src->parent->queue)
        return;
    qsink = gst_element_get_static_pad(src->parent->queue, "sink");
    if (!qsink)
        return;
    if (gst_pad_is_linked(qsink)) {
        gst_object_unref(qsink);
        return;
    }
    /* Probe before link: no buffer may reach the queue untagged. */
    src->probe_id =
        gst_pad_add_probe(pad,
                          GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_BUFFER |
                              GST_PAD_PROBE_TYPE_BUFFER_LIST,
                          child_src_probe, src, NULL);
    lr = gst_pad_link(pad, qsink);
    if (lr == GST_PAD_LINK_OK) {
        src->linked = TRUE;
        src->probe_pad = gst_object_ref(pad);
    }
    else {
        GST_ERROR_OBJECT(src->parent, "link child src to queue failed (%d)", lr);
        gst_pad_remove_probe(pad, src->probe_id);
        src->probe_id = 0;
    }
    gst_object_unref(qsink);
}

static void on_pad_added(GstElement *elem, GstPad *pad, gpointer data)
{
    GstNvDynSource *src = data;
    GstCaps *caps;
    const GstStructure *st;
    const gchar *name;

    (void)elem;
    if (!src || src->removing || !pad)
        return;
    name = GST_PAD_NAME(pad);
    if (name && (g_str_has_prefix(name, "asrc_") || g_str_has_prefix(name, "audio")))
        return;
    caps = gst_pad_get_current_caps(pad);
    if (!caps)
        caps = gst_pad_query_caps(pad, NULL);
    if (caps) {
        st = gst_caps_get_structure(caps, 0);
        name = st ? gst_structure_get_name(st) : NULL;
        if (name && g_str_has_prefix(name, "audio/")) {
            gst_caps_unref(caps);
            return;
        }
        gst_caps_unref(caps);
    }
    attach_src_pad(src, pad);
}

static GstElement *make_child(GstNvDynamicSrcBin *self, GstNvDynSource *src)
{
    gchar *name = g_strdup_printf("dynsrc_%d", src->id);
    GstElement *elem = NULL;

    if (uri_is_videotestsrc(src->uri)) {
        elem = gst_element_factory_make("videotestsrc", name);
        if (elem)
            g_object_set(elem, "is-live", FALSE, NULL);
    }
    else if (have_factory("nvurisrcbin")) {
        gchar *uri;
        elem = gst_element_factory_make("nvurisrcbin", name);
        uri = uri_for_decode(src->uri);
        if (elem && uri && have_prop(elem, "uri"))
            g_object_set(elem, "uri", uri, NULL);
        if (elem && have_prop(elem, "gpu-id"))
            g_object_set(elem, "gpu-id", self->gpu_id, NULL);
        if (elem && have_prop(elem, "disable-audio"))
            g_object_set(elem, "disable-audio", TRUE, NULL);
        g_free(uri);
    }
    else if (have_factory("uridecodebin")) {
        gchar *uri;
        elem = gst_element_factory_make("uridecodebin", name);
        uri = uri_for_decode(src->uri);
        if (elem && uri && have_prop(elem, "uri"))
            g_object_set(elem, "uri", uri, NULL);
        g_free(uri);
    }
    else if (have_factory("filesrc")) {
        gchar *path = file_path_from_uri(src->uri);
        elem = gst_element_factory_make("filesrc", name);
        if (elem && path)
            g_object_set(elem, "location", path, NULL);
        g_free(path);
    }
    g_free(name);
    return elem;
}

static gboolean start_source(GstNvDynamicSrcBin *self, GstNvDynSource *src)
{
    GstPad *pad;

    if (!self || !src)
        return FALSE;
    src->parent = self;
    src->elem = make_child(self, src);
    if (!src->elem) {
        GST_ERROR_OBJECT(self, "failed to create child for source %d (%s)", src->id, src->uri);
        return FALSE;
    }
    gst_bin_add(GST_BIN(self), src->elem);
    src->pad_added_id = g_signal_connect(src->elem, "pad-added", G_CALLBACK(on_pad_added), src);
    pad = gst_element_get_static_pad(src->elem, "src");
    if (!pad)
        pad = gst_element_get_static_pad(src->elem, "vsrc_0");
    if (pad) {
        attach_src_pad(src, pad);
        gst_object_unref(pad);
        pad = NULL;
    }
    gst_element_sync_state_with_parent(src->elem);
    self->active = src;
    /* custom-stream-start-event comes from the child src pad probe, once,
     * ahead of the source's first buffer. */
    return TRUE;
}

static void stop_source(GstNvDynamicSrcBin *self, GstNvDynSource *src)
{
    GstPad *qsink;
    GstPad *peer;

    if (!self || !src)
        return;
    src->removing = TRUE;
    if (src->pad_added_id && src->elem) {
        g_signal_handler_disconnect(src->elem, src->pad_added_id);
        src->pad_added_id = 0;
    }
    /* Stop the child's streaming thread before unlinking: a push into an
     * unlinked pad posts a not-linked ERROR on the pipeline. */
    if (src->elem) {
        /* Lock first so a concurrent bin state change can't bring it back up. */
        gst_element_set_locked_state(src->elem, TRUE);
        gst_element_set_state(src->elem, GST_STATE_NULL);
    }
    /* Probe off only once the child is stopped: until then every buffer it
     * pushes must still be tagged. */
    if (src->probe_pad) {
        if (src->probe_id)
            gst_pad_remove_probe(src->probe_pad, src->probe_id);
        gst_object_unref(src->probe_pad);
        src->probe_pad = NULL;
    }
    src->probe_id = 0;
    qsink = self->queue ? gst_element_get_static_pad(self->queue, "sink") : NULL;
    if (qsink) {
        peer = gst_pad_get_peer(qsink);
        if (peer) {
            gst_pad_unlink(peer, qsink);
            gst_object_unref(peer);
        }
        /* remove-source on a source that is streaming: DS ends it through
         * the EOS path, so downstream still sees custom-eos-event + GAP.
         * The child is stopped, so nothing else feeds qsink now. */
        if (src->start_sent)
            emit_source_eos(qsink, src, TRUE);
        gst_object_unref(qsink);
    }
    if (src->elem) {
        gst_bin_remove(GST_BIN(self), src->elem);
        src->elem = NULL;
    }
    src->linked = FALSE;
    if (self->active == src)
        self->active = NULL;
}

static void gst_nv_dynamic_src_bin_add_source(GstNvDynamicSrcBin *self, const gchar *uri,
                                              gint source_id)
{
    GstNvDynSource *src;
    gboolean need_start;

    GST_INFO_OBJECT(self, "add-source id=%d uri=%s", source_id, uri ? uri : "(null)");
    if (!uri_allowed(uri)) {
        GST_ERROR_OBJECT(self, "Invalid file path: %s", uri ? uri : "(null)");
        return;
    }

    g_rec_mutex_lock(&self->ops_lock);
    g_mutex_lock(&self->lock);
    if (g_hash_table_lookup(self->source_map, GINT_TO_POINTER(source_id))) {
        GST_WARNING_OBJECT(self, "Source ID %d already exists", source_id);
        g_mutex_unlock(&self->lock);
        g_rec_mutex_unlock(&self->ops_lock);
        return;
    }
    src = g_new0(GstNvDynSource, 1);
    src->id = source_id;
    src->uri = g_strdup(uri);
    src->parent = self;
    g_hash_table_insert(self->source_map, GINT_TO_POINTER(source_id), src);
    g_queue_push_tail(self->order, GINT_TO_POINTER(source_id));
    need_start = (self->active == NULL);
    g_mutex_unlock(&self->lock);

    if (need_start)
        start_source(self, src);
    g_rec_mutex_unlock(&self->ops_lock);
}

static void gst_nv_dynamic_src_bin_remove_source(GstNvDynamicSrcBin *self, gint source_id)
{
    GstNvDynSource *src;
    GstNvDynSource *next = NULL;
    gboolean was_active;

    GST_INFO_OBJECT(self, "remove-source id=%d", source_id);
    /* Held until the next source is started: a concurrent add-source or
     * remove-source cannot start or free the source this call hands on. */
    g_rec_mutex_lock(&self->ops_lock);
    g_mutex_lock(&self->lock);
    src = g_hash_table_lookup(self->source_map, GINT_TO_POINTER(source_id));
    if (!src) {
        GST_WARNING_OBJECT(self, "Source ID %d not found", source_id);
        g_mutex_unlock(&self->lock);
        g_rec_mutex_unlock(&self->ops_lock);
        return;
    }
    /* remove-source and the child-EOS path can race on the same id. */
    if (src->removing) {
        g_mutex_unlock(&self->lock);
        g_rec_mutex_unlock(&self->ops_lock);
        return;
    }
    src->removing = TRUE;
    was_active = (self->active == src);
    if (!was_active && !g_queue_is_empty(self->order) &&
        GPOINTER_TO_INT(g_queue_peek_head(self->order)) == source_id)
        was_active = TRUE;
    g_mutex_unlock(&self->lock);

    if (was_active)
        stop_source(self, src);

    g_mutex_lock(&self->lock);
    g_queue_remove(self->order, GINT_TO_POINTER(source_id));
    g_hash_table_steal(self->source_map, GINT_TO_POINTER(source_id));
    if (!g_queue_is_empty(self->order)) {
        gint next_id = GPOINTER_TO_INT(g_queue_peek_head(self->order));
        next = g_hash_table_lookup(self->source_map, GINT_TO_POINTER(next_id));
    }
    g_mutex_unlock(&self->lock);

    source_free(src);
    if (was_active)
        post_file_change_message(self, source_id);
    if (was_active && next && !next->removing)
        start_source(self, next);
    g_rec_mutex_unlock(&self->ops_lock);
}

static void gst_nv_dynamic_src_bin_terminate(GstNvDynamicSrcBin *self)
{
    GST_INFO_OBJECT(self, "terminate");
    if (self->srcpad)
        gst_pad_push_event(self->srcpad, gst_event_new_eos());
}

static void gst_nv_dynamic_src_bin_set_property(GObject *object, guint prop_id, const GValue *value,
                                                GParamSpec *pspec)
{
    GstNvDynamicSrcBin *self = GST_NV_DYNAMIC_SRC_BIN(object);

    switch (prop_id) {
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            if (self->active && self->active->elem && have_prop(self->active->elem, "gpu-id"))
                g_object_set(self->active->elem, "gpu-id", self->gpu_id, NULL);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nv_dynamic_src_bin_get_property(GObject *object, guint prop_id, GValue *value,
                                                GParamSpec *pspec)
{
    GstNvDynamicSrcBin *self = GST_NV_DYNAMIC_SRC_BIN(object);

    switch (prop_id) {
        case PROP_CURRENT_FILE: {
            gchar *file_path = NULL;
            g_mutex_lock(&self->lock);
            if (!g_queue_is_empty(self->order)) {
                GstNvDynSource *src =
                    g_hash_table_lookup(self->source_map, g_queue_peek_head(self->order));
                if (src && src->uri)
                    file_path = g_strdup(src->uri);
            }
            g_mutex_unlock(&self->lock);
            g_value_set_string(value, file_path);
            g_free(file_path);
            break;
        }
        case PROP_CURRENT_ID:
            g_mutex_lock(&self->lock);
            if (!g_queue_is_empty(self->order))
                g_value_set_int(value, GPOINTER_TO_INT(g_queue_peek_head(self->order)));
            else
                g_value_set_int(value, -1);
            g_mutex_unlock(&self->lock);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nv_dynamic_src_bin_dispose(GObject *object)
{
    GstNvDynamicSrcBin *self = GST_NV_DYNAMIC_SRC_BIN(object);

    for (;;) {
        gint id;
        g_mutex_lock(&self->lock);
        if (!self->order || g_queue_is_empty(self->order)) {
            g_mutex_unlock(&self->lock);
            break;
        }
        id = GPOINTER_TO_INT(g_queue_peek_head(self->order));
        g_mutex_unlock(&self->lock);
        gst_nv_dynamic_src_bin_remove_source(self, id);
    }
    G_OBJECT_CLASS(gst_nv_dynamic_src_bin_parent_class)->dispose(object);
}

static void gst_nv_dynamic_src_bin_finalize(GObject *object)
{
    GstNvDynamicSrcBin *self = GST_NV_DYNAMIC_SRC_BIN(object);

    if (self->source_map) {
        g_hash_table_destroy(self->source_map);
        self->source_map = NULL;
    }
    if (self->order) {
        g_queue_free(self->order);
        self->order = NULL;
    }
    g_mutex_clear(&self->lock);
    g_rec_mutex_clear(&self->ops_lock);
    G_OBJECT_CLASS(gst_nv_dynamic_src_bin_parent_class)->finalize(object);
}

static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nv_dynamic_src_bin_class_init(GstNvDynamicSrcBinClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);

    gobject_class->set_property = gst_nv_dynamic_src_bin_set_property;
    gobject_class->get_property = gst_nv_dynamic_src_bin_get_property;
    gobject_class->dispose = gst_nv_dynamic_src_bin_dispose;
    gobject_class->finalize = gst_nv_dynamic_src_bin_finalize;
    source_meta_type = nvds_get_user_meta_type((gchar *)SOURCE_META_DESCRIPTOR);
    klass->add_source = gst_nv_dynamic_src_bin_add_source;
    klass->remove_source = gst_nv_dynamic_src_bin_remove_source;
    klass->terminate = gst_nv_dynamic_src_bin_terminate;

    g_object_class_install_property(gobject_class, PROP_CURRENT_FILE,
                                    g_param_spec_string("current-file", "Current File",
                                                        "Current file being processed", NULL,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CURRENT_ID,
        g_param_spec_int("current-id", "Current Id", "Current id of the chunk being processed",
                         G_MININT, G_MAXINT, -1, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_GPU_ID,
        g_param_spec_uint("gpu-id", "GPU ID", "GPU Device ID to use for decoding", 0, G_MAXUINT, 0,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    signals[SIGNAL_ADD_SOURCE] =
        g_signal_new("add-source", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION,
                     G_STRUCT_OFFSET(GstNvDynamicSrcBinClass, add_source), NULL, NULL,
                     g_cclosure_marshal_generic, G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_INT);
    signals[SIGNAL_REMOVE_SOURCE] =
        g_signal_new("remove-source", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION,
                     G_STRUCT_OFFSET(GstNvDynamicSrcBinClass, remove_source), NULL, NULL,
                     g_cclosure_marshal_generic, G_TYPE_NONE, 1, G_TYPE_INT);
    signals[SIGNAL_TERMINATE] =
        g_signal_new("terminate", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION,
                     G_STRUCT_OFFSET(GstNvDynamicSrcBinClass, terminate), NULL, NULL,
                     g_cclosure_marshal_generic, G_TYPE_NONE, 0);

    gst_element_class_add_static_pad_template(gstelement_class, &src_template);
    gst_element_class_set_static_metadata(
        gstelement_class, "NvDynamicSrc Bin", "Source/Bin/Video",
        "DeepStream-compatible dynamic source bin (programmatic add/remove)",
        "mainstream contributors");
}

static void gst_nv_dynamic_src_bin_init(GstNvDynamicSrcBin *self)
{
    GstPad *qsrc;

    g_mutex_init(&self->lock);
    g_rec_mutex_init(&self->ops_lock);
    self->source_map = g_hash_table_new(g_direct_hash, g_direct_equal);
    self->order = g_queue_new();
    self->gpu_id = 0;
    self->active = NULL;

    self->queue = gst_element_factory_make("queue", "dyn-queue");
    if (!self->queue)
        self->queue = gst_element_factory_make("identity", "dyn-queue");
    if (self->queue) {
        if (have_prop(self->queue, "max-size-buffers"))
            g_object_set(self->queue, "max-size-buffers", 2, "max-size-bytes", 0, "max-size-time",
                         (guint64)0, NULL);
        gst_bin_add(GST_BIN(self), self->queue);
        qsrc = gst_element_get_static_pad(self->queue, "src");
        self->srcpad = gst_ghost_pad_new("src", qsrc);
        gst_object_unref(qsrc);
    }
    else {
        self->srcpad = gst_ghost_pad_new_no_target("src", GST_PAD_SRC);
    }
    gst_pad_set_active(self->srcpad, TRUE);
    gst_element_add_pad(GST_ELEMENT(self), self->srcpad);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SOURCE);
}

gboolean gst_nv_dynamic_src_bin_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nv_dynamic_src_bin_debug, "nvdynamicsrcbin", 0,
                            "mainstream nvdynamicsrcbin");
    if (!gst_element_register(plugin, "nvdynamicsrcbin", GST_RANK_PRIMARY,
                              GST_TYPE_NV_DYNAMIC_SRC_BIN))
        return FALSE;
    return gst_element_register(plugin, "nvdsdynamicsrcbin", GST_RANK_PRIMARY,
                                GST_TYPE_NV_DYNAMIC_SRC_BIN);
}
