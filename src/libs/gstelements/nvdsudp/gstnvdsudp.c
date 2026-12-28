/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsudpsrc / nvdsudpsink — clean-room GstBin wrap of OSS udpsrc/udpsink.
 * GREEN gst-nvdsudp is Apache but wants Rivermax/CUDA; Rivermax is a no-op
 * here. DS property names from the public nvdsudpsrc/sink tables + GREEN
 * g_param_spec list. GSocket inner is used when udpsrc/udpsink are absent.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsudp.h"
#include "udp_gio.h"

#include <gio/gio.h>
#include <gst/base/gstbasesrc.h>
#include <stdarg.h>
#include <string.h>

#define GST_CAT_DEFAULT gst_nv_dsudp_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_dsudp_debug);

#define UDP_DEFAULT_PORT 5004
#define UDP_DEFAULT_ADDRESS "0.0.0.0"
#define UDP_DEFAULT_HOST "0.0.0.0"
#define UDP_DEFAULT_URI "udp://0.0.0.0:5004"
#define DEFAULT_PAYLOAD_SIZE_SRC 1500
#define DEFAULT_PAYLOAD_SIZE_SINK 1400
#define DEFAULT_HEADER_SIZE 0
#define DEFAULT_NUM_PACKETS 10000
#define DEFAULT_PAYLOAD_MULTIPLE 1000
#define DEFAULT_PACKETS 10
#define DEFAULT_CHUNK_SIZE 100
#define DEFAULT_PACKETS_PER_LINE 4
#define GPU_ID_INVALID (-1)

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
    GST_INFO_OBJECT(GST_OBJECT(obj), "%s accepted (Rivermax no-op on this wrap)", name);
}

static void drop_child(GstBin *bin, GstElement **slot)
{
    GstElement *e = *slot;
    if (!e)
        return;
    gst_bin_remove(bin, e);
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

static gchar *make_udp_uri(const char *host, gint port)
{
    return g_strdup_printf("udp://%s:%d", host ? host : UDP_DEFAULT_ADDRESS, port);
}

static gboolean parse_udp_uri(const char *uri, gchar **host, gint *port)
{
    gchar *protocol;
    gchar *location;
    gchar *col;

    if (!uri)
        return FALSE;
    protocol = gst_uri_get_protocol(uri);
    if (!protocol || g_strcmp0(protocol, "udp") != 0) {
        g_free(protocol);
        return FALSE;
    }
    g_free(protocol);
    location = gst_uri_get_location(uri);
    if (!location)
        return FALSE;
    col = strrchr(location, ':');
    if (col) {
        *host = g_strndup(location, (gsize)(col - location));
        *port = (gint)g_ascii_strtoll(col + 1, NULL, 10);
    }
    else {
        *host = g_strdup(location);
        *port = UDP_DEFAULT_PORT;
    }
    g_free(location);
    return TRUE;
}

static gint socket_local_port(GSocket *sock)
{
    GSocketAddress *sa;
    gint port = 0;
    if (!sock)
        return 0;
    sa = g_socket_get_local_address(sock, NULL);
    if (sa && G_IS_INET_SOCKET_ADDRESS(sa))
        port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(sa));
    if (sa)
        g_object_unref(sa);
    return port;
}

static gint inner_bound_port(GstElement *inner)
{
    GSocket *sock = NULL;
    gint port = 0;
    if (!inner)
        return 0;
    if (have_prop(inner, "used-socket"))
        g_object_get(inner, "used-socket", &sock, NULL);
    else if (have_prop(inner, "socket"))
        g_object_get(inner, "socket", &sock, NULL);
    port = socket_local_port(sock);
    if (sock)
        g_object_unref(sock);
    return port;
}

static void apply_if(GstElement *e, const char *name, ...)
{
    va_list ap;
    if (!have_prop(e, name))
        return;
    va_start(ap, name);
    g_object_set_valist(G_OBJECT(e), name, ap);
    va_end(ap);
}

/* ---- nvdsudpsrc ---- */

typedef struct _GstNvDsUdpSrcWrap {
    GstBin parent;
    GstPad *ghost_src;
    GstElement *inner;
    gboolean built;

    gint port;
    gchar *address;
    gchar *uri;
    guint payload_size;
    guint header_size;
    guint num_packets;
    gchar *local_iface_ip;
    GstCaps *caps;
    gboolean reuse;
    gint buffer_size;
    guint64 timeout;
    gchar *multicast_iface;
    gboolean auto_multicast;
    gboolean loop;
    gchar *source_address;
    guint payload_multiple;
    gint gpu_id;
    gboolean use_rtp_timestamp;
    gboolean adjust_leap_seconds;
    gchar *ptp_src;
    gchar *st2022_7_streams;
    guint64 latency_offset;
    guint noop_logged;
    gboolean inner_stale; /* endpoint props stored while running; object lock */
} GstNvDsUdpSrcWrap;

typedef struct _GstNvDsUdpSrcWrapClass {
    GstBinClass parent_class;
} GstNvDsUdpSrcWrapClass;

enum {
    SRC_PROP_0,
    SRC_PROP_PORT,
    SRC_PROP_PAYLOAD_SIZE,
    SRC_PROP_HEADER_SIZE,
    SRC_PROP_NUM_PACKETS,
    SRC_PROP_URI,
    SRC_PROP_LOCAL_IFACE_IP,
    SRC_PROP_CAPS,
    SRC_PROP_BUFFER_SIZE,
    SRC_PROP_REUSE,
    SRC_PROP_TIMEOUT,
    SRC_PROP_ADDRESS,
    SRC_PROP_USED_SOCKET,
    SRC_PROP_MULTICAST_IFACE,
    SRC_PROP_AUTO_MULTICAST,
    SRC_PROP_LOOP,
    SRC_PROP_SOURCE_ADDRESS,
    SRC_PROP_PAYLOAD_MULTIPLE,
    SRC_PROP_GPU_ID,
    SRC_PROP_USE_RTP_TIMESTAMP,
    SRC_PROP_ADJUST_LEAP_SECONDS,
    SRC_PROP_PTP_SRC,
    SRC_PROP_ST2022_7_STREAMS,
    SRC_PROP_LATENCY_OFFSET
};

