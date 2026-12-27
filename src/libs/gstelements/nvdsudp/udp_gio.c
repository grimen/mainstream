/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GSocket UDP src/sink used when OSS udpsrc/udpsink are not on the registry.
 * Property names match GStreamer udpsrc/udpsink so the outer wrap can
 * g_object_set the same keys.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "udp_gio.h"

#include <gst/base/gstbasesink.h>
#include <gst/base/gstpushsrc.h>
#include <gio/gio.h>
#include <string.h>
#include <sys/socket.h>

#define GST_CAT_DEFAULT gst_nv_dsudp_gio_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_dsudp_gio_debug);

#define DEFAULT_PORT 5004
#define DEFAULT_ADDRESS "0.0.0.0"
#define DEFAULT_HOST "0.0.0.0"
#define DEFAULT_REUSE TRUE
#define DEFAULT_LOOP TRUE
#define RECV_MAX 65536

static GInetAddress *parse_inet(const char *s)
{
    GInetAddress *a;
    if (!s || s[0] == '\0' || g_strcmp0(s, "0.0.0.0") == 0)
        return g_inet_address_new_any(G_SOCKET_FAMILY_IPV4);
    a = g_inet_address_new_from_string(s);
    if (a)
        return a;
    return g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
}

/* ---- src ---- */

typedef struct _GstNvDsUdpGioSrc {
    GstPushSrc parent;
    gchar *address;
    gint port;
    gboolean reuse;
    gint buffer_size;
    gboolean auto_multicast;
    gboolean loop;
    gchar *multicast_iface;
    guint64 timeout;
    GstCaps *caps;
    GSocket *socket;
    GCancellable *cancellable;
} GstNvDsUdpGioSrc;

typedef struct _GstNvDsUdpGioSrcClass {
    GstPushSrcClass parent_class;
} GstNvDsUdpGioSrcClass;

enum {
    SRC_PROP_0,
    SRC_PROP_PORT,
    SRC_PROP_ADDRESS,
    SRC_PROP_REUSE,
    SRC_PROP_BUFFER_SIZE,
    SRC_PROP_AUTO_MULTICAST,
    SRC_PROP_LOOP,
    SRC_PROP_MULTICAST_IFACE,
    SRC_PROP_TIMEOUT,
    SRC_PROP_CAPS,
    SRC_PROP_USED_SOCKET
};

#define GST_TYPE_NV_DSUDP_GIO_SRC (gst_nv_dsudp_gio_src_get_type())
#define GST_NV_DSUDP_GIO_SRC(o)                                                                    \
    (G_TYPE_CHECK_INSTANCE_CAST((o), GST_TYPE_NV_DSUDP_GIO_SRC, GstNvDsUdpGioSrc))

G_DEFINE_TYPE(GstNvDsUdpGioSrc, gst_nv_dsudp_gio_src, GST_TYPE_PUSH_SRC);

static GstStaticPadTemplate gio_src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nv_dsudp_gio_src_close(GstNvDsUdpGioSrc *self)
{
    if (self->socket) {
        g_socket_close(self->socket, NULL);
        g_clear_object(&self->socket);
    }
}

