/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvunixfdsrc / nvunixfdsink — clean-room GstBin wrap of OSS unixfdsrc/sink
 * (shmsrc/shmsink fallback). DS 9.1 names from the public gst-nvunixfd table.
 * libgstnvunixfd.so is CLOSED-SET; this does not read that binary.
 * gpu-id / buffer-copy / compute-hw / meta-(de)serialization-lib are
 * accepted no-ops. connection-* wait for the control socket path.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvunixfd.h"

#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <string.h>

#define GST_CAT_DEFAULT gst_nv_unixfd_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_unixfd_debug);

#define DEFAULT_GPU_ID 0
#define DEFAULT_BUFFER_COPY FALSE
#define DEFAULT_BUFFER_TIMESTAMP_COPY FALSE
#define DEFAULT_COMPUTE_HW 0
#define DEFAULT_SOCKET_TYPE G_UNIX_SOCKET_ADDRESS_PATH
#define DEFAULT_CONNECTION_ATTEMPTS -1
#define DEFAULT_CONNECTION_INTERVAL G_GUINT64_CONSTANT(1000000)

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

static void log_noop_once(guint *mask, guint bit, GObject *obj, const char *name)
{
    if (*mask & (1u << bit))
        return;
    *mask |= (1u << bit);
    GST_INFO_OBJECT(GST_OBJECT(obj), "%s accepted (no-op on this unixfd wrap)", name);
}

static void drop_child(GstBin *bin, GstElement **slot)
{
    GstElement *e = *slot;
    if (!e)
        return;
    if (GST_OBJECT_PARENT(e) == GST_OBJECT(bin))
        gst_bin_remove(bin, e);
    else {
        gst_object_ref_sink(e);
        gst_object_unref(e);
    }
    *slot = NULL;
}

static gboolean ghost_to(GstGhostPad *ghost, GstElement *child, const char *pad_name)
{
    GstPad *p = gst_element_get_static_pad(child, pad_name);
    gboolean ok = p && gst_ghost_pad_set_target(ghost, p);
    if (p)
        gst_object_unref(p);
    return ok;
}

/* ---- nvunixfdsink ---- */

typedef struct _GstNvUnixFdSink GstNvUnixFdSink;
typedef struct _GstNvUnixFdSinkClass GstNvUnixFdSinkClass;

struct _GstNvUnixFdSinkClass {
    GstBinClass parent_class;
};

struct _GstNvUnixFdSink {
    GstBin parent;
    GstPad *ghost_sink;
    GstElement *inner;
    gboolean built;

    gchar *socket_path;
    GUnixSocketAddressType socket_type;
    guint gpu_id;
    gboolean buffer_copy;
    gboolean buffer_timestamp_copy;
    gint compute_hw;
    gchar *meta_serialization_lib;
    gboolean sync;
    gboolean qos;
    gboolean async;
    guint noop_logged;
};

enum {
    SINK_PROP_0,
    SINK_PROP_GPU_ID,
    SINK_PROP_BUFFER_COPY,
    SINK_PROP_BUFFER_TIMESTAMP_COPY,
    SINK_PROP_COMPUTE_HW,
    SINK_PROP_META_SERIALIZATION_LIB,
    SINK_PROP_SOCKET_TYPE,
    SINK_PROP_SOCKET_PATH,
    SINK_PROP_SYNC,
    SINK_PROP_QOS,
    SINK_PROP_ASYNC
};

#define GST_TYPE_NV_UNIXFDSINK (gst_nv_unixfdsink_get_type())
#define GST_NV_UNIXFDSINK(obj)                                                                     \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_UNIXFDSINK, GstNvUnixFdSink))

G_DEFINE_TYPE(GstNvUnixFdSink, gst_nv_unixfdsink, GST_TYPE_BIN);

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nv_unixfdsink_apply(GstNvUnixFdSink *self)
{
    GstElement *in = self->inner;
    if (!in)
        return;
    if (have_prop(in, "socket-path"))
        g_object_set(in, "socket-path", self->socket_path, NULL);
    if (have_prop(in, "socket-type"))
        g_object_set(in, "socket-type", self->socket_type, NULL);
    if (have_prop(in, "wait-for-connection"))
        g_object_set(in, "wait-for-connection", TRUE, NULL);
    if (have_prop(in, "sync"))
        g_object_set(in, "sync", self->sync, NULL);
    if (have_prop(in, "qos"))
        g_object_set(in, "qos", self->qos, NULL);
    if (have_prop(in, "async"))
        g_object_set(in, "async", self->async, NULL);
}