#define GST_TYPE_NV_DSUDPSRC (gst_nv_dsudpsrc_get_type())
#define GST_NV_DSUDPSRC(o)                                                                         \
    (G_TYPE_CHECK_INSTANCE_CAST((o), GST_TYPE_NV_DSUDPSRC, GstNvDsUdpSrcWrap))

G_DEFINE_TYPE(GstNvDsUdpSrcWrap, gst_nv_dsudpsrc, GST_TYPE_BIN);

static GstStaticPadTemplate src_pad_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nv_dsudpsrc_sync_uri(GstNvDsUdpSrcWrap *self)
{
    g_free(self->uri);
    self->uri = make_udp_uri(self->address, self->port);
}

static void gst_nv_dsudpsrc_apply(GstNvDsUdpSrcWrap *self)
{
    GstElement *in = self->inner;
    apply_if(in, "port", self->port, NULL);
    apply_if(in, "address", self->address, NULL);
    apply_if(in, "reuse", self->reuse, NULL);
    apply_if(in, "buffer-size", self->buffer_size, NULL);
    apply_if(in, "timeout", self->timeout, NULL);
    apply_if(in, "auto-multicast", self->auto_multicast, NULL);
    apply_if(in, "loop", self->loop, NULL);
    apply_if(in, "multicast-iface", self->multicast_iface, NULL);
    apply_if(in, "caps", self->caps, NULL);
    if (self->uri && have_prop(in, "uri"))
        apply_if(in, "uri", self->uri, NULL);
}

/* DS (gst-nvdsudp/gstnvdsudpsrc.c set_property) only stores the endpoint and
 * socket properties; gst_nvdsudpsrc_start() binds them on the next start.
 * udpsrc frees its uri string on a port/address/uri write while its streaming
 * thread may read it, so a running inner is never handed these writes: they
 * are stored and applied before the next READY->PAUSED. Returns TRUE when the
 * write was deferred. */
static gboolean gst_nv_dsudpsrc_defer(GstNvDsUdpSrcWrap *self, const char *name)
{
    gboolean running;
    GST_OBJECT_LOCK(self);
    running = GST_STATE(self) >= GST_STATE_PAUSED || GST_STATE_PENDING(self) >= GST_STATE_PAUSED;
    if (running)
        self->inner_stale = TRUE;
    GST_OBJECT_UNLOCK(self);
    if (running)
        GST_INFO_OBJECT(self, "%s stored while running; it takes effect on the next start", name);
    return running;
}

/* READY->PAUSED with stored writes: the inner has no streaming thread yet.
 * udpsrc binds at NULL->READY, so it is cycled through NULL to bind the stored
 * endpoint now, as DS does at start. */
static gboolean gst_nv_dsudpsrc_apply_stale(GstNvDsUdpSrcWrap *self)
{
    gboolean stale;
    GST_OBJECT_LOCK(self);
    stale = self->inner_stale;
    self->inner_stale = FALSE;
    GST_OBJECT_UNLOCK(self);
    if (!stale)
        return TRUE;
    gst_element_set_state(self->inner, GST_STATE_NULL);
    gst_nv_dsudpsrc_apply(self);
    return gst_element_set_state(self->inner, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE;
}

/* udpsrc replaces its cancellable in unlock_stop, on the streaming thread, while a stop
 * cancels it in unlock. Before GStreamer 1.24.10 nothing keeps the two apart, so a
 * receiver stopped right after it started could use a freed cancellable and crash. In
 * every version the replacement can also drop the cancel, and the stop then hangs. This
 * subclass runs the two one at a time, and keeps the cancel once a stop has begun (see
 * gst_nv_dsudp_gio_src_unlock_stop). */
static GMutex g_udpsrc_unlock_mutex;
static GstBaseSrcClass *g_udpsrc_parent;

static gboolean safe_udpsrc_unlock(GstBaseSrc *bsrc)
{
    gboolean ok;
    g_mutex_lock(&g_udpsrc_unlock_mutex);
    ok = g_udpsrc_parent->unlock(bsrc);
    g_mutex_unlock(&g_udpsrc_unlock_mutex);
    return ok;
}

static gboolean safe_udpsrc_unlock_stop(GstBaseSrc *bsrc)
{
    gboolean ok = TRUE;
    g_mutex_lock(&bsrc->live_lock);
    if (bsrc->live_running) {
        g_mutex_lock(&g_udpsrc_unlock_mutex);
        ok = g_udpsrc_parent->unlock_stop(bsrc);
        g_mutex_unlock(&g_udpsrc_unlock_mutex);
    }
    g_mutex_unlock(&bsrc->live_lock);
    return ok;
}

static void safe_udpsrc_class_init(gpointer klass, gpointer data)
{
    GstBaseSrcClass *base = GST_BASE_SRC_CLASS(klass);
    (void)data;
    g_udpsrc_parent = g_type_class_peek_parent(klass);
    base->unlock = safe_udpsrc_unlock;
    base->unlock_stop = safe_udpsrc_unlock_stop;
}

static GstElement *make_udpsrc(void)
{
    static gsize safe_type;
    GstElement *plain = gst_element_factory_make("udpsrc", "udpsrc");
    GstElement *safe;
    if (!plain || g_strcmp0(G_OBJECT_TYPE_NAME(plain), "GstUDPSrc") != 0)
        return plain;
    if (g_once_init_enter(&safe_type)) {
        GTypeQuery q;
        g_type_query(G_OBJECT_TYPE(plain), &q);
        g_once_init_leave(
            &safe_type, g_type_register_static_simple(G_OBJECT_TYPE(plain), "GstNvDsUdpSrcReceiver",
                                                      q.class_size, safe_udpsrc_class_init,
                                                      q.instance_size, NULL, 0));
    }
    safe = g_object_new(safe_type, "name", "udpsrc", NULL);
    gst_object_unref(plain);
    return safe;
}

static void gst_nv_dsudpsrc_teardown(GstNvDsUdpSrcWrap *self)
{
    if (self->ghost_src && GST_IS_GHOST_PAD(self->ghost_src))
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    drop_child(GST_BIN(self), &self->inner);
    self->built = FALSE;
}

static gboolean gst_nv_dsudpsrc_build(GstNvDsUdpSrcWrap *self)
{
    if (self->built)
        return TRUE;
    if (have_factory("udpsrc"))
        self->inner = make_udpsrc();
    else
        self->inner = gst_nv_dsudp_gio_src_new();
    if (!self->inner)
        return FALSE;
    GST_OBJECT_LOCK(self);
    self->inner_stale = FALSE;
    GST_OBJECT_UNLOCK(self);
    gst_nv_dsudpsrc_apply(self);
    if (!gst_bin_add(GST_BIN(self), self->inner)) {
        gst_object_unref(self->inner);
        self->inner = NULL;
        return FALSE;
    }
    if (!ghost_to(GST_GHOST_PAD(self->ghost_src), self->inner, "src")) {
        gst_nv_dsudpsrc_teardown(self);
        return FALSE;
    }
    self->built = TRUE;
    return TRUE;
}

static GstStateChangeReturn gst_nv_dsudpsrc_change_state(GstElement *element,
                                                         GstStateChange transition)
{
    GstNvDsUdpSrcWrap *self = GST_NV_DSUDPSRC(element);
    GstStateChangeReturn ret;
    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        if (!gst_nv_dsudpsrc_build(self))
            return GST_STATE_CHANGE_FAILURE;
    }
    if (transition == GST_STATE_CHANGE_READY_TO_PAUSED && !gst_nv_dsudpsrc_apply_stale(self))
        return GST_STATE_CHANGE_FAILURE;
    ret = GST_ELEMENT_CLASS(gst_nv_dsudpsrc_parent_class)->change_state(element, transition);
    if (ret != GST_STATE_CHANGE_FAILURE && transition == GST_STATE_CHANGE_READY_TO_PAUSED &&
        self->port == 0) {
        gint bound = inner_bound_port(self->inner);
        if (bound > 0) {
            self->port = bound;
            gst_nv_dsudpsrc_sync_uri(self);
        }
    }
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_dsudpsrc_teardown(self);
    return ret;
}