static gboolean gst_nv_dsudp_gio_src_start(GstBaseSrc *bsrc)
{
    GstNvDsUdpGioSrc *self = GST_NV_DSUDP_GIO_SRC(bsrc);
    GError *err = NULL;
    GInetAddress *ia;
    GSocketAddress *sa;
    GSocket *sock;

    gst_nv_dsudp_gio_src_close(self);
    sock = g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_DATAGRAM, G_SOCKET_PROTOCOL_UDP, &err);
    if (!sock) {
        GST_ERROR_OBJECT(self, "g_socket_new: %s", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    g_socket_set_option(sock, SOL_SOCKET, SO_REUSEADDR, self->reuse ? 1 : 0, NULL);
    if (self->buffer_size > 0)
        g_socket_set_option(sock, SOL_SOCKET, SO_RCVBUF, self->buffer_size, NULL);
    ia = parse_inet(self->address);
    sa = G_SOCKET_ADDRESS(g_inet_socket_address_new(ia, (guint16)self->port));
    g_object_unref(ia);
    if (!g_socket_bind(sock, sa, self->reuse, &err)) {
        GST_ERROR_OBJECT(self, "bind: %s", err ? err->message : "?");
        g_clear_error(&err);
        g_object_unref(sa);
        g_object_unref(sock);
        return FALSE;
    }
    g_object_unref(sa);
    {
        GSocketAddress *bound = g_socket_get_local_address(sock, NULL);
        if (bound && G_IS_INET_SOCKET_ADDRESS(bound))
            self->port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(bound));
        if (bound)
            g_object_unref(bound);
    }
    if (self->auto_multicast && self->address) {
        GInetAddress *group = g_inet_address_new_from_string(self->address);
        if (group && g_inet_address_get_is_multicast(group))
            g_socket_join_multicast_group(sock, group, FALSE, self->multicast_iface, NULL);
        if (group)
            g_object_unref(group);
        g_socket_set_multicast_loopback(sock, self->loop);
    }
    self->socket = sock;
    return TRUE;
}

static gboolean gst_nv_dsudp_gio_src_stop(GstBaseSrc *bsrc)
{
    gst_nv_dsudp_gio_src_close(GST_NV_DSUDP_GIO_SRC(bsrc));
    return TRUE;
}

static gboolean gst_nv_dsudp_gio_src_unlock(GstBaseSrc *bsrc)
{
    GstNvDsUdpGioSrc *self = GST_NV_DSUDP_GIO_SRC(bsrc);
    g_cancellable_cancel(self->cancellable);
    return TRUE;
}

/* The streaming thread calls this for the last change to PLAYING, and that can come
 * after a stop has already cancelled the next receive. Undoing the cancel then would
 * leave the receive waiting and the stop waiting for it. The next change to PLAYING
 * calls this again. */
static gboolean gst_nv_dsudp_gio_src_unlock_stop(GstBaseSrc *bsrc)
{
    GstNvDsUdpGioSrc *self = GST_NV_DSUDP_GIO_SRC(bsrc);
    g_mutex_lock(&bsrc->live_lock);
    if (bsrc->live_running)
        g_cancellable_reset(self->cancellable);
    g_mutex_unlock(&bsrc->live_lock);
    return TRUE;
}

static GstCaps *gst_nv_dsudp_gio_src_get_caps(GstBaseSrc *bsrc, GstCaps *filter)
{
    GstNvDsUdpGioSrc *self = GST_NV_DSUDP_GIO_SRC(bsrc);
    GstCaps *caps = self->caps ? gst_caps_ref(self->caps) : gst_caps_new_any();
    if (filter) {
        GstCaps *f = gst_caps_intersect_full(filter, caps, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(caps);
        caps = f;
    }
    return caps;
}

static GstFlowReturn gst_nv_dsudp_gio_src_create(GstPushSrc *psrc, GstBuffer **buf)
{
    GstNvDsUdpGioSrc *self = GST_NV_DSUDP_GIO_SRC(psrc);
    GstBuffer *buffer;
    GstMapInfo map;
    GError *err = NULL;
    gssize n;

    if (!self->socket)
        return GST_FLOW_ERROR;
    buffer = gst_buffer_new_allocate(NULL, RECV_MAX, NULL);
    if (!buffer)
        return GST_FLOW_ERROR;
    if (!gst_buffer_map(buffer, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buffer);
        return GST_FLOW_ERROR;
    }
    /* udpsrc "timeout" contract: post a GstUDPSrcTimeout element message
     * each time no packet arrived for `timeout` ns, then keep waiting. */
    while (self->timeout > 0 &&
           !g_socket_condition_timed_wait(self->socket, G_IO_IN,
                                          (gint64)MIN(self->timeout / 1000, G_MAXINT64),
                                          self->cancellable, &err)) {
        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_TIMED_OUT))
            break;
        g_clear_error(&err);
        gst_element_post_message(
            GST_ELEMENT(self),
            gst_message_new_element(GST_OBJECT(self),
                                    gst_structure_new("GstUDPSrcTimeout", "timeout", G_TYPE_UINT64,
                                                      self->timeout, NULL)));
    }
    n = err ? -1
            : g_socket_receive(self->socket, (gchar *)map.data, map.size, self->cancellable, &err);
    gst_buffer_unmap(buffer, &map);
    if (n < 0) {
        gst_buffer_unref(buffer);
        if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            g_clear_error(&err);
            return GST_FLOW_FLUSHING;
        }
        GST_ERROR_OBJECT(self, "recv: %s", err ? err->message : "?");
        g_clear_error(&err);
        return GST_FLOW_ERROR;
    }
    gst_buffer_set_size(buffer, (gsize)n);
    *buf = buffer;
    return GST_FLOW_OK;
}

