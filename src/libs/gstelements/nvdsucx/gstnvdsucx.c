/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsucx — clean-room wrap of OSS libucx (pkg-config ucx) with DS 9.1
 * names. Factories: nvdsucx (serversink alias), nvdsucxserversink,
 * nvdsucxclientsink, nvdsucxserversrc, nvdsucxclientsrc.
 * Without UCX the factories still exist; I/O falls back to host TCP
 * (documented; InfiniBand is not required). Live tests SKIP without UCX.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsucx.h"
#include "ucx_io.h"

#include <gst/base/gstbasesink.h>
#include <gst/base/gstpushsrc.h>
#include <string.h>

#define GST_CAT_DEFAULT gst_nvdsucx_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvdsucx_debug);

#define DEFAULT_ADDR "127.0.0.1"
#define DEFAULT_PORT 7174
#define DEFAULT_BUF_TYPE 0
#define DEFAULT_GPU_ID 0
#define DEFAULT_RAW_BUF_SIZE 8192
#define DEFAULT_NVBUF_MEMORY_TYPE 3
#define DEFAULT_NUM_NVBUF 4
#define DEFAULT_NVBUF_BATCH 1
#define DEFAULT_NUM_CONNS 1
#define EOS_LEN 0xFFFFFFFFu

enum {
    PROP_0,
    PROP_ADDR,
    PROP_PORT,
    PROP_BUF_TYPE,
    PROP_GPU_ID,
    PROP_RAW_BUF_SIZE,
    PROP_NVBUF_MEMORY_TYPE,
    PROP_NUM_NVBUF,
    PROP_NVBUF_BATCH_SIZE,
    PROP_NUM_CONNS
};

static GType buf_type_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "video", "nvdsucx-buf-video"},
                                        {1, "audio", "nvdsucx-buf-audio"},
                                        {2, "raw-audio", "nvdsucx-buf-raw-audio"},
                                        {4, "text", "nvdsucx-buf-text"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvDsUcxBufType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType nvbuf_memory_type_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "Default memory", "nvbuf-mem-default"},
                                        {1, "cuda-pinned", "nvbuf-mem-cuda-pinned"},
                                        {2, "cuda-device", "nvbuf-mem-cuda-device"},
                                        {3, "cuda-unified", "nvbuf-mem-cuda-unified"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvDsUcxBufMemoryType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

typedef struct {
    gchar *addr;
    guint port;
    gint buf_type;
    guint gpu_id;
    guint raw_buf_size;
    gint nvbuf_memory_type;
    guint num_nvbuf;
    guint nvbuf_batch_size;
    guint num_conns;
    NvDsUcxIO *io;
    gboolean hdr;
} NvDsUcxProps;

static void props_init(NvDsUcxProps *p)
{
    memset(p, 0, sizeof(*p));
    p->addr = g_strdup(DEFAULT_ADDR);
    p->port = DEFAULT_PORT;
    p->buf_type = DEFAULT_BUF_TYPE;
    p->gpu_id = DEFAULT_GPU_ID;
    p->raw_buf_size = DEFAULT_RAW_BUF_SIZE;
    p->nvbuf_memory_type = DEFAULT_NVBUF_MEMORY_TYPE;
    p->num_nvbuf = DEFAULT_NUM_NVBUF;
    p->nvbuf_batch_size = DEFAULT_NVBUF_BATCH;
    p->num_conns = DEFAULT_NUM_CONNS;
}

static void props_clear(NvDsUcxProps *p)
{
    nvds_ucx_io_close(p->io);
    p->io = NULL;
    g_free(p->addr);
    p->addr = NULL;
}

static void props_set(NvDsUcxProps *p, guint prop_id, const GValue *value)
{
    switch (prop_id) {
        case PROP_ADDR:
            g_free(p->addr);
            p->addr = g_value_dup_string(value);
            if (!p->addr)
                p->addr = g_strdup(DEFAULT_ADDR);
            break;
        case PROP_PORT:
            p->port = g_value_get_uint(value);
            break;
        case PROP_BUF_TYPE:
            p->buf_type = g_value_get_enum(value);
            break;
        case PROP_GPU_ID:
            p->gpu_id = g_value_get_uint(value);
            break;
        case PROP_RAW_BUF_SIZE:
            p->raw_buf_size = g_value_get_uint(value);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            p->nvbuf_memory_type = g_value_get_enum(value);
            break;
        case PROP_NUM_NVBUF:
            p->num_nvbuf = g_value_get_uint(value);
            break;
        case PROP_NVBUF_BATCH_SIZE:
            p->nvbuf_batch_size = g_value_get_uint(value);
            if (p->nvbuf_batch_size < 1)
                p->nvbuf_batch_size = 1;
            break;
        case PROP_NUM_CONNS:
            p->num_conns = g_value_get_uint(value);
            if (p->num_conns < 1)
                p->num_conns = 1;
            break;
        default:
            break;
    }
}

static void props_get(NvDsUcxProps *p, guint prop_id, GValue *value)
{
    switch (prop_id) {
        case PROP_ADDR:
            g_value_set_string(value, p->addr);
            break;
        case PROP_PORT:
            g_value_set_uint(value, p->port);
            break;
        case PROP_BUF_TYPE:
            g_value_set_enum(value, p->buf_type);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, p->gpu_id);
            break;
        case PROP_RAW_BUF_SIZE:
            g_value_set_uint(value, p->raw_buf_size);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            g_value_set_enum(value, p->nvbuf_memory_type);
            break;
        case PROP_NUM_NVBUF:
            g_value_set_uint(value, p->num_nvbuf);
            break;
        case PROP_NVBUF_BATCH_SIZE:
            g_value_set_uint(value, p->nvbuf_batch_size);
            break;
        case PROP_NUM_CONNS:
            g_value_set_uint(value, p->num_conns);
            break;
        default:
            break;
    }
}