static void gst_nv_dsudpsrc_set_property(GObject *obj, guint id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvDsUdpSrcWrap *self = GST_NV_DSUDPSRC(obj);
    switch (id) {
        case SRC_PROP_PORT:
            self->port = g_value_get_int(value);
            gst_nv_dsudpsrc_sync_uri(self);
            if (!gst_nv_dsudpsrc_defer(self, "port"))
                apply_if(self->inner, "port", self->port, NULL);
            break;
        case SRC_PROP_ADDRESS:
            g_free(self->address);
            self->address = g_value_dup_string(value);
            gst_nv_dsudpsrc_sync_uri(self);
            if (!gst_nv_dsudpsrc_defer(self, "address"))
                apply_if(self->inner, "address", self->address, NULL);
            break;
        case SRC_PROP_URI: {
            gchar *host = NULL;
            gint port = self->port;
            const gchar *uri = g_value_get_string(value);
            /* Like upstream gst_nvdsudpsrc_set_uri: a non-udp:// URI is
             * rejected and the current endpoint is kept. */
            if (!parse_udp_uri(uri, &host, &port)) {
                GST_WARNING_OBJECT(self, "rejecting non-udp uri %s", uri ? uri : "(null)");
                break;
            }
            g_free(self->uri);
            self->uri = g_strdup(uri);
            g_free(self->address);
            self->address = host;
            self->port = port;
            if (gst_nv_dsudpsrc_defer(self, "uri"))
                break;
            apply_if(self->inner, "address", self->address, NULL);
            apply_if(self->inner, "port", self->port, NULL);
            apply_if(self->inner, "uri", self->uri, NULL);
            break;
        }
        case SRC_PROP_PAYLOAD_SIZE:
            self->payload_size = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 0, obj, "payload-size");
            break;
        case SRC_PROP_HEADER_SIZE:
            self->header_size = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 1, obj, "header-size");
            break;
        case SRC_PROP_NUM_PACKETS:
            self->num_packets = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 2, obj, "num-packets");
            break;
        case SRC_PROP_LOCAL_IFACE_IP:
            g_free(self->local_iface_ip);
            self->local_iface_ip = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 3, obj, "local-iface-ip");
            break;
        case SRC_PROP_CAPS:
            if (self->caps)
                gst_caps_unref(self->caps);
            self->caps = g_value_dup_boxed(value);
            apply_if(self->inner, "caps", self->caps, NULL);
            break;
        case SRC_PROP_BUFFER_SIZE:
            self->buffer_size = g_value_get_int(value);
            if (!gst_nv_dsudpsrc_defer(self, "buffer-size"))
                apply_if(self->inner, "buffer-size", self->buffer_size, NULL);
            break;
        case SRC_PROP_REUSE:
            self->reuse = g_value_get_boolean(value);
            if (!gst_nv_dsudpsrc_defer(self, "reuse"))
                apply_if(self->inner, "reuse", self->reuse, NULL);
            break;
        case SRC_PROP_TIMEOUT:
            self->timeout = g_value_get_uint64(value);
            apply_if(self->inner, "timeout", self->timeout, NULL);
            break;
        case SRC_PROP_MULTICAST_IFACE:
            g_free(self->multicast_iface);
            self->multicast_iface = g_value_dup_string(value);
            if (!gst_nv_dsudpsrc_defer(self, "multicast-iface"))
                apply_if(self->inner, "multicast-iface", self->multicast_iface, NULL);
            break;
        case SRC_PROP_AUTO_MULTICAST:
            self->auto_multicast = g_value_get_boolean(value);
            if (!gst_nv_dsudpsrc_defer(self, "auto-multicast"))
                apply_if(self->inner, "auto-multicast", self->auto_multicast, NULL);
            break;
        case SRC_PROP_LOOP:
            self->loop = g_value_get_boolean(value);
            if (!gst_nv_dsudpsrc_defer(self, "loop"))
                apply_if(self->inner, "loop", self->loop, NULL);
            break;
        case SRC_PROP_SOURCE_ADDRESS:
            g_free(self->source_address);
            self->source_address = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 4, obj, "source-address");
            break;
        case SRC_PROP_PAYLOAD_MULTIPLE:
            self->payload_multiple = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 5, obj, "payload-multiple");
            break;
        case SRC_PROP_GPU_ID:
            self->gpu_id = g_value_get_int(value);
            log_noop_once(&self->noop_logged, 6, obj, "gpu-id");
            break;
        case SRC_PROP_USE_RTP_TIMESTAMP:
            self->use_rtp_timestamp = g_value_get_boolean(value);
            log_noop_once(&self->noop_logged, 7, obj, "use-rtp-timestamp");
            break;
        case SRC_PROP_ADJUST_LEAP_SECONDS:
            self->adjust_leap_seconds = g_value_get_boolean(value);
            log_noop_once(&self->noop_logged, 8, obj, "adjust-leap-seconds");
            break;
        case SRC_PROP_PTP_SRC:
            g_free(self->ptp_src);
            self->ptp_src = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 9, obj, "ptp-src");
            break;
        case SRC_PROP_ST2022_7_STREAMS:
            g_free(self->st2022_7_streams);
            self->st2022_7_streams = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 10, obj, "st2022-7-streams");
            break;
        case SRC_PROP_LATENCY_OFFSET:
            self->latency_offset = g_value_get_uint64(value);
            log_noop_once(&self->noop_logged, 11, obj, "latency-offset");
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nv_dsudpsrc_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec)
{
    GstNvDsUdpSrcWrap *self = GST_NV_DSUDPSRC(obj);
    switch (id) {
        case SRC_PROP_PORT: {
            gint port = self->port;
            if (port == 0)
                port = inner_bound_port(self->inner);
            g_value_set_int(value, port);
            break;
        }
        case SRC_PROP_PAYLOAD_SIZE:
            g_value_set_uint(value, self->payload_size);
            break;
        case SRC_PROP_HEADER_SIZE:
            g_value_set_uint(value, self->header_size);
            break;
        case SRC_PROP_NUM_PACKETS:
            g_value_set_uint(value, self->num_packets);
            break;
        case SRC_PROP_URI:
            g_value_set_string(value, self->uri);
            break;
        case SRC_PROP_LOCAL_IFACE_IP:
            g_value_set_string(value, self->local_iface_ip);
            break;
        case SRC_PROP_CAPS:
            gst_value_set_caps(value, self->caps);
            break;
        case SRC_PROP_BUFFER_SIZE:
            g_value_set_int(value, self->buffer_size);
            break;
        case SRC_PROP_REUSE:
            g_value_set_boolean(value, self->reuse);
            break;
        case SRC_PROP_TIMEOUT:
            g_value_set_uint64(value, self->timeout);
            break;
        case SRC_PROP_ADDRESS:
            g_value_set_string(value, self->address);
            break;
        case SRC_PROP_USED_SOCKET: {
            GSocket *sock = NULL;
            if (self->inner && have_prop(self->inner, "used-socket"))
                g_object_get(self->inner, "used-socket", &sock, NULL);
            g_value_take_object(value, sock);
            break;
        }
        case SRC_PROP_MULTICAST_IFACE:
            g_value_set_string(value, self->multicast_iface);
            break;
        case SRC_PROP_AUTO_MULTICAST:
            g_value_set_boolean(value, self->auto_multicast);
            break;
        case SRC_PROP_LOOP:
            g_value_set_boolean(value, self->loop);
            break;
        case SRC_PROP_SOURCE_ADDRESS:
            g_value_set_string(value, self->source_address);
            break;
        case SRC_PROP_PAYLOAD_MULTIPLE:
            g_value_set_uint(value, self->payload_multiple);
            break;
        case SRC_PROP_GPU_ID:
            g_value_set_int(value, self->gpu_id);
            break;
        case SRC_PROP_USE_RTP_TIMESTAMP:
            g_value_set_boolean(value, self->use_rtp_timestamp);
            break;
        case SRC_PROP_ADJUST_LEAP_SECONDS:
            g_value_set_boolean(value, self->adjust_leap_seconds);
            break;
        case SRC_PROP_PTP_SRC:
            g_value_set_string(value, self->ptp_src);
            break;
        case SRC_PROP_ST2022_7_STREAMS:
            g_value_set_string(value, self->st2022_7_streams);
            break;
        case SRC_PROP_LATENCY_OFFSET:
            g_value_set_uint64(value, self->latency_offset);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nv_dsudpsrc_finalize(GObject *obj)
{
    GstNvDsUdpSrcWrap *self = GST_NV_DSUDPSRC(obj);
    g_free(self->address);
    g_free(self->uri);
    g_free(self->local_iface_ip);
    g_free(self->multicast_iface);
    g_free(self->source_address);
    g_free(self->ptp_src);
    g_free(self->st2022_7_streams);
    if (self->caps)
        gst_caps_unref(self->caps);
    G_OBJECT_CLASS(gst_nv_dsudpsrc_parent_class)->finalize(obj);
}

static void gst_nv_dsudpsrc_class_init(GstNvDsUdpSrcWrapClass *klass)
{
    GObjectClass *go = G_OBJECT_CLASS(klass);
    GstElementClass *el = GST_ELEMENT_CLASS(klass);

    go->set_property = gst_nv_dsudpsrc_set_property;
    go->get_property = gst_nv_dsudpsrc_get_property;
    go->finalize = gst_nv_dsudpsrc_finalize;
    el->change_state = GST_DEBUG_FUNCPTR(gst_nv_dsudpsrc_change_state);

    gst_element_class_set_static_metadata(el, "NvDsUdpSrc", "Source/Network",
                                          "DeepStream-compatible UDP source (udpsrc wrap, "
                                          "Rivermax no-op)",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(el, &src_pad_template);

    g_object_class_install_property(
        go, SRC_PROP_PORT,
        g_param_spec_int("port", "Port", "The port to receive the packets from, 0=allocate", 0,
                         G_MAXUINT16, UDP_DEFAULT_PORT,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SRC_PROP_PAYLOAD_SIZE,
                                    g_param_spec_uint("payload-size", "Payload size",
                                                      "Size of payload in RTP / UDP packet", 0,
                                                      G_MAXUINT16, DEFAULT_PAYLOAD_SIZE_SRC,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_HEADER_SIZE,
        g_param_spec_uint("header-size", "Header size", "Size of RTP header", 0, G_MAXUINT16,
                          DEFAULT_HEADER_SIZE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_NUM_PACKETS,
        g_param_spec_uint("num-packets", "Number of packets",
                          "Number of packets for which memory to allocate", 0, G_MAXINT,
                          DEFAULT_NUM_PACKETS, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_LOCAL_IFACE_IP,
        g_param_spec_string("local-iface-ip", "Local interface IP address",
                            "IP address associated with network interface", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SRC_PROP_CAPS,
                                    g_param_spec_boxed("caps", "Caps", "The caps of the source pad",
                                                       GST_TYPE_CAPS,
                                                       G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_URI,
        g_param_spec_string("uri", "URI", "URI in the form of udp://multicast_group:port",
                            UDP_DEFAULT_URI, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SRC_PROP_USED_SOCKET,
                                    g_param_spec_object("used-socket", "Socket Handle",
                                                        "Socket currently in use for UDP reception",
                                                        G_TYPE_SOCKET,
                                                        G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_REUSE,
        g_param_spec_boolean("reuse", "Reuse", "Enable reuse of the port", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_BUFFER_SIZE,
        g_param_spec_int("buffer-size", "Buffer Size",
                         "Size of the kernel receive buffer in bytes, 0=default", 0, G_MAXINT, 0,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_TIMEOUT,
        g_param_spec_uint64("timeout", "Timeout", "Post a message after timeout nanoseconds", 0,
                            G_MAXUINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_MULTICAST_IFACE,
        g_param_spec_string("multicast-iface", "Multicast Interface",
                            "The network interface on which to join the multicast group", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_AUTO_MULTICAST,
        g_param_spec_boolean("auto-multicast", "Auto Multicast",
                             "Automatically join/leave multicast groups", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_LOOP,
        g_param_spec_boolean("loop", "Multicast Loopback", "Multicast loop parameter", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_ADDRESS,
        g_param_spec_string("address", "Address", "Address to receive packets for",
                            UDP_DEFAULT_ADDRESS, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_SOURCE_ADDRESS,
        g_param_spec_string("source-address", "Source Address",
                            "Unicast address to receive the data only from that sender", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_PAYLOAD_MULTIPLE,
        g_param_spec_uint("payload-multiple", "Payload Multiple",
                          "Output buffer to be multiple of these number of packets", 0, G_MAXUINT16,
                          DEFAULT_PAYLOAD_MULTIPLE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_GPU_ID,
        g_param_spec_int("gpu-id", "GPU Device id", "GPU device id to allocate the buffer", -1,
                         G_MAXINT16, GPU_ID_INVALID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_USE_RTP_TIMESTAMP,
        g_param_spec_boolean("use-rtp-timestamp", "Use RTP timestamp",
                             "Parse RTP timestamp from rtp-header", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_ADJUST_LEAP_SECONDS,
        g_param_spec_boolean("adjust-leap-seconds", "Adjust leap seconds",
                             "Adjust RTP timestamp for leap seconds", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_PTP_SRC,
        g_param_spec_string("ptp-src", "PTP source", "IP Address of PTP source", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_ST2022_7_STREAMS,
        g_param_spec_string("st2022-7-streams", "ST2022-7 streams",
                            "Comma-separated list of IP:port pairs for ST2022-7", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SRC_PROP_LATENCY_OFFSET,
        g_param_spec_uint64("latency-offset", "Latency Offset (ns)",
                            "Offset in nanoseconds to add to buffer PTS/DTS", 0, G_MAXUINT64, 0,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_dsudpsrc_init(GstNvDsUdpSrcWrap *self)
{
    GstPadTemplate *tmpl = gst_static_pad_template_get(&src_pad_template);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", tmpl);
    gst_object_unref(tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    gst_bin_set_suppressed_flags(GST_BIN(self), GST_ELEMENT_FLAG_SOURCE | GST_ELEMENT_FLAG_SINK);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SOURCE);
    self->port = UDP_DEFAULT_PORT;
    self->address = g_strdup(UDP_DEFAULT_ADDRESS);
    self->uri = g_strdup(UDP_DEFAULT_URI);
    self->payload_size = DEFAULT_PAYLOAD_SIZE_SRC;
    self->header_size = DEFAULT_HEADER_SIZE;
    self->num_packets = DEFAULT_NUM_PACKETS;
    self->local_iface_ip = g_strdup(g_getenv("LOCAL_IFACE_IP"));
    self->reuse = TRUE;
    self->auto_multicast = TRUE;
    self->loop = TRUE;
    self->payload_multiple = DEFAULT_PAYLOAD_MULTIPLE;
    self->gpu_id = GPU_ID_INVALID;
}

/* ---- nvdsudpsink ---- */

typedef struct _GstNvDsUdpSinkWrap {
    GstBin parent;
    GstPad *ghost_sink;
    GstElement *inner;
    gboolean built;

    gboolean auto_multicast;
    gboolean close_socket;
    gboolean loop;
    GSocket *socket;
    gchar *host;
    gint port;
    gchar *local_iface_ip;
    guint payload_size;
    guint packets_per_chunk;
    guint packets_per_line;
    guint chunk_size;
    gchar *sdp_file;
    gint internal_thread_core;
    gchar *ptp_src;
    gchar *render_thread_core;
    gboolean pass_rtp_timestamp;
    guint64 rtp_timestamp_offset;
    gint gpu_id;
    gboolean sync;
    gboolean qos;
    gboolean async;
    guint noop_logged;
} GstNvDsUdpSinkWrap;

typedef struct _GstNvDsUdpSinkWrapClass {
    GstBinClass parent_class;
} GstNvDsUdpSinkWrapClass;

enum {
    SINK_PROP_0,
    SINK_PROP_AUTO_MULTICAST,
    SINK_PROP_SOCKET,
    SINK_PROP_CLOSE_SOCKET,
    SINK_PROP_LOCAL_IFACE_IP,
    SINK_PROP_HOST,
    SINK_PROP_PORT,
    SINK_PROP_PAYLOAD_SIZE,
    SINK_PROP_PACKETS_PER_CHUNK,
    SINK_PROP_PACKETS_PER_LINE,
    SINK_PROP_CHUNK_SIZE,
    SINK_PROP_LOOP,
    SINK_PROP_SDP_FILE,
    SINK_PROP_INTERNAL_THREAD_CORE,
    SINK_PROP_PTP_SRC,
    SINK_PROP_RENDER_THREAD_CORE,
    SINK_PROP_PASS_RTP_TIMESTAMP,
    SINK_PROP_RTP_TIMESTAMP_OFFSET,
    SINK_PROP_GPU_ID,
    SINK_PROP_SYNC,
    SINK_PROP_QOS,
    SINK_PROP_ASYNC
};

#define GST_TYPE_NV_DSUDPSINK (gst_nv_dsudpsink_get_type())
#define GST_NV_DSUDPSINK(o)                                                                        \
    (G_TYPE_CHECK_INSTANCE_CAST((o), GST_TYPE_NV_DSUDPSINK, GstNvDsUdpSinkWrap))

G_DEFINE_TYPE(GstNvDsUdpSinkWrap, gst_nv_dsudpsink, GST_TYPE_BIN);

static GstStaticPadTemplate sink_pad_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nv_dsudpsink_apply(GstNvDsUdpSinkWrap *self)
{
    GstElement *in = self->inner;
    apply_if(in, "host", self->host, NULL);
    apply_if(in, "port", self->port, NULL);
    apply_if(in, "auto-multicast", self->auto_multicast, NULL);
    apply_if(in, "loop", self->loop, NULL);
    apply_if(in, "close-socket", self->close_socket, NULL);
    if (self->socket)
        apply_if(in, "socket", self->socket, NULL);
    apply_if(in, "sync", self->sync, NULL);
    apply_if(in, "qos", self->qos, NULL);
    apply_if(in, "async", self->async, NULL);
}

static void gst_nv_dsudpsink_teardown(GstNvDsUdpSinkWrap *self)
{
    if (self->ghost_sink && GST_IS_GHOST_PAD(self->ghost_sink))
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    drop_child(GST_BIN(self), &self->inner);
    self->built = FALSE;
}

static gboolean gst_nv_dsudpsink_build(GstNvDsUdpSinkWrap *self)
{
    if (self->built)
        return TRUE;
    if (have_factory("udpsink"))
        self->inner = gst_element_factory_make("udpsink", "udpsink");
    else
        self->inner = gst_nv_dsudp_gio_sink_new();
    if (!self->inner)
        return FALSE;
    gst_nv_dsudpsink_apply(self);
    if (!gst_bin_add(GST_BIN(self), self->inner)) {
        gst_object_unref(self->inner);
        self->inner = NULL;
        return FALSE;
    }
    if (!ghost_to(GST_GHOST_PAD(self->ghost_sink), self->inner, "sink")) {
        gst_nv_dsudpsink_teardown(self);
        return FALSE;
    }
    self->built = TRUE;
    return TRUE;
}

static GstStateChangeReturn gst_nv_dsudpsink_change_state(GstElement *element,
                                                          GstStateChange transition)
{
    GstNvDsUdpSinkWrap *self = GST_NV_DSUDPSINK(element);
    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        if (!gst_nv_dsudpsink_build(self))
            return GST_STATE_CHANGE_FAILURE;
    }
    GstStateChangeReturn ret =
        GST_ELEMENT_CLASS(gst_nv_dsudpsink_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_dsudpsink_teardown(self);
    return ret;
}

static void gst_nv_dsudpsink_set_property(GObject *obj, guint id, const GValue *value,
                                          GParamSpec *pspec)
{
    GstNvDsUdpSinkWrap *self = GST_NV_DSUDPSINK(obj);
    switch (id) {
        case SINK_PROP_AUTO_MULTICAST:
            self->auto_multicast = g_value_get_boolean(value);
            apply_if(self->inner, "auto-multicast", self->auto_multicast, NULL);
            break;
        case SINK_PROP_SOCKET:
            /* Kept on the wrap: a socket set in NULL (before the inner sink
             * exists) must still be the one used once the sink starts. */
            g_clear_object(&self->socket);
            self->socket = g_value_dup_object(value);
            apply_if(self->inner, "socket", self->socket, NULL);
            break;
        case SINK_PROP_CLOSE_SOCKET:
            self->close_socket = g_value_get_boolean(value);
            apply_if(self->inner, "close-socket", self->close_socket, NULL);
            break;
        case SINK_PROP_LOCAL_IFACE_IP:
            g_free(self->local_iface_ip);
            self->local_iface_ip = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 0, obj, "local-iface-ip");
            break;
        case SINK_PROP_HOST:
            g_free(self->host);
            self->host = g_value_dup_string(value);
            apply_if(self->inner, "host", self->host, NULL);
            break;
        case SINK_PROP_PORT:
            self->port = g_value_get_int(value);
            apply_if(self->inner, "port", self->port, NULL);
            break;
        case SINK_PROP_PAYLOAD_SIZE:
            self->payload_size = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 1, obj, "payload-size");
            break;
        case SINK_PROP_PACKETS_PER_CHUNK:
            self->packets_per_chunk = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 2, obj, "packets-per-chunk");
            break;
        case SINK_PROP_PACKETS_PER_LINE:
            self->packets_per_line = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 3, obj, "packets-per-line");
            break;
        case SINK_PROP_CHUNK_SIZE:
            self->chunk_size = g_value_get_uint(value);
            log_noop_once(&self->noop_logged, 4, obj, "chunk-size");
            break;
        case SINK_PROP_LOOP:
            self->loop = g_value_get_boolean(value);
            apply_if(self->inner, "loop", self->loop, NULL);
            break;
        case SINK_PROP_SDP_FILE:
            g_free(self->sdp_file);
            self->sdp_file = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 5, obj, "sdp-file");
            break;
        case SINK_PROP_INTERNAL_THREAD_CORE:
            self->internal_thread_core = g_value_get_int(value);
            log_noop_once(&self->noop_logged, 6, obj, "internal-thread-core");
            break;
        case SINK_PROP_PTP_SRC:
            g_free(self->ptp_src);
            self->ptp_src = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 7, obj, "ptp-src");
            break;
        case SINK_PROP_RENDER_THREAD_CORE:
            g_free(self->render_thread_core);
            self->render_thread_core = g_value_dup_string(value);
            log_noop_once(&self->noop_logged, 8, obj, "render-thread-core");
            break;
        case SINK_PROP_PASS_RTP_TIMESTAMP:
            self->pass_rtp_timestamp = g_value_get_boolean(value);
            log_noop_once(&self->noop_logged, 9, obj, "pass-rtp-timestamp");
            break;
        case SINK_PROP_RTP_TIMESTAMP_OFFSET:
            self->rtp_timestamp_offset = g_value_get_uint64(value);
            log_noop_once(&self->noop_logged, 10, obj, "rtp-timestamp-offset");
            break;
        case SINK_PROP_GPU_ID:
            self->gpu_id = g_value_get_int(value);
            log_noop_once(&self->noop_logged, 11, obj, "gpu-id");
            break;
        case SINK_PROP_SYNC:
            self->sync = g_value_get_boolean(value);
            apply_if(self->inner, "sync", self->sync, NULL);
            break;
        case SINK_PROP_QOS:
            self->qos = g_value_get_boolean(value);
            apply_if(self->inner, "qos", self->qos, NULL);
            break;
        case SINK_PROP_ASYNC:
            self->async = g_value_get_boolean(value);
            apply_if(self->inner, "async", self->async, NULL);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nv_dsudpsink_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec)
{
    GstNvDsUdpSinkWrap *self = GST_NV_DSUDPSINK(obj);
    switch (id) {
        case SINK_PROP_AUTO_MULTICAST:
            g_value_set_boolean(value, self->auto_multicast);
            break;
        case SINK_PROP_SOCKET:
            g_value_set_object(value, self->socket);
            break;
        case SINK_PROP_CLOSE_SOCKET:
            g_value_set_boolean(value, self->close_socket);
            break;
        case SINK_PROP_LOCAL_IFACE_IP:
            g_value_set_string(value, self->local_iface_ip);
            break;
        case SINK_PROP_HOST:
            g_value_set_string(value, self->host);
            break;
        case SINK_PROP_PORT:
            g_value_set_int(value, self->port);
            break;
        case SINK_PROP_PAYLOAD_SIZE:
            g_value_set_uint(value, self->payload_size);
            break;
        case SINK_PROP_PACKETS_PER_CHUNK:
            g_value_set_uint(value, self->packets_per_chunk);
            break;
        case SINK_PROP_PACKETS_PER_LINE:
            g_value_set_uint(value, self->packets_per_line);
            break;
        case SINK_PROP_CHUNK_SIZE:
            g_value_set_uint(value, self->chunk_size);
            break;
        case SINK_PROP_LOOP:
            g_value_set_boolean(value, self->loop);
            break;
        case SINK_PROP_SDP_FILE:
            g_value_set_string(value, self->sdp_file);
            break;
        case SINK_PROP_INTERNAL_THREAD_CORE:
            g_value_set_int(value, self->internal_thread_core);
            break;
        case SINK_PROP_PTP_SRC:
            g_value_set_string(value, self->ptp_src);
            break;
        case SINK_PROP_RENDER_THREAD_CORE:
            g_value_set_string(value, self->render_thread_core);
            break;
        case SINK_PROP_PASS_RTP_TIMESTAMP:
            g_value_set_boolean(value, self->pass_rtp_timestamp);
            break;
        case SINK_PROP_RTP_TIMESTAMP_OFFSET:
            g_value_set_uint64(value, self->rtp_timestamp_offset);
            break;
        case SINK_PROP_GPU_ID:
            g_value_set_int(value, self->gpu_id);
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
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nv_dsudpsink_finalize(GObject *obj)
{
    GstNvDsUdpSinkWrap *self = GST_NV_DSUDPSINK(obj);
    g_clear_object(&self->socket);
    g_free(self->host);
    g_free(self->local_iface_ip);
    g_free(self->sdp_file);
    g_free(self->ptp_src);
    g_free(self->render_thread_core);
    G_OBJECT_CLASS(gst_nv_dsudpsink_parent_class)->finalize(obj);
}

static void gst_nv_dsudpsink_class_init(GstNvDsUdpSinkWrapClass *klass)
{
    GObjectClass *go = G_OBJECT_CLASS(klass);
    GstElementClass *el = GST_ELEMENT_CLASS(klass);

    go->set_property = gst_nv_dsudpsink_set_property;
    go->get_property = gst_nv_dsudpsink_get_property;
    go->finalize = gst_nv_dsudpsink_finalize;
    el->change_state = GST_DEBUG_FUNCPTR(gst_nv_dsudpsink_change_state);

    gst_element_class_set_static_metadata(el, "NvDsUdpSink", "Sink/Network",
                                          "DeepStream-compatible UDP sink (udpsink wrap, "
                                          "Rivermax no-op)",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(el, &sink_pad_template);

    g_object_class_install_property(
        go, SINK_PROP_AUTO_MULTICAST,
        g_param_spec_boolean("auto-multicast", "Automatically join/leave multicast groups",
                             "Automatically join/leave the multicast groups", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_SOCKET,
        g_param_spec_object("socket", "Socket Handle", "Socket to use for UDP sending",
                            G_TYPE_SOCKET, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_CLOSE_SOCKET,
        g_param_spec_boolean("close-socket", "Close socket",
                             "Close socket if passed as property on state change", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_LOCAL_IFACE_IP,
        g_param_spec_string("local-iface-ip", "Local interface IP address",
                            "IP Address associated with network interface", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_HOST,
        g_param_spec_string("host", "host", "The host/IP/Multicast group to send the packets to",
                            UDP_DEFAULT_HOST, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_PORT,
        g_param_spec_int("port", "port", "The port to send the packets to", 0, 65535,
                         UDP_DEFAULT_PORT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SINK_PROP_PAYLOAD_SIZE,
                                    g_param_spec_uint("payload-size", "Payload Size",
                                                      "Size of payload in RTP / UDP packet", 0,
                                                      G_MAXUINT16, DEFAULT_PAYLOAD_SIZE_SINK,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SINK_PROP_PACKETS_PER_CHUNK,
                                    g_param_spec_uint("packets-per-chunk", "Packets per chunk",
                                                      "Number of packets per chunk", 1, G_MAXUINT16,
                                                      DEFAULT_PACKETS,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SINK_PROP_PACKETS_PER_LINE,
                                    g_param_spec_uint("packets-per-line", "Packets per line",
                                                      "Number of packets per line", 1, G_MAXUINT16,
                                                      DEFAULT_PACKETS_PER_LINE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(go, SINK_PROP_CHUNK_SIZE,
                                    g_param_spec_uint("chunk-size", "Chunk Size",
                                                      "Number of memory chunks to allocate", 1,
                                                      G_MAXUINT16, DEFAULT_CHUNK_SIZE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_LOOP,
        g_param_spec_boolean("loop", "Multicast Loopback", "Multicast loop parameter", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_SDP_FILE,
        g_param_spec_string("sdp-file", "SDP File", "SDP file to parse the connection details",
                            NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_INTERNAL_THREAD_CORE,
        g_param_spec_int("internal-thread-core", "Internal thread core",
                         "CPU core to run Rivermax internal thread, (-1 = disabled)", -1, 1023, -1,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_PTP_SRC,
        g_param_spec_string("ptp-src", "PTP source", "IP Address of PTP source", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_RENDER_THREAD_CORE,
        g_param_spec_string("render-thread-core", "Render thread cores",
                            "Comma seperated list of CPU cores for rendering thread", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_PASS_RTP_TIMESTAMP,
        g_param_spec_boolean("pass-rtp-timestamp", "Pass RTP Timestamp",
                             "When enabled, use RTP timestamp from upstream metadata", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_RTP_TIMESTAMP_OFFSET,
        g_param_spec_uint64("rtp-timestamp-offset", "RTP Timestamp Offset (ns)",
                            "Offset in nanoseconds to add to RTP timestamp", 0, G_MAXUINT64, 0,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_GPU_ID,
        g_param_spec_int("gpu-id", "GPU ID", "GPU ID to use for GPUDirect (-1 = disabled)", -1,
                         G_MAXINT, GPU_ID_INVALID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_SYNC,
        g_param_spec_boolean("sync", "sync", "Sync on the clock", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_QOS,
        g_param_spec_boolean("qos", "qos", "Generate Quality-of-Service events", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, SINK_PROP_ASYNC,
        g_param_spec_boolean("async", "async", "Go asynchronously to PAUSED", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_dsudpsink_init(GstNvDsUdpSinkWrap *self)
{
    GstPadTemplate *tmpl = gst_static_pad_template_get(&sink_pad_template);
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", tmpl);
    gst_object_unref(tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_bin_set_suppressed_flags(GST_BIN(self), GST_ELEMENT_FLAG_SOURCE | GST_ELEMENT_FLAG_SINK);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SINK);
    self->host = g_strdup(UDP_DEFAULT_HOST);
    self->port = UDP_DEFAULT_PORT;
    self->local_iface_ip = g_strdup(g_getenv("LOCAL_IFACE_IP"));
    self->close_socket = TRUE;
    self->loop = TRUE;
    self->payload_size = DEFAULT_PAYLOAD_SIZE_SINK;
    self->packets_per_chunk = DEFAULT_PACKETS;
    self->packets_per_line = DEFAULT_PACKETS_PER_LINE;
    self->chunk_size = DEFAULT_CHUNK_SIZE;
    self->internal_thread_core = -1;
    self->gpu_id = GPU_ID_INVALID;
    self->sync = TRUE;
    self->async = TRUE;
}

gboolean gst_nv_dsudp_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nv_dsudp_debug, "nvdsudp", 0, "nvdsudpsrc/nvdsudpsink");
    if (!gst_element_register(plugin, "nvdsudpsrc", GST_RANK_PRIMARY, GST_TYPE_NV_DSUDPSRC))
        return FALSE;
    return gst_element_register(plugin, "nvdsudpsink", GST_RANK_PRIMARY, GST_TYPE_NV_DSUDPSINK);
}