static void gst_nv_dsudp_gio_src_set_property(GObject *obj, guint id, const GValue *value,
                                              GParamSpec *pspec)
{
    GstNvDsUdpGioSrc *self = GST_NV_DSUDP_GIO_SRC(obj);
    switch (id) {
        case SRC_PROP_PORT:
            self->port = g_value_get_int(value);
            break;
        case SRC_PROP_ADDRESS:
            g_free(self->address);
            self->address = g_value_dup_string(value);
            break;
        case SRC_PROP_REUSE:
            self->reuse = g_value_get_boolean(value);
            break;
        case SRC_PROP_BUFFER_SIZE:
            self->buffer_size = g_value_get_int(value);
            break;
        case SRC_PROP_AUTO_MULTICAST:
            self->auto_multicast = g_value_get_boolean(value);
            break;
        case SRC_PROP_LOOP:
            self->loop = g_value_get_boolean(value);
            break;
        case SRC_PROP_MULTICAST_IFACE:
            g_free(self->multicast_iface);
            self->multicast_iface = g_value_dup_string(value);
            break;
        case SRC_PROP_TIMEOUT:
            self->timeout = g_value_get_uint64(value);
            break;
        case SRC_PROP_CAPS:
            if (self->caps)
                gst_caps_unref(self->caps);
            self->caps = g_value_dup_boxed(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nv_dsudp_gio_src_get_property(GObject *obj, guint id, GValue *value,
                                              GParamSpec *pspec)
{
    GstNvDsUdpGioSrc *self = GST_NV_DSUDP_GIO_SRC(obj);
    switch (id) {
        case SRC_PROP_PORT:
            g_value_set_int(value, self->port);
            break;
        case SRC_PROP_ADDRESS:
            g_value_set_string(value, self->address);
            break;
        case SRC_PROP_REUSE:
            g_value_set_boolean(value, self->reuse);
            break;
        case SRC_PROP_BUFFER_SIZE:
            g_value_set_int(value, self->buffer_size);
            break;
        case SRC_PROP_AUTO_MULTICAST:
            g_value_set_boolean(value, self->auto_multicast);
            break;
        case SRC_PROP_LOOP:
            g_value_set_boolean(value, self->loop);
            break;
        case SRC_PROP_MULTICAST_IFACE:
            g_value_set_string(value, self->multicast_iface);
            break;
        case SRC_PROP_TIMEOUT:
            g_value_set_uint64(value, self->timeout);
            break;
        case SRC_PROP_CAPS:
            gst_value_set_caps(value, self->caps);
            break;
        case SRC_PROP_USED_SOCKET:
            g_value_set_object(value, self->socket);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nv_dsudp_gio_src_finalize(GObject *obj)
{
    GstNvDsUdpGioSrc *self = GST_NV_DSUDP_GIO_SRC(obj);
    gst_nv_dsudp_gio_src_close(self);
    g_free(self->address);
    g_free(self->multicast_iface);
    if (self->caps)
        gst_caps_unref(self->caps);
    g_clear_object(&self->cancellable);
    G_OBJECT_CLASS(gst_nv_dsudp_gio_src_parent_class)->finalize(obj);
}

static void gst_nv_dsudp_gio_src_class_init(GstNvDsUdpGioSrcClass *klass)
{
    GObjectClass *go = G_OBJECT_CLASS(klass);
    GstElementClass *el = GST_ELEMENT_CLASS(klass);
    GstBaseSrcClass *bs = GST_BASE_SRC_CLASS(klass);
    GstPushSrcClass *ps = GST_PUSH_SRC_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_dsudp_gio_debug, "nvdsudp-gio", 0, "GSocket UDP fallback");

    go->set_property = gst_nv_dsudp_gio_src_set_property;
    go->get_property = gst_nv_dsudp_gio_src_get_property;
    go->finalize = gst_nv_dsudp_gio_src_finalize;
    bs->start = gst_nv_dsudp_gio_src_start;
    bs->stop = gst_nv_dsudp_gio_src_stop;
    bs->unlock = gst_nv_dsudp_gio_src_unlock;
    bs->unlock_stop = gst_nv_dsudp_gio_src_unlock_stop;
    bs->get_caps = gst_nv_dsudp_gio_src_get_caps;
    ps->create = gst_nv_dsudp_gio_src_create;

    gst_element_class_set_static_metadata(el, "nvdsudp GIO src", "Source/Network",
                                          "Internal UDP source", "mainstream contributors");
    gst_element_class_add_static_pad_template(el, &gio_src_template);

    g_object_class_install_property(
        go, SRC_PROP_PORT,
        g_param_spec_int("port", "port", "The port to receive the packets from, 0=allocate", 0,
                         G_MAXUINT16, DEFAULT_PORT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_ADDRESS,
        g_param_spec_string("address", "address", "Address to receive packets for", DEFAULT_ADDRESS,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_REUSE,
        g_param_spec_boolean("reuse", "reuse", "Enable reuse of the port", DEFAULT_REUSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_BUFFER_SIZE,
        g_param_spec_int("buffer-size", "buffer-size", "Kernel receive buffer in bytes, 0=default",
                         0, G_MAXINT, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_AUTO_MULTICAST,
        g_param_spec_boolean("auto-multicast", "auto-multicast",
                             "Automatically join/leave multicast groups", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_LOOP,
        g_param_spec_boolean("loop", "loop", "Multicast loopback", DEFAULT_LOOP,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_MULTICAST_IFACE,
        g_param_spec_string("multicast-iface", "multicast-iface", "Multicast interface", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_TIMEOUT,
        g_param_spec_uint64("timeout", "timeout", "Post a message after timeout nanoseconds", 0,
                            G_MAXUINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SRC_PROP_CAPS,
                                    g_param_spec_boxed("caps", "caps", "The caps of the source pad",
                                                       GST_TYPE_CAPS,
                                                       G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SRC_PROP_USED_SOCKET,
                                    g_param_spec_object("used-socket", "used-socket",
                                                        "Socket currently in use", G_TYPE_SOCKET,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_dsudp_gio_src_init(GstNvDsUdpGioSrc *self)
{
    self->address = g_strdup(DEFAULT_ADDRESS);
    self->port = DEFAULT_PORT;
    self->reuse = DEFAULT_REUSE;
    self->auto_multicast = TRUE;
    self->loop = DEFAULT_LOOP;
    self->cancellable = g_cancellable_new();
    gst_base_src_set_live(GST_BASE_SRC(self), TRUE);
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
    gst_base_src_set_do_timestamp(GST_BASE_SRC(self), TRUE);
}

GstElement *gst_nv_dsudp_gio_src_new(void)
{
    return g_object_new(GST_TYPE_NV_DSUDP_GIO_SRC, NULL);
}

/* ---- sink ---- */

typedef struct _GstNvDsUdpGioSink {
    GstBaseSink parent;
    gchar *host;
    gint port;
    gboolean auto_multicast;
    gboolean loop;
    gboolean close_socket;
    GSocket *socket;
    GSocketAddress *dest;
} GstNvDsUdpGioSink;

typedef struct _GstNvDsUdpGioSinkClass {
    GstBaseSinkClass parent_class;
} GstNvDsUdpGioSinkClass;

enum {
    SINK_PROP_0,
    SINK_PROP_HOST,
    SINK_PROP_PORT,
    SINK_PROP_AUTO_MULTICAST,
    SINK_PROP_LOOP,
    SINK_PROP_CLOSE_SOCKET,
    SINK_PROP_SOCKET
};

#define GST_TYPE_NV_DSUDP_GIO_SINK (gst_nv_dsudp_gio_sink_get_type())
#define GST_NV_DSUDP_GIO_SINK(o)                                                                   \
    (G_TYPE_CHECK_INSTANCE_CAST((o), GST_TYPE_NV_DSUDP_GIO_SINK, GstNvDsUdpGioSink))

G_DEFINE_TYPE(GstNvDsUdpGioSink, gst_nv_dsudp_gio_sink, GST_TYPE_BASE_SINK);

static GstStaticPadTemplate gio_sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nv_dsudp_gio_sink_close(GstNvDsUdpGioSink *self)
{
    g_clear_object(&self->dest);
    if (self->socket && self->close_socket)
        g_socket_close(self->socket, NULL);
    g_clear_object(&self->socket);
}

static gboolean gst_nv_dsudp_gio_sink_start(GstBaseSink *bsink)
{
    GstNvDsUdpGioSink *self = GST_NV_DSUDP_GIO_SINK(bsink);
    GError *err = NULL;
    GInetAddress *ia;

    if (!self->socket) {
        self->socket =
            g_socket_new(G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_DATAGRAM, G_SOCKET_PROTOCOL_UDP, &err);
        if (!self->socket) {
            GST_ERROR_OBJECT(self, "g_socket_new: %s", err ? err->message : "?");
            g_clear_error(&err);
            return FALSE;
        }
    }
    g_clear_object(&self->dest);
    ia = parse_inet(self->host);
    self->dest = G_SOCKET_ADDRESS(g_inet_socket_address_new(ia, (guint16)self->port));
    if (self->auto_multicast && g_inet_address_get_is_multicast(ia)) {
        g_socket_join_multicast_group(self->socket, ia, FALSE, NULL, NULL);
        g_socket_set_multicast_loopback(self->socket, self->loop);
    }
    g_object_unref(ia);
    return TRUE;
}

static gboolean gst_nv_dsudp_gio_sink_stop(GstBaseSink *bsink)
{
    gst_nv_dsudp_gio_sink_close(GST_NV_DSUDP_GIO_SINK(bsink));
    return TRUE;
}

static GstFlowReturn gst_nv_dsudp_gio_sink_render(GstBaseSink *bsink, GstBuffer *buf)
{
    GstNvDsUdpGioSink *self = GST_NV_DSUDP_GIO_SINK(bsink);
    GstMapInfo map;
    GError *err = NULL;
    gssize n;

    if (!self->socket || !self->dest)
        return GST_FLOW_ERROR;
    if (!gst_buffer_map(buf, &map, GST_MAP_READ))
        return GST_FLOW_ERROR;
    n = g_socket_send_to(self->socket, self->dest, (const gchar *)map.data, map.size, NULL, &err);
    gst_buffer_unmap(buf, &map);
    if (n < 0) {
        GST_ERROR_OBJECT(self, "send: %s", err ? err->message : "?");
        g_clear_error(&err);
        return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}

static void gst_nv_dsudp_gio_sink_set_property(GObject *obj, guint id, const GValue *value,
                                               GParamSpec *pspec)
{
    GstNvDsUdpGioSink *self = GST_NV_DSUDP_GIO_SINK(obj);
    switch (id) {
        case SINK_PROP_HOST:
            g_free(self->host);
            self->host = g_value_dup_string(value);
            break;
        case SINK_PROP_PORT:
            self->port = g_value_get_int(value);
            break;
        case SINK_PROP_AUTO_MULTICAST:
            self->auto_multicast = g_value_get_boolean(value);
            break;
        case SINK_PROP_LOOP:
            self->loop = g_value_get_boolean(value);
            break;
        case SINK_PROP_CLOSE_SOCKET:
            self->close_socket = g_value_get_boolean(value);
            break;
        case SINK_PROP_SOCKET:
            g_clear_object(&self->socket);
            self->socket = g_value_dup_object(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nv_dsudp_gio_sink_get_property(GObject *obj, guint id, GValue *value,
                                               GParamSpec *pspec)
{
    GstNvDsUdpGioSink *self = GST_NV_DSUDP_GIO_SINK(obj);
    switch (id) {
        case SINK_PROP_HOST:
            g_value_set_string(value, self->host);
            break;
        case SINK_PROP_PORT:
            g_value_set_int(value, self->port);
            break;
        case SINK_PROP_AUTO_MULTICAST:
            g_value_set_boolean(value, self->auto_multicast);
            break;
        case SINK_PROP_LOOP:
            g_value_set_boolean(value, self->loop);
            break;
        case SINK_PROP_CLOSE_SOCKET:
            g_value_set_boolean(value, self->close_socket);
            break;
        case SINK_PROP_SOCKET:
            g_value_set_object(value, self->socket);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nv_dsudp_gio_sink_finalize(GObject *obj)
{
    GstNvDsUdpGioSink *self = GST_NV_DSUDP_GIO_SINK(obj);
    gst_nv_dsudp_gio_sink_close(self);
    g_free(self->host);
    G_OBJECT_CLASS(gst_nv_dsudp_gio_sink_parent_class)->finalize(obj);
}

static void gst_nv_dsudp_gio_sink_class_init(GstNvDsUdpGioSinkClass *klass)
{
    GObjectClass *go = G_OBJECT_CLASS(klass);
    GstElementClass *el = GST_ELEMENT_CLASS(klass);
    GstBaseSinkClass *bs = GST_BASE_SINK_CLASS(klass);

    go->set_property = gst_nv_dsudp_gio_sink_set_property;
    go->get_property = gst_nv_dsudp_gio_sink_get_property;
    go->finalize = gst_nv_dsudp_gio_sink_finalize;
    bs->start = gst_nv_dsudp_gio_sink_start;
    bs->stop = gst_nv_dsudp_gio_sink_stop;
    bs->render = gst_nv_dsudp_gio_sink_render;

    gst_element_class_set_static_metadata(el, "nvdsudp GIO sink", "Sink/Network",
                                          "Internal UDP sink", "mainstream contributors");
    gst_element_class_add_static_pad_template(el, &gio_sink_template);

    g_object_class_install_property(
        go, SINK_PROP_HOST,
        g_param_spec_string("host", "host", "The host/IP/Multicast group to send the packets to",
                            DEFAULT_HOST, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_PORT,
        g_param_spec_int("port", "port", "The port to send the packets to", 0, 65535, DEFAULT_PORT,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_AUTO_MULTICAST,
        g_param_spec_boolean("auto-multicast", "auto-multicast",
                             "Automatically join/leave multicast groups", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_LOOP,
        g_param_spec_boolean("loop", "loop", "Multicast loopback", DEFAULT_LOOP,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_CLOSE_SOCKET,
        g_param_spec_boolean("close-socket", "close-socket", "Close socket on state change", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_SOCKET,
        g_param_spec_object("socket", "socket", "Socket to use for UDP sending", G_TYPE_SOCKET,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_dsudp_gio_sink_init(GstNvDsUdpGioSink *self)
{
    self->host = g_strdup(DEFAULT_HOST);
    self->port = DEFAULT_PORT;
    self->loop = DEFAULT_LOOP;
    self->close_socket = TRUE;
    gst_base_sink_set_sync(GST_BASE_SINK(self), FALSE);
}

GstElement *gst_nv_dsudp_gio_sink_new(void)
{
    return g_object_new(GST_TYPE_NV_DSUDP_GIO_SINK, NULL);
}