static void gst_nv_unixfdsink_teardown(GstNvUnixFdSink *self)
{
    if (self->ghost_sink && GST_IS_GHOST_PAD(self->ghost_sink))
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    drop_child(GST_BIN(self), &self->inner);
    self->built = FALSE;
}

static gboolean gst_nv_unixfdsink_build(GstNvUnixFdSink *self)
{
    static const char *k_factories[] = {"unixfdsink", "shmsink"};
    guint i;

    if (self->built)
        return TRUE;
    for (i = 0; i < G_N_ELEMENTS(k_factories); i++) {
        if (!have_factory(k_factories[i]))
            continue;
        self->inner = gst_element_factory_make(k_factories[i], "unixfd");
        if (!self->inner)
            continue;
        if (g_strcmp0(k_factories[i], "shmsink") == 0 && have_prop(self->inner, "shm-size"))
            g_object_set(self->inner, "shm-size", 2 * 1024 * 1024, NULL);
        gst_nv_unixfdsink_apply(self);
        if (!gst_bin_add(GST_BIN(self), self->inner)) {
            gst_object_unref(self->inner);
            self->inner = NULL;
            continue;
        }
        if (!ghost_to(GST_GHOST_PAD(self->ghost_sink), self->inner, "sink")) {
            gst_nv_unixfdsink_teardown(self);
            continue;
        }
        self->built = TRUE;
        return TRUE;
    }
    GST_ERROR_OBJECT(self, "no unixfdsink/shmsink factory");
    return FALSE;
}

static GstStateChangeReturn gst_nv_unixfdsink_change_state(GstElement *element,
                                                           GstStateChange transition)
{
    GstNvUnixFdSink *self = GST_NV_UNIXFDSINK(element);
    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        if (!gst_nv_unixfdsink_build(self))
            return GST_STATE_CHANGE_FAILURE;
    }
    GstStateChangeReturn ret =
        GST_ELEMENT_CLASS(gst_nv_unixfdsink_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_unixfdsink_teardown(self);
    return ret;
}