static void install_props(GObjectClass *klass, gboolean num_conns)
{
    g_object_class_install_property(
        klass, PROP_ADDR,
        g_param_spec_string("addr", "addr", "IP address", DEFAULT_ADDR,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(klass, PROP_PORT,
                                    g_param_spec_uint("port", "port", "TCP/UCX port", 0, 65535,
                                                      DEFAULT_PORT,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(klass, PROP_BUF_TYPE,
                                    g_param_spec_enum("buf-type", "buf-type",
                                                      "Type of data handled by UCX",
                                                      buf_type_get_type(), DEFAULT_BUF_TYPE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(klass, PROP_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU ID to use", 0,
                                                      G_MAXUINT, DEFAULT_GPU_ID,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        klass, PROP_RAW_BUF_SIZE,
        g_param_spec_uint("raw-buf-size", "raw-buf-size", "Size of raw buffer to allocate", 0, 8192,
                          DEFAULT_RAW_BUF_SIZE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        klass, PROP_NVBUF_MEMORY_TYPE,
        g_param_spec_enum("nvbuf-memory-type", "nvbuf-memory-type",
                          "Type of NvBufSurface Memory to allocate for output buffers",
                          nvbuf_memory_type_get_type(), DEFAULT_NVBUF_MEMORY_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        klass, PROP_NUM_NVBUF,
        g_param_spec_uint("num-nvbuf", "num-nvbuf", "The number of Nv Buffers to allocate", 0, 10,
                          DEFAULT_NUM_NVBUF, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(klass, PROP_NVBUF_BATCH_SIZE,
                                    g_param_spec_uint("nvbuf-batch-size", "nvbuf-batch-size",
                                                      "The maximal batch size of a Nv Buffer", 1,
                                                      G_MAXINT, DEFAULT_NVBUF_BATCH,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    if (num_conns)
        g_object_class_install_property(
            klass, PROP_NUM_CONNS,
            g_param_spec_uint("num-conns", "num-conns",
                              "The number of client connections to expect", 1, 4, DEFAULT_NUM_CONNS,
                              G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static gboolean send_u32(NvDsUcxIO *io, guint32 v)
{
    guint32 be = GUINT32_TO_BE(v);
    return nvds_ucx_io_send(io, &be, 4, NULL);
}

static gboolean send_u64(NvDsUcxIO *io, guint64 v)
{
    guint64 be = GUINT64_TO_BE(v);
    return nvds_ucx_io_send(io, &be, 8, NULL);
}

static gboolean recv_u32(NvDsUcxIO *io, guint32 *v)
{
    guint32 be;
    if (!nvds_ucx_io_recv(io, &be, 4, NULL))
        return FALSE;
    *v = GUINT32_FROM_BE(be);
    return TRUE;
}

static gboolean recv_u64(NvDsUcxIO *io, guint64 *v)
{
    guint64 be;
    if (!nvds_ucx_io_recv(io, &be, 8, NULL))
        return FALSE;
    *v = GUINT64_FROM_BE(be);
    return TRUE;
}

static void mark_backend(GObject *obj, NvDsUcxIO *io)
{
    g_object_set_data_full(obj, "nvdsucx-backend", g_strdup(nvds_ucx_io_backend(io)), g_free);
}

gboolean gst_nvdsucx_have_ucx(void)
{
    return nvds_ucx_have_ucx();
}

const char *gst_nvdsucx_io_backend_name(GstElement *e)
{
    const char *s;
    if (!e)
        return "none";
    s = g_object_get_data(G_OBJECT(e), "nvdsucx-backend");
    return s ? s : "none";
}

/* ---- sinks ---- */

typedef struct {
    GstBaseSink parent;
    gboolean is_server;
    NvDsUcxProps p;
} GstNvDsUcxSink;

typedef struct {
    GstBaseSinkClass parent_class;
} GstNvDsUcxSinkClass;

typedef GstNvDsUcxSink GstNvDsUcxServerSink;
typedef GstNvDsUcxSinkClass GstNvDsUcxServerSinkClass;
typedef GstNvDsUcxSink GstNvDsUcxClientSink;
typedef GstNvDsUcxSinkClass GstNvDsUcxClientSinkClass;

#define GST_TYPE_NVDSUCX_SERVER_SINK (gst_nvdsucx_server_sink_get_type())
#define GST_TYPE_NVDSUCX_CLIENT_SINK (gst_nvdsucx_client_sink_get_type())
G_DEFINE_TYPE(GstNvDsUcxServerSink, gst_nvdsucx_server_sink, GST_TYPE_BASE_SINK);
G_DEFINE_TYPE(GstNvDsUcxClientSink, gst_nvdsucx_client_sink, GST_TYPE_BASE_SINK);

static GstStaticPadTemplate sink_pad =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void sink_set_property(GObject *obj, guint id, const GValue *v, GParamSpec *pspec)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)obj;
    if (id >= PROP_ADDR && id <= PROP_NUM_CONNS)
        props_set(&self->p, id, v);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
}

static void sink_get_property(GObject *obj, guint id, GValue *v, GParamSpec *pspec)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)obj;
    if (id >= PROP_ADDR && id <= PROP_NUM_CONNS)
        props_get(&self->p, id, v);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
}

static void sink_finalize(GObject *obj)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)obj;
    props_clear(&self->p);
    G_OBJECT_CLASS(gst_nvdsucx_server_sink_parent_class)->finalize(obj);
}

static gboolean sink_start(GstBaseSink *sink)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)sink;
    GError *err = NULL;
    self->p.hdr = FALSE;
    if (self->p.io) {
        nvds_ucx_io_close(self->p.io);
        self->p.io = NULL;
    }
    if (self->is_server)
        self->p.io = nvds_ucx_io_listen(self->p.addr, self->p.port, self->p.num_conns, &err);
    else
        self->p.io = nvds_ucx_io_connect(self->p.addr, self->p.port, &err);
    if (!self->p.io) {
        GST_ERROR_OBJECT(self, "ucx io: %s", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    mark_backend(G_OBJECT(self), self->p.io);
    return TRUE;
}

static gboolean sink_stop(GstBaseSink *sink)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)sink;
    if (self->p.io) {
        nvds_ucx_io_close(self->p.io);
        self->p.io = NULL;
    }
    return TRUE;
}

static gboolean sink_send_caps(GstNvDsUcxSink *self)
{
    GstPad *pad = GST_BASE_SINK_PAD(self);
    GstCaps *caps = pad ? gst_pad_get_current_caps(pad) : NULL;
    gchar *s;
    guint32 len;
    gboolean ok;
    if (!caps)
        caps = gst_caps_new_any();
    s = gst_caps_to_string(caps);
    gst_caps_unref(caps);
    len = (guint32)strlen(s);
    ok = send_u32(self->p.io, len) && nvds_ucx_io_send(self->p.io, s, len, NULL);
    g_free(s);
    return ok;
}

static GstFlowReturn sink_render(GstBaseSink *sink, GstBuffer *buf)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)sink;
    GstMapInfo map = GST_MAP_INFO_INIT;
    gboolean ok;
    if (!self->p.io)
        return GST_FLOW_ERROR;
    if (!self->p.hdr) {
        if (!sink_send_caps(self))
            return GST_FLOW_ERROR;
        self->p.hdr = TRUE;
    }
    if (!gst_buffer_map(buf, &map, GST_MAP_READ))
        return GST_FLOW_ERROR;
    ok = send_u64(self->p.io, GST_BUFFER_PTS_IS_VALID(buf) ? GST_BUFFER_PTS(buf) : 0) &&
         send_u64(self->p.io, GST_BUFFER_DURATION_IS_VALID(buf) ? GST_BUFFER_DURATION(buf) : 0) &&
         send_u32(self->p.io, (guint32)map.size) &&
         (map.size == 0 || nvds_ucx_io_send(self->p.io, map.data, map.size, NULL));
    gst_buffer_unmap(buf, &map);
    return ok ? GST_FLOW_OK : GST_FLOW_ERROR;
}

static gboolean sink_event(GstBaseSink *sink, GstEvent *event)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)sink;
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS && self->p.io) {
        if (!self->p.hdr)
            (void)sink_send_caps(self);
        (void)send_u64(self->p.io, 0);
        (void)send_u64(self->p.io, 0);
        (void)send_u32(self->p.io, EOS_LEN);
    }
    return GST_BASE_SINK_CLASS(gst_nvdsucx_server_sink_parent_class)->event(sink, event);
}

static void gst_nvdsucx_server_sink_class_init(GstNvDsUcxServerSinkClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseSinkClass *sink_class = GST_BASE_SINK_CLASS(klass);
    gobject_class->set_property = sink_set_property;
    gobject_class->get_property = sink_get_property;
    gobject_class->finalize = sink_finalize;
    install_props(gobject_class, TRUE);
    gst_element_class_set_static_metadata(
        element_class, "NvDsUcxServerSink", "Sink",
        "DeepStream-compatible UCX server sink (OSS UCX / host TCP)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_pad);
    sink_class->start = GST_DEBUG_FUNCPTR(sink_start);
    sink_class->stop = GST_DEBUG_FUNCPTR(sink_stop);
    sink_class->render = GST_DEBUG_FUNCPTR(sink_render);
    sink_class->event = GST_DEBUG_FUNCPTR(sink_event);
}

static void gst_nvdsucx_server_sink_init(GstNvDsUcxServerSink *self)
{
    self->is_server = TRUE;
    props_init(&self->p);
    gst_base_sink_set_sync(GST_BASE_SINK(self), FALSE);
}

static void gst_nvdsucx_client_sink_class_init(GstNvDsUcxClientSinkClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseSinkClass *sink_class = GST_BASE_SINK_CLASS(klass);
    gobject_class->set_property = sink_set_property;
    gobject_class->get_property = sink_get_property;
    gobject_class->finalize = sink_finalize;
    install_props(gobject_class, FALSE);
    gst_element_class_set_static_metadata(
        element_class, "NvDsUcxClientSink", "Sink",
        "DeepStream-compatible UCX client sink (OSS UCX / host TCP)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_pad);
    sink_class->start = GST_DEBUG_FUNCPTR(sink_start);
    sink_class->stop = GST_DEBUG_FUNCPTR(sink_stop);
    sink_class->render = GST_DEBUG_FUNCPTR(sink_render);
    sink_class->event = GST_DEBUG_FUNCPTR(sink_event);
}

static void gst_nvdsucx_client_sink_init(GstNvDsUcxClientSink *self)
{
    self->is_server = FALSE;
    props_init(&self->p);
    gst_base_sink_set_sync(GST_BASE_SINK(self), FALSE);
}

/* ---- sources ---- */

typedef struct {
    GstPushSrc parent;
    gboolean is_server;
    NvDsUcxProps p;
} GstNvDsUcxSrc;

typedef struct {
    GstPushSrcClass parent_class;
} GstNvDsUcxSrcClass;

typedef GstNvDsUcxSrc GstNvDsUcxServerSrc;
typedef GstNvDsUcxSrcClass GstNvDsUcxServerSrcClass;
typedef GstNvDsUcxSrc GstNvDsUcxClientSrc;
typedef GstNvDsUcxSrcClass GstNvDsUcxClientSrcClass;

#define GST_TYPE_NVDSUCX_SERVER_SRC (gst_nvdsucx_server_src_get_type())
#define GST_TYPE_NVDSUCX_CLIENT_SRC (gst_nvdsucx_client_src_get_type())
G_DEFINE_TYPE(GstNvDsUcxServerSrc, gst_nvdsucx_server_src, GST_TYPE_PUSH_SRC);
G_DEFINE_TYPE(GstNvDsUcxClientSrc, gst_nvdsucx_client_src, GST_TYPE_PUSH_SRC);

static GstStaticPadTemplate src_pad =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void src_set_property(GObject *obj, guint id, const GValue *v, GParamSpec *pspec)
{
    GstNvDsUcxSrc *self = (GstNvDsUcxSrc *)obj;
    if (id >= PROP_ADDR && id <= PROP_NUM_CONNS)
        props_set(&self->p, id, v);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
}

static void src_get_property(GObject *obj, guint id, GValue *v, GParamSpec *pspec)
{
    GstNvDsUcxSrc *self = (GstNvDsUcxSrc *)obj;
    if (id >= PROP_ADDR && id <= PROP_NUM_CONNS)
        props_get(&self->p, id, v);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
}

static void src_finalize(GObject *obj)
{
    GstNvDsUcxSrc *self = (GstNvDsUcxSrc *)obj;
    props_clear(&self->p);
    G_OBJECT_CLASS(gst_nvdsucx_client_src_parent_class)->finalize(obj);
}

static gboolean src_start(GstBaseSrc *src)
{
    GstNvDsUcxSrc *self = (GstNvDsUcxSrc *)src;
    GError *err = NULL;
    self->p.hdr = FALSE;
    if (self->p.io) {
        nvds_ucx_io_close(self->p.io);
        self->p.io = NULL;
    }
    if (self->is_server)
        self->p.io = nvds_ucx_io_listen(self->p.addr, self->p.port, 1, &err);
    else
        self->p.io = nvds_ucx_io_connect(self->p.addr, self->p.port, &err);
    if (!self->p.io) {
        GST_ERROR_OBJECT(self, "ucx io: %s", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    mark_backend(G_OBJECT(self), self->p.io);
    return TRUE;
}

static gboolean src_stop(GstBaseSrc *src)
{
    GstNvDsUcxSrc *self = (GstNvDsUcxSrc *)src;
    if (self->p.io) {
        nvds_ucx_io_close(self->p.io);
        self->p.io = NULL;
    }
    return TRUE;
}

static GstFlowReturn src_create(GstPushSrc *src, GstBuffer **buf)
{
    GstNvDsUcxSrc *self = (GstNvDsUcxSrc *)src;
    guint64 pts = 0, dur = 0;
    guint32 len = 0;
    GstBuffer *b;
    GstMapInfo map;

    if (!self->p.io)
        return GST_FLOW_ERROR;
    if (!self->p.hdr) {
        guint32 clen = 0;
        gchar *cs;
        GstCaps *caps;
        if (!recv_u32(self->p.io, &clen) || clen > 1u << 20)
            return GST_FLOW_ERROR;
        cs = g_malloc(clen + 1);
        if (!nvds_ucx_io_recv(self->p.io, cs, clen, NULL)) {
            g_free(cs);
            return GST_FLOW_ERROR;
        }
        cs[clen] = 0;
        caps = gst_caps_from_string(cs);
        g_free(cs);
        if (!caps)
            caps = gst_caps_new_any();
        gst_base_src_set_caps(GST_BASE_SRC(self), caps);
        gst_caps_unref(caps);
        self->p.hdr = TRUE;
    }
    if (!recv_u64(self->p.io, &pts) || !recv_u64(self->p.io, &dur) || !recv_u32(self->p.io, &len))
        return GST_FLOW_EOS;
    if (len == EOS_LEN)
        return GST_FLOW_EOS;
    if (len > 64u * 1024u * 1024u)
        return GST_FLOW_ERROR;
    b = gst_buffer_new_allocate(NULL, len, NULL);
    if (!b)
        return GST_FLOW_ERROR;
    if (len) {
        if (!gst_buffer_map(b, &map, GST_MAP_WRITE)) {
            gst_buffer_unref(b);
            return GST_FLOW_ERROR;
        }
        if (!nvds_ucx_io_recv(self->p.io, map.data, len, NULL)) {
            gst_buffer_unmap(b, &map);
            gst_buffer_unref(b);
            return GST_FLOW_ERROR;
        }
        gst_buffer_unmap(b, &map);
    }
    GST_BUFFER_PTS(b) = pts;
    GST_BUFFER_DURATION(b) = dur;
    *buf = b;
    return GST_FLOW_OK;
}

static void gst_nvdsucx_server_src_class_init(GstNvDsUcxServerSrcClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseSrcClass *base = GST_BASE_SRC_CLASS(klass);
    GstPushSrcClass *push = GST_PUSH_SRC_CLASS(klass);
    gobject_class->set_property = src_set_property;
    gobject_class->get_property = src_get_property;
    gobject_class->finalize = src_finalize;
    install_props(gobject_class, FALSE);
    gst_element_class_set_static_metadata(
        element_class, "NvDsUcxServerSrc", "Source",
        "DeepStream-compatible UCX server source (OSS UCX / host TCP)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &src_pad);
    base->start = GST_DEBUG_FUNCPTR(src_start);
    base->stop = GST_DEBUG_FUNCPTR(src_stop);
    push->create = GST_DEBUG_FUNCPTR(src_create);
}

static void gst_nvdsucx_server_src_init(GstNvDsUcxServerSrc *self)
{
    self->is_server = TRUE;
    props_init(&self->p);
    gst_base_src_set_live(GST_BASE_SRC(self), TRUE);
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
}

static void gst_nvdsucx_client_src_class_init(GstNvDsUcxClientSrcClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseSrcClass *base = GST_BASE_SRC_CLASS(klass);
    GstPushSrcClass *push = GST_PUSH_SRC_CLASS(klass);
    gobject_class->set_property = src_set_property;
    gobject_class->get_property = src_get_property;
    gobject_class->finalize = src_finalize;
    install_props(gobject_class, FALSE);
    gst_element_class_set_static_metadata(
        element_class, "NvDsUcxClientSrc", "Source",
        "DeepStream-compatible UCX client source (OSS UCX / host TCP)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &src_pad);
    base->start = GST_DEBUG_FUNCPTR(src_start);
    base->stop = GST_DEBUG_FUNCPTR(src_stop);
    push->create = GST_DEBUG_FUNCPTR(src_create);
}

static void gst_nvdsucx_client_src_init(GstNvDsUcxClientSrc *self)
{
    self->is_server = FALSE;
    props_init(&self->p);
    gst_base_src_set_live(GST_BASE_SRC(self), TRUE);
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
}

gboolean gst_nvdsucx_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nvdsucx_debug, "nvdsucx", 0, "nvdsucx");
    if (!gst_element_register(plugin, "nvdsucxserversink", GST_RANK_PRIMARY,
                              GST_TYPE_NVDSUCX_SERVER_SINK))
        return FALSE;
    if (!gst_element_register(plugin, "nvdsucx", GST_RANK_PRIMARY, GST_TYPE_NVDSUCX_SERVER_SINK))
        return FALSE;
    if (!gst_element_register(plugin, "nvdsucxclientsink", GST_RANK_PRIMARY,
                              GST_TYPE_NVDSUCX_CLIENT_SINK))
        return FALSE;
    if (!gst_element_register(plugin, "nvdsucxserversrc", GST_RANK_PRIMARY,
                              GST_TYPE_NVDSUCX_SERVER_SRC))
        return FALSE;
    return gst_element_register(plugin, "nvdsucxclientsrc", GST_RANK_PRIMARY,
                                GST_TYPE_NVDSUCX_CLIENT_SRC);
}