static void gst_nv_unixfdsink_set_property(GObject *obj, guint prop_id, const GValue *value,
                                           GParamSpec *pspec)
{
    GstNvUnixFdSink *self = GST_NV_UNIXFDSINK(obj);
    switch (prop_id) {
        case SINK_PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 0, obj, "gpu-id");
            break;
        case SINK_PROP_BUFFER_COPY:
            self->buffer_copy = g_value_get_boolean(value);
            log_noop_once(&self->noop_logged, 1, obj, "buffer-copy");
            break;
        case SINK_PROP_BUFFER_TIMESTAMP_COPY:
            self->buffer_timestamp_copy = g_value_get_boolean(value);
            log_noop_once(&self->noop_logged, 2, obj, "buffer-timestamp-copy");
            break;
        case SINK_PROP_COMPUTE_HW:
            self->compute_hw = g_value_get_int(value);
            log_noop_once(&self->noop_logged, 3, obj, "compute-hw");
            break;
        case SINK_PROP_META_SERIALIZATION_LIB:
            g_free(self->meta_serialization_lib);
            self->meta_serialization_lib = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 4, obj, "meta-serialization-lib");
            break;
        case SINK_PROP_SOCKET_TYPE:
            self->socket_type = g_value_get_enum(value);
            if (self->inner && have_prop(self->inner, "socket-type"))
                g_object_set(self->inner, "socket-type", self->socket_type, NULL);
            break;
        case SINK_PROP_SOCKET_PATH:
            g_free(self->socket_path);
            self->socket_path = g_value_dup_string(value);
            if (self->inner && have_prop(self->inner, "socket-path"))
                g_object_set(self->inner, "socket-path", self->socket_path, NULL);
            break;
        case SINK_PROP_SYNC:
            self->sync = g_value_get_boolean(value);
            if (self->inner && have_prop(self->inner, "sync"))
                g_object_set(self->inner, "sync", self->sync, NULL);
            break;
        case SINK_PROP_QOS:
            self->qos = g_value_get_boolean(value);
            if (self->inner && have_prop(self->inner, "qos"))
                g_object_set(self->inner, "qos", self->qos, NULL);
            break;
        case SINK_PROP_ASYNC:
            self->async = g_value_get_boolean(value);
            if (self->inner && have_prop(self->inner, "async"))
                g_object_set(self->inner, "async", self->async, NULL);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_unixfdsink_get_property(GObject *obj, guint prop_id, GValue *value,
                                           GParamSpec *pspec)
{
    GstNvUnixFdSink *self = GST_NV_UNIXFDSINK(obj);
    switch (prop_id) {
        case SINK_PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case SINK_PROP_BUFFER_COPY:
            g_value_set_boolean(value, self->buffer_copy);
            break;
        case SINK_PROP_BUFFER_TIMESTAMP_COPY:
            g_value_set_boolean(value, self->buffer_timestamp_copy);
            break;
        case SINK_PROP_COMPUTE_HW:
            g_value_set_int(value, self->compute_hw);
            break;
        case SINK_PROP_META_SERIALIZATION_LIB:
            g_value_set_string(value, self->meta_serialization_lib);
            break;
        case SINK_PROP_SOCKET_TYPE:
            g_value_set_enum(value, self->socket_type);
            break;
        case SINK_PROP_SOCKET_PATH:
            g_value_set_string(value, self->socket_path);
            break;
        case SINK_PROP_SYNC:
            g_value_set_boolean(value, self->sync);
            break;
        case SINK_PROP_QOS:
            g_value_set_boolean(value, self->qos);
            break;
        case SINK_PROP_ASYNC:
            g_value_set_boolean(value, self->async);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_unixfdsink_finalize(GObject *obj)
{
    GstNvUnixFdSink *self = GST_NV_UNIXFDSINK(obj);
    g_free(self->socket_path);
    g_free(self->meta_serialization_lib);
    G_OBJECT_CLASS(gst_nv_unixfdsink_parent_class)->finalize(obj);
}

static void gst_nv_unixfdsink_class_init(GstNvUnixFdSinkClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    gobject_class->set_property = gst_nv_unixfdsink_set_property;
    gobject_class->get_property = gst_nv_unixfdsink_get_property;
    gobject_class->finalize = gst_nv_unixfdsink_finalize;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_unixfdsink_change_state);

    gst_element_class_set_static_metadata(element_class, "NvUnixFdSink", "Sink",
                                          "DeepStream-compatible unixfd sink (OSS unixfdsink wrap)",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_template);

    g_object_class_install_property(
        gobject_class, SINK_PROP_GPU_ID,
        g_param_spec_uint("gpu-id", "gpu-id", "Device ID of the GPU to be used (dGPU only)", 0,
                          G_MAXUINT, DEFAULT_GPU_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_BUFFER_COPY,
        g_param_spec_boolean("buffer-copy", "buffer-copy", "Copy buffer for every client",
                             DEFAULT_BUFFER_COPY, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_BUFFER_TIMESTAMP_COPY,
        g_param_spec_boolean("buffer-timestamp-copy", "buffer-timestamp-copy",
                             "Copy timestamp of the received Gst "
                             "buffers",
                             DEFAULT_BUFFER_TIMESTAMP_COPY,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_COMPUTE_HW,
        g_param_spec_int("compute-hw", "compute-hw",
                         "Type of computing hardware: 0 default, 1 VIC, 2 GPU", 0, 2,
                         DEFAULT_COMPUTE_HW, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_META_SERIALIZATION_LIB,
        g_param_spec_string("meta-serialization-lib", "meta-serialization-lib",
                            "Meta serialization library name", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_SOCKET_TYPE,
        g_param_spec_enum("socket-type", "socket-type", "The type of underlying socket",
                          G_TYPE_UNIX_SOCKET_ADDRESS_TYPE, DEFAULT_SOCKET_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_SOCKET_PATH,
        g_param_spec_string("socket-path", "socket-path",
                            "The path to the control socket used to control the shared memory",
                            NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_SYNC,
        g_param_spec_boolean("sync", "sync", "Sync on the clock", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_QOS,
        g_param_spec_boolean("qos", "qos", "Generate Quality-of-Service events", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SINK_PROP_ASYNC,
        g_param_spec_boolean("async", "async", "Go asynchronously to PAUSED", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_unixfdsink_init(GstNvUnixFdSink *self)
{
    GstPadTemplate *tmpl = gst_static_pad_template_get(&sink_template);
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", tmpl);
    gst_object_unref(tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_bin_set_suppressed_flags(GST_BIN(self), GST_ELEMENT_FLAG_SOURCE | GST_ELEMENT_FLAG_SINK);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SINK);
    self->socket_type = DEFAULT_SOCKET_TYPE;
    self->gpu_id = DEFAULT_GPU_ID;
    self->sync = TRUE;
    self->async = TRUE;
}

/* ---- nvunixfdsrc ---- */

typedef struct _GstNvUnixFdSrc GstNvUnixFdSrc;
typedef struct _GstNvUnixFdSrcClass GstNvUnixFdSrcClass;

struct _GstNvUnixFdSrcClass {
    GstBinClass parent_class;
};

struct _GstNvUnixFdSrc {
    GstBin parent;
    GstPad *ghost_src;
    GstElement *inner;
    gboolean built;

    gchar *socket_path;
    GUnixSocketAddressType socket_type;
    guint gpu_id;
    gboolean buffer_copy;
    gboolean buffer_timestamp_copy;
    gint compute_hw;
    gchar *meta_deserialization_lib;
    gint connection_attempts;
    guint64 connection_interval;
    GMutex wait_lock;
    GCond wait_cond;
    guint wait_generation;
    guint noop_logged;
};

enum {
    SRC_PROP_0,
    SRC_PROP_GPU_ID,
    SRC_PROP_BUFFER_COPY,
    SRC_PROP_BUFFER_TIMESTAMP_COPY,
    SRC_PROP_COMPUTE_HW,
    SRC_PROP_META_DESERIALIZATION_LIB,
    SRC_PROP_SOCKET_TYPE,
    SRC_PROP_SOCKET_PATH,
    SRC_PROP_CONNECTION_ATTEMPTS,
    SRC_PROP_CONNECTION_INTERVAL
};

#define GST_TYPE_NV_UNIXFDSRC (gst_nv_unixfdsrc_get_type())
#define GST_NV_UNIXFDSRC(obj)                                                                      \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_UNIXFDSRC, GstNvUnixFdSrc))

G_DEFINE_TYPE(GstNvUnixFdSrc, gst_nv_unixfdsrc, GST_TYPE_BIN);

static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nv_unixfdsrc_apply(GstNvUnixFdSrc *self)
{
    GstElement *in = self->inner;
    if (!in)
        return;
    if (have_prop(in, "socket-path"))
        g_object_set(in, "socket-path", self->socket_path, NULL);
    if (have_prop(in, "socket-type"))
        g_object_set(in, "socket-type", self->socket_type, NULL);
}

static void gst_nv_unixfdsrc_teardown(GstNvUnixFdSrc *self)
{
    if (self->ghost_src && GST_IS_GHOST_PAD(self->ghost_src))
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    drop_child(GST_BIN(self), &self->inner);
    self->built = FALSE;
}

static gboolean gst_nv_unixfdsrc_build(GstNvUnixFdSrc *self)
{
    static const char *k_factories[] = {"unixfdsrc", "shmsrc"};
    guint i;

    if (self->built)
        return TRUE;
    for (i = 0; i < G_N_ELEMENTS(k_factories); i++) {
        if (!have_factory(k_factories[i]))
            continue;
        self->inner = gst_element_factory_make(k_factories[i], "unixfd");
        if (!self->inner)
            continue;
        gst_nv_unixfdsrc_apply(self);
        if (!gst_bin_add(GST_BIN(self), self->inner)) {
            gst_object_unref(self->inner);
            self->inner = NULL;
            continue;
        }
        if (!ghost_to(GST_GHOST_PAD(self->ghost_src), self->inner, "src")) {
            gst_nv_unixfdsrc_teardown(self);
            continue;
        }
        self->built = TRUE;
        return TRUE;
    }
    GST_ERROR_OBJECT(self, "no unixfdsrc/shmsrc factory");
    return FALSE;
}

typedef struct {
    GstNvUnixFdSrc *self;
    GstElement *child;
    gchar *path;
    gint attempts;
    guint64 interval_us;
    guint generation;
} SocketWait;

static void gst_nv_unixfdsrc_cancel_wait(GstNvUnixFdSrc *self)
{
    g_mutex_lock(&self->wait_lock);
    self->wait_generation++;
    g_cond_broadcast(&self->wait_cond);
    g_mutex_unlock(&self->wait_lock);
}

static gpointer gst_nv_unixfdsrc_wait_socket(gpointer data)
{
    SocketWait *wait = data;
    GstNvUnixFdSrc *self = wait->self;
    gint attempted = 0;
    gboolean found = FALSE, expired = FALSE;

    g_mutex_lock(&self->wait_lock);
    while (wait->generation == self->wait_generation) {
        if (g_file_test(wait->path, G_FILE_TEST_EXISTS)) {
            found = TRUE;
            break;
        }
        if (wait->attempts >= 0 && attempted >= wait->attempts) {
            expired = TRUE;
            break;
        }
        guint64 interval = wait->interval_us ? wait->interval_us : DEFAULT_CONNECTION_INTERVAL;
        gint64 now = g_get_monotonic_time();
        gint64 deadline =
            interval > (guint64)(G_MAXINT64 - now) ? G_MAXINT64 : now + (gint64)interval;
        if (!g_cond_wait_until(&self->wait_cond, &self->wait_lock, deadline))
            attempted++;
    }
    if (found && wait->generation == self->wait_generation)
        gst_element_set_locked_state(wait->child, FALSE);
    else
        found = FALSE;
    g_mutex_unlock(&self->wait_lock);

    if (found) {
        /* The parent may already be PAUSED or PLAYING. A concurrent stop will
         * instead synchronize the child to its newer downward target. */
        gst_element_sync_state_with_parent(wait->child);
    }
    else if (expired) {
        GST_ELEMENT_ERROR(self, RESOURCE, NOT_FOUND, ("socket-path %s not present", wait->path),
                          ("connection-attempts=%d", wait->attempts));
    }
    gst_object_unref(wait->child);
    gst_object_unref(self);
    g_free(wait->path);
    g_free(wait);
    return NULL;
}

static void gst_nv_unixfdsrc_start_wait(GstNvUnixFdSrc *self)
{
    SocketWait *wait = g_new0(SocketWait, 1);
    wait->self = gst_object_ref(self);
    wait->child = gst_object_ref(self->inner);
    wait->path = g_strdup(self->socket_path);
    wait->attempts = self->connection_attempts;
    wait->interval_us = self->connection_interval;
    g_mutex_lock(&self->wait_lock);
    wait->generation = ++self->wait_generation;
    g_mutex_unlock(&self->wait_lock);
    GThread *thread = g_thread_new("nvunixfd-socket", gst_nv_unixfdsrc_wait_socket, wait);
    g_thread_unref(thread);
}

static GstStateChangeReturn gst_nv_unixfdsrc_change_state(GstElement *element,
                                                          GstStateChange transition)
{
    GstNvUnixFdSrc *self = GST_NV_UNIXFDSRC(element);
    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        if (!gst_nv_unixfdsrc_build(self))
            return GST_STATE_CHANGE_FAILURE;
    }
    if (transition == GST_STATE_CHANGE_PAUSED_TO_READY ||
        transition == GST_STATE_CHANGE_READY_TO_NULL) {
        gst_nv_unixfdsrc_cancel_wait(self);
        /* A waiting child was kept in READY; unlock it before the bin drives
         * children downward, so teardown never disposes a live child. */
        if (self->inner)
            gst_element_set_locked_state(self->inner, FALSE);
    }
    gboolean wait_for_socket = transition == GST_STATE_CHANGE_READY_TO_PAUSED &&
                               self->socket_type == G_UNIX_SOCKET_ADDRESS_PATH &&
                               self->socket_path &&
                               !g_file_test(self->socket_path, G_FILE_TEST_EXISTS);
    if (wait_for_socket)
        gst_element_set_locked_state(self->inner, TRUE);
    GstStateChangeReturn ret =
        GST_ELEMENT_CLASS(gst_nv_unixfdsrc_parent_class)->change_state(element, transition);
    if (wait_for_socket) {
        if (ret != GST_STATE_CHANGE_FAILURE) {
            gst_nv_unixfdsrc_start_wait(self);
            /* The locked source is live. Report NO_PREROLL so the containing
             * pipeline can enter PLAYING before the socket appears. */
            if (ret == GST_STATE_CHANGE_SUCCESS)
                ret = GST_STATE_CHANGE_NO_PREROLL;
        }
        else
            gst_element_set_locked_state(self->inner, FALSE);
    }
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_unixfdsrc_teardown(self);
    return ret;
}

static void gst_nv_unixfdsrc_set_property(GObject *obj, guint prop_id, const GValue *value,
                                          GParamSpec *pspec)
{
    GstNvUnixFdSrc *self = GST_NV_UNIXFDSRC(obj);
    switch (prop_id) {
        case SRC_PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 0, obj, "gpu-id");
            break;
        case SRC_PROP_BUFFER_COPY:
            self->buffer_copy = g_value_get_boolean(value);
            log_noop_once(&self->noop_logged, 1, obj, "buffer-copy");
            break;
        case SRC_PROP_BUFFER_TIMESTAMP_COPY:
            self->buffer_timestamp_copy = g_value_get_boolean(value);
            log_noop_once(&self->noop_logged, 2, obj, "buffer-timestamp-copy");
            break;
        case SRC_PROP_COMPUTE_HW:
            self->compute_hw = g_value_get_int(value);
            log_noop_once(&self->noop_logged, 3, obj, "compute-hw");
            break;
        case SRC_PROP_META_DESERIALIZATION_LIB:
            g_free(self->meta_deserialization_lib);
            self->meta_deserialization_lib = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 4, obj, "meta-deserialization-lib");
            break;
        case SRC_PROP_SOCKET_TYPE:
            self->socket_type = g_value_get_enum(value);
            if (self->inner && have_prop(self->inner, "socket-type"))
                g_object_set(self->inner, "socket-type", self->socket_type, NULL);
            break;
        case SRC_PROP_SOCKET_PATH:
            g_free(self->socket_path);
            self->socket_path = g_value_dup_string(value);
            if (self->inner && have_prop(self->inner, "socket-path"))
                g_object_set(self->inner, "socket-path", self->socket_path, NULL);
            break;
        case SRC_PROP_CONNECTION_ATTEMPTS:
            self->connection_attempts = g_value_get_int(value);
            break;
        case SRC_PROP_CONNECTION_INTERVAL:
            self->connection_interval = g_value_get_uint64(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_unixfdsrc_get_property(GObject *obj, guint prop_id, GValue *value,
                                          GParamSpec *pspec)
{
    GstNvUnixFdSrc *self = GST_NV_UNIXFDSRC(obj);
    switch (prop_id) {
        case SRC_PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case SRC_PROP_BUFFER_COPY:
            g_value_set_boolean(value, self->buffer_copy);
            break;
        case SRC_PROP_BUFFER_TIMESTAMP_COPY:
            g_value_set_boolean(value, self->buffer_timestamp_copy);
            break;
        case SRC_PROP_COMPUTE_HW:
            g_value_set_int(value, self->compute_hw);
            break;
        case SRC_PROP_META_DESERIALIZATION_LIB:
            g_value_set_string(value, self->meta_deserialization_lib);
            break;
        case SRC_PROP_SOCKET_TYPE:
            g_value_set_enum(value, self->socket_type);
            break;
        case SRC_PROP_SOCKET_PATH:
            g_value_set_string(value, self->socket_path);
            break;
        case SRC_PROP_CONNECTION_ATTEMPTS:
            g_value_set_int(value, self->connection_attempts);
            break;
        case SRC_PROP_CONNECTION_INTERVAL:
            g_value_set_uint64(value, self->connection_interval);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_unixfdsrc_finalize(GObject *obj)
{
    GstNvUnixFdSrc *self = GST_NV_UNIXFDSRC(obj);
    gst_nv_unixfdsrc_cancel_wait(self);
    g_mutex_clear(&self->wait_lock);
    g_cond_clear(&self->wait_cond);
    g_free(self->socket_path);
    g_free(self->meta_deserialization_lib);
    G_OBJECT_CLASS(gst_nv_unixfdsrc_parent_class)->finalize(obj);
}

static void gst_nv_unixfdsrc_class_init(GstNvUnixFdSrcClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    gobject_class->set_property = gst_nv_unixfdsrc_set_property;
    gobject_class->get_property = gst_nv_unixfdsrc_get_property;
    gobject_class->finalize = gst_nv_unixfdsrc_finalize;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_unixfdsrc_change_state);

    gst_element_class_set_static_metadata(
        element_class, "NvUnixFdSrc", "Source",
        "DeepStream-compatible unixfd source (OSS unixfdsrc wrap)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &src_template);

    g_object_class_install_property(
        gobject_class, SRC_PROP_GPU_ID,
        g_param_spec_uint("gpu-id", "gpu-id", "Device ID of the GPU to be used (dGPU only)", 0,
                          G_MAXUINT, DEFAULT_GPU_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SRC_PROP_BUFFER_COPY,
        g_param_spec_boolean("buffer-copy", "buffer-copy", "Copy buffer for every client",
                             DEFAULT_BUFFER_COPY, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SRC_PROP_BUFFER_TIMESTAMP_COPY,
        g_param_spec_boolean("buffer-timestamp-copy", "buffer-timestamp-copy",
                             "Copy timestamp of received buffer", DEFAULT_BUFFER_TIMESTAMP_COPY,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SRC_PROP_COMPUTE_HW,
        g_param_spec_int("compute-hw", "compute-hw",
                         "Type of computing hardware: 0 default, 1 VIC, 2 GPU", 0, 2,
                         DEFAULT_COMPUTE_HW, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SRC_PROP_META_DESERIALIZATION_LIB,
        g_param_spec_string("meta-deserialization-lib", "meta-deserialization-lib",
                            "Meta deserialization library name", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SRC_PROP_SOCKET_TYPE,
        g_param_spec_enum("socket-type", "socket-type", "The type of underlying socket",
                          G_TYPE_UNIX_SOCKET_ADDRESS_TYPE, DEFAULT_SOCKET_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SRC_PROP_SOCKET_PATH,
        g_param_spec_string("socket-path", "socket-path",
                            "The path to the control socket used to control the shared memory",
                            NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SRC_PROP_CONNECTION_ATTEMPTS,
        g_param_spec_int("connection-attempts", "connection-attempts",
                         "Max number of attempts for connection (-1 = unlimited)", -1, G_MAXINT,
                         DEFAULT_CONNECTION_ATTEMPTS, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, SRC_PROP_CONNECTION_INTERVAL,
        g_param_spec_uint64("connection-interval", "connection-interval",
                            "Connection interval between connection attempts in micro seconds", 0,
                            G_MAXUINT64, DEFAULT_CONNECTION_INTERVAL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_unixfdsrc_init(GstNvUnixFdSrc *self)
{
    GstPadTemplate *tmpl = gst_static_pad_template_get(&src_template);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", tmpl);
    gst_object_unref(tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    gst_bin_set_suppressed_flags(GST_BIN(self), GST_ELEMENT_FLAG_SOURCE | GST_ELEMENT_FLAG_SINK);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SOURCE);
    self->socket_type = DEFAULT_SOCKET_TYPE;
    self->gpu_id = DEFAULT_GPU_ID;
    self->connection_attempts = DEFAULT_CONNECTION_ATTEMPTS;
    self->connection_interval = DEFAULT_CONNECTION_INTERVAL;
    g_mutex_init(&self->wait_lock);
    g_cond_init(&self->wait_cond);
}

gboolean gst_nv_unixfd_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nv_unixfd_debug, "nvunixfd", 0, "nvunixfdsrc/nvunixfdsink");
    if (!gst_element_register(plugin, "nvunixfdsink", GST_RANK_PRIMARY, GST_TYPE_NV_UNIXFDSINK))
        return FALSE;
    return gst_element_register(plugin, "nvunixfdsrc", GST_RANK_PRIMARY, GST_TYPE_NV_UNIXFDSRC);
}
