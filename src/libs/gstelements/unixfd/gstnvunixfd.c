/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvunixfdsrc / nvunixfdsink — clean-room GstBin wrap of OSS unixfdsrc/sink
 * (shmsrc/shmsink fallback). DS 9.1 names from the public gst-nvunixfd table.
 * libgstnvunixfd.so is CLOSED-SET; this does not read that binary.
 * gpu-id / buffer-copy / compute-hw / meta-(de)serialization-lib are
 * accepted no-ops. connection-* wait for the control socket path.
 * mainstream patch (patches/unixfd-video-layout.patch): derive imported video layout from pad caps
 * when GstVideoMeta is absent, matching upstream IPC buffers.
 * mainstream patch (patches/unixfd-plane-layout-meta.patch): carry the exported plane layout in a
 * custom meta that survives unixfdsrc, and restore it as GstVideoMeta on import.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvunixfd.h"
#include "nvbuf_fdmap.h"
#include "nvbufsurface.h"

#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

#define GST_CAT_DEFAULT gst_nv_unixfd_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_unixfd_debug);

#define DEFAULT_GPU_ID 0
#define DEFAULT_BUFFER_COPY FALSE
#define DEFAULT_BUFFER_TIMESTAMP_COPY FALSE
#define DEFAULT_COMPUTE_HW 0
#define DEFAULT_SOCKET_TYPE G_UNIX_SOCKET_ADDRESS_PATH
#define DEFAULT_CONNECTION_ATTEMPTS -1
#define DEFAULT_CONNECTION_INTERVAL G_GUINT64_CONSTANT(1000000)

/* Probe counters. Import increments only after a DMA-BUF becomes a
 * device surface. Host-copy increments only when export falls through to the
 * shm allocator. A successful DMA-BUF export does not increment either. */
static guint64 gst_nv_unixfd_import_hit_count;
static guint64 gst_nv_unixfd_host_copy_hit_count;

__attribute__((visibility("default"), used)) guint64 gst_nv_unixfd_import_hits(void)
{
    return __atomic_load_n(&gst_nv_unixfd_import_hit_count, __ATOMIC_RELAXED);
}

__attribute__((visibility("default"), used)) guint64 gst_nv_unixfd_host_copy_hits(void)
{
    return __atomic_load_n(&gst_nv_unixfd_host_copy_hit_count, __ATOMIC_RELAXED);
}

/* unixfdsrc (GStreamer 1.28 and main) deserializes metas into the buffer
 * before it appends the received memories, and GstVideoMeta's deserializer
 * refuses a buffer without memory, so the exported plane layout never
 * arrives. The sink also sends the layout as this custom meta, whose
 * GstStructure needs no memory; nvunixfdsrc turns it back into a
 * GstVideoMeta. A receiver that has not registered the name skips it. */
#define NV_UNIXFD_LAYOUT_META "GstNvUnixFdPlaneLayout"

static void nv_unixfd_register_layout_meta(void)
{
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        if (!gst_meta_get_info(NV_UNIXFD_LAYOUT_META))
            gst_meta_register_custom_simple(NV_UNIXFD_LAYOUT_META);
        g_once_init_leave(&once, 1);
    }
}

static void nv_unixfd_add_layout_meta(GstBuffer *buf, GstVideoFormat format, guint width,
                                      guint height, guint n_planes, const gsize *offsets,
                                      const gint *strides)
{
    GstCustomMeta *meta = gst_buffer_add_custom_meta(buf, NV_UNIXFD_LAYOUT_META);
    GstStructure *s;
    if (!meta)
        return;
    s = gst_custom_meta_get_structure(meta);
    gst_structure_set(s, "format", G_TYPE_STRING, gst_video_format_to_string(format), "width",
                      G_TYPE_UINT, width, "height", G_TYPE_UINT, height, "n-planes", G_TYPE_UINT,
                      n_planes, NULL);
    for (guint i = 0; i < n_planes; i++) {
        gchar key[16];
        g_snprintf(key, sizeof(key), "offset-%u", i);
        gst_structure_set(s, key, G_TYPE_UINT64, (guint64)offsets[i], NULL);
        g_snprintf(key, sizeof(key), "stride-%u", i);
        gst_structure_set(s, key, G_TYPE_INT, strides[i], NULL);
    }
}

/* The layout the sink sent, as a GstVideoMeta on buf, which carries the
 * layout meta. NULL when it is malformed; the caller then falls back to the
 * caps. */
static GstVideoMeta *nv_unixfd_video_meta_from_layout(GstBuffer *buf, GstCustomMeta *meta)
{
    const GstStructure *s = gst_custom_meta_get_structure(meta);
    gsize offsets[GST_VIDEO_MAX_PLANES] = {0};
    gint strides[GST_VIDEO_MAX_PLANES] = {0};
    guint width = 0, height = 0, n_planes = 0;
    GstVideoFormat format;
    format = gst_video_format_from_string(gst_structure_get_string(s, "format"));
    if (format == GST_VIDEO_FORMAT_UNKNOWN || !gst_structure_get_uint(s, "width", &width) ||
        !gst_structure_get_uint(s, "height", &height) ||
        !gst_structure_get_uint(s, "n-planes", &n_planes) || n_planes == 0 ||
        n_planes > GST_VIDEO_MAX_PLANES)
        return NULL;
    for (guint i = 0; i < n_planes; i++) {
        gchar key[16];
        guint64 offset = 0;
        g_snprintf(key, sizeof(key), "offset-%u", i);
        if (!gst_structure_get_uint64(s, key, &offset) || offset > G_MAXSIZE)
            return NULL;
        offsets[i] = (gsize)offset;
        g_snprintf(key, sizeof(key), "stride-%u", i);
        if (!gst_structure_get_int(s, key, &strides[i]))
            return NULL;
    }
    return gst_buffer_add_video_meta_full(buf, GST_VIDEO_FRAME_FLAG_NONE, format, width, height,
                                          n_planes, offsets, strides);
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

/* *slot is always a child of bin: it is set only after gst_bin_add succeeds,
 * and teardown runs only while the element is built. */
static void drop_child(GstBin *bin, GstElement **slot)
{
    gst_bin_remove(bin, *slot);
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

static GstVideoFormat video_format_from_surface(NvBufSurfaceColorFormat format)
{
    switch (format) {
        case NVBUF_COLOR_FORMAT_NV12:
            return GST_VIDEO_FORMAT_NV12;
        case NVBUF_COLOR_FORMAT_YUV420:
            return GST_VIDEO_FORMAT_I420;
        case NVBUF_COLOR_FORMAT_RGBA:
            return GST_VIDEO_FORMAT_RGBA;
        case NVBUF_COLOR_FORMAT_BGRx:
            return GST_VIDEO_FORMAT_BGRx;
        default:
            return GST_VIDEO_FORMAT_UNKNOWN;
    }
}

/* The producer's NVMM buffer carries a VA/HIP surface in qdata. Its ordinary
 * GstMemory can be host shm because unixfdsink proposes that allocator.
 * Send the surface's exported DMA-BUF instead of that host allocation. */
static GstPadProbeReturn export_device_surface(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *in = GST_PAD_PROBE_INFO_BUFFER(info);
    NvBufSurface *surf;
    NvBufSurfaceMapParams params;
    GstAllocator *allocator;
    GstMemory *memory;
    GstBuffer *out;
    GstVideoMeta *old_meta;
    GstVideoFormat format;
    gsize offsets[GST_VIDEO_MAX_PLANES] = {0};
    gint strides[GST_VIDEO_MAX_PLANES] = {0};
    int fd;

    (void)pad;
    surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(in),
                                     g_quark_from_static_string("nvbufsurface"));
    if (!surf || surf->memType != NVBUF_MEM_CUDA_DEVICE) {
        __atomic_add_fetch(&gst_nv_unixfd_host_copy_hit_count, 1, __ATOMIC_RELAXED);
        return GST_PAD_PROBE_OK;
    }
    if (surf->batchSize != 1 || surf->numFilled != 1) {
        GST_ELEMENT_ERROR(user, RESOURCE, FAILED, ("IPC requires one device frame per buffer"),
                          (NULL));
        return GST_PAD_PROBE_DROP;
    }
    format = video_format_from_surface(surf->surfaceList[0].colorFormat);
    if (NvBufSurfaceGetMapParams(surf, 0, &params) != 0 || params.fd > INT_MAX ||
        params.totalSize == 0 || params.num_planes == 0 ||
        params.num_planes > GST_VIDEO_MAX_PLANES || format == GST_VIDEO_FORMAT_UNKNOWN ||
        (fd = dup((int)params.fd)) < 0) {
        GST_ELEMENT_ERROR(user, RESOURCE, FAILED, ("Cannot export device surface as DMA-BUF"),
                          (NULL));
        return GST_PAD_PROBE_DROP;
    }
    allocator = gst_dmabuf_allocator_new();
    memory = gst_dmabuf_allocator_alloc(allocator, fd, params.totalSize);
    gst_object_unref(allocator);
    if (!memory) {
        close(fd);
        GST_ELEMENT_ERROR(user, RESOURCE, FAILED, ("Cannot wrap DMA-BUF memory"), (NULL));
        return GST_PAD_PROBE_DROP;
    }
    out = gst_buffer_new();
    gst_buffer_append_memory(out, memory);
    gst_buffer_copy_into(out, in, GST_BUFFER_COPY_METADATA, 0, -1);
    /* A GstVideoMeta the producer left describes its host placeholder, not
     * the surface. GStreamer 1.24 does not copy it here (memory-tagged metas
     * need GST_BUFFER_COPY_MEMORY), but that is not documented. */
    old_meta = gst_buffer_get_video_meta(out);
    if (old_meta)
        gst_buffer_remove_meta(out, (GstMeta *)old_meta);
    for (guint i = 0; i < params.num_planes; i++) {
        if (params.planes[i].pitch == 0 || params.planes[i].pitch > G_MAXINT ||
            params.planes[i].offset >= params.totalSize ||
            (i + 1 < params.num_planes && params.planes[i + 1].offset <= params.planes[i].offset)) {
            gst_buffer_unref(out);
            GST_ELEMENT_ERROR(user, RESOURCE, FAILED, ("DMA-BUF plane pitch is too large"), (NULL));
            return GST_PAD_PROBE_DROP;
        }
        offsets[i] = params.planes[i].offset;
        strides[i] = (gint)params.planes[i].pitch;
    }
    gst_buffer_add_video_meta_full(out, GST_VIDEO_FRAME_FLAG_NONE, format,
                                   surf->surfaceList[0].width, surf->surfaceList[0].height,
                                   params.num_planes, offsets, strides);
    nv_unixfd_add_layout_meta(out, format, surf->surfaceList[0].width, surf->surfaceList[0].height,
                              params.num_planes, offsets, strides);
    /* unixfdsink keeps `out` until every client releases it. The producer
     * buffer owns the surface (often a pool slot); keep it alive as long, so
     * the frame is not recycled while a receiver still reads the DMA-BUF. */
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(out),
                              g_quark_from_static_string("nvunixfd-producer-buffer"), in,
                              (GDestroyNotify)gst_buffer_unref);
    GST_PAD_PROBE_INFO_DATA(info) = out;
    return GST_PAD_PROBE_OK;
}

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
    if (have_prop(in, "socket-path"))
        g_object_set(in, "socket-path", self->socket_path, NULL);
    if (have_prop(in, "socket-type"))
        g_object_set(in, "socket-type", self->socket_type, NULL);
    if (have_prop(in, "wait-for-connection"))
        g_object_set(in, "wait-for-connection", TRUE, NULL);
    /* GStreamer's shared-memory fallback must not copy a device frame. */
    if (have_prop(in, "min-memory-size"))
        g_object_set(in, "min-memory-size", (gint64)-1, NULL);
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
        self->inner = gst_element_factory_make(k_factories[i], "unixfd");
        if (!self->inner)
            continue;
        if (g_strcmp0(k_factories[i], "shmsink") == 0 && have_prop(self->inner, "shm-size"))
            g_object_set(self->inner, "shm-size", 2 * 1024 * 1024, NULL);
        gst_nv_unixfdsink_apply(self);
        /* A failed gst_bin_add already dropped the floating child. */
        if (!gst_bin_add(GST_BIN(self), self->inner)) {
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

    nv_unixfd_register_layout_meta();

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
    gst_pad_add_probe(self->ghost_sink, GST_PAD_PROBE_TYPE_BUFFER, export_device_surface, self,
                      NULL);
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

static NvBufSurfaceColorFormat surface_format_from_video(GstVideoFormat format)
{
    switch (format) {
        case GST_VIDEO_FORMAT_NV12:
            return NVBUF_COLOR_FORMAT_NV12;
        case GST_VIDEO_FORMAT_I420:
            return NVBUF_COLOR_FORMAT_YUV420;
        case GST_VIDEO_FORMAT_RGBA:
            return NVBUF_COLOR_FORMAT_RGBA;
        case GST_VIDEO_FORMAT_BGRx:
            return NVBUF_COLOR_FORMAT_BGRx;
        default:
            return NVBUF_COLOR_FORMAT_INVALID;
    }
}

static GstPadProbeReturn import_device_surface(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    GstMemory *memory;
    GstVideoMeta *video;
    GstVideoInfo video_info;
    GstVideoFormat format;
    guint n_planes, width, height;
    const gsize *offsets;
    const gint *strides;
    NvBufSurfaceMapParams hint = {0};
    NvBufSurface *surf = NULL;
    gsize size;
    int fd;

    (void)pad;
    if (!buf || gst_buffer_n_memory(buf) != 1 ||
        gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                  g_quark_from_static_string("nvbufsurface")))
        return GST_PAD_PROBE_OK;
    memory = gst_buffer_peek_memory(buf, 0);
    if (!memory || !gst_is_dmabuf_memory(memory))
        return GST_PAD_PROBE_OK;
    video = gst_buffer_get_video_meta(buf);
    if (!video && gst_buffer_get_custom_meta(buf, NV_UNIXFD_LAYOUT_META)) {
        buf = gst_buffer_make_writable(buf);
        GST_PAD_PROBE_INFO_DATA(info) = buf;
        video = nv_unixfd_video_meta_from_layout(
            buf, gst_buffer_get_custom_meta(buf, NV_UNIXFD_LAYOUT_META));
    }
    if (video) {
        format = video->format;
        n_planes = video->n_planes;
        width = video->width;
        height = video->height;
        offsets = video->offset;
        strides = video->stride;
    }
    else {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        if (!caps || !gst_video_info_from_caps(&video_info, caps)) {
            if (caps)
                gst_caps_unref(caps);
            GST_ELEMENT_ERROR(user, STREAM, FORMAT, ("DMA-BUF has no supported video layout"),
                              (NULL));
            return GST_PAD_PROBE_DROP;
        }
        gst_caps_unref(caps);
        format = GST_VIDEO_INFO_FORMAT(&video_info);
        n_planes = GST_VIDEO_INFO_N_PLANES(&video_info);
        width = GST_VIDEO_INFO_WIDTH(&video_info);
        height = GST_VIDEO_INFO_HEIGHT(&video_info);
        offsets = video_info.offset;
        strides = video_info.stride;
    }
    if (n_planes == 0 || n_planes > NVBUF_MAX_PLANES ||
        surface_format_from_video(format) == NVBUF_COLOR_FORMAT_INVALID) {
        GST_ELEMENT_ERROR(user, STREAM, FORMAT, ("DMA-BUF has no supported video layout"), (NULL));
        return GST_PAD_PROBE_DROP;
    }
    fd = gst_dmabuf_memory_get_fd(memory);
    size = gst_memory_get_sizes(memory, NULL, NULL);
    if (fd < 0 || size == 0 || size > UINT32_MAX) {
        GST_ELEMENT_ERROR(user, RESOURCE, FAILED, ("Invalid received DMA-BUF"), (NULL));
        return GST_PAD_PROBE_DROP;
    }
    hint.num_planes = n_planes;
    hint.gpuId = ((GstNvUnixFdSrc *)user)->gpu_id;
    hint.fd = fd;
    hint.totalSize = size;
    hint.memType = NVBUF_MEM_CUDA_DEVICE;
    hint.layout = NVBUF_LAYOUT_PITCH;
    hint.colorFormat = surface_format_from_video(format);
    for (guint i = 0; i < n_planes; i++) {
        if (format == GST_VIDEO_FORMAT_NV12 && i == 1) {
            width = width / 2 + width % 2;
            height = height / 2 + height % 2;
        }
        else if (format == GST_VIDEO_FORMAT_I420 && i > 0) {
            width = width / 2 + width % 2;
            height = height / 2 + height % 2;
        }
        if (strides[i] <= 0 || offsets[i] >= size ||
            (i + 1 < n_planes && offsets[i + 1] <= offsets[i])) {
            GST_ELEMENT_ERROR(user, STREAM, FORMAT, ("Invalid DMA-BUF plane layout"), (NULL));
            return GST_PAD_PROBE_DROP;
        }
        hint.planes[i].width = width;
        hint.planes[i].height = height;
        hint.planes[i].pitch = (guint32)strides[i];
        hint.planes[i].offset = (guint32)offsets[i];
        hint.planes[i].psize = (guint32)((i + 1 < n_planes ? offsets[i + 1] : size) - offsets[i]);
    }
    if (nvbuf_fdmap_import(fd, &hint, &surf) != 0 || !surf) {
        GST_ELEMENT_ERROR(user, RESOURCE, FAILED, ("Cannot import received DMA-BUF"), (NULL));
        return GST_PAD_PROBE_DROP;
    }
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              surf, (GDestroyNotify)nvbuf_fdmap_destroy);
    __atomic_add_fetch(&gst_nv_unixfd_import_hit_count, 1, __ATOMIC_RELAXED);
    GST_DEBUG_OBJECT(user, "imported DMA-BUF fd %d as device surface", fd);
    return GST_PAD_PROBE_OK;
}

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

/* Downstream links only when src caps carry memory:NVMM. Defined below. */
static GstCaps *nvmm_caps_from(const GstCaps *in);

/* gst_event_new_caps takes only fixed caps, but a CAPS event built with
 * gst_event_new_custom can carry NULL or unfixed caps. Those cannot become
 * a new CAPS event; they pass on unchanged. */
static gboolean caps_relabelable(const GstCaps *caps)
{
    return caps && gst_caps_is_fixed(caps);
}

/* Rewrite CAPS on the inner src before the event reaches the ghost pad.
 * Ghost accept-caps proxies the original caps to the peer and rejects plain
 * video/x-raw against a memory:NVMM capsfilter. The ghost-src advertise_nvmm
 * probe runs only after that check. The GstMemory is unchanged. */
static GstPadProbeReturn relabel_inner_nvmm(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstEvent *event;
    GstCaps *caps;
    GstCaps *nvmm;

    (void)pad;
    (void)user;
    event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) != GST_EVENT_CAPS)
        return GST_PAD_PROBE_OK;
    gst_event_parse_caps(event, &caps);
    if (!caps_relabelable(caps))
        return GST_PAD_PROBE_OK;
    nvmm = nvmm_caps_from(caps);
    gst_event_unref(event);
    GST_PAD_PROBE_INFO_DATA(info) = gst_event_new_caps(nvmm);
    gst_caps_unref(nvmm);
    return GST_PAD_PROBE_OK;
}

static gboolean gst_nv_unixfdsrc_build(GstNvUnixFdSrc *self)
{
    static const char *k_factories[] = {"unixfdsrc", "shmsrc"};
    guint i;

    if (self->built)
        return TRUE;
    for (i = 0; i < G_N_ELEMENTS(k_factories); i++) {
        self->inner = gst_element_factory_make(k_factories[i], "unixfd");
        if (!self->inner)
            continue;
        gst_nv_unixfdsrc_apply(self);
        {
            GstPad *inner_src = gst_element_get_static_pad(self->inner, "src");
            if (inner_src) {
                gst_pad_add_probe(inner_src, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                                  relabel_inner_nvmm, NULL, NULL);
                gst_object_unref(inner_src);
            }
        }
        /* A failed gst_bin_add already dropped the floating child. */
        if (!gst_bin_add(GST_BIN(self), self->inner)) {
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

    nv_unixfd_register_layout_meta();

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

/* Downstream (nvurisrcbin, the ipc sample, nvstreammux) links only when the
 * src caps carry memory:NVMM. OSS unixfdsrc reports DMA-BUF or raw memory.
 * Relabel those caps. The GstMemory stays the received DMA-BUF, so this is
 * not a pixel copy. in is fixed (caps_relabelable). */
static GstCaps *nvmm_caps_from(const GstCaps *in)
{
    GstCaps *out;
    guint i;

    out = gst_caps_new_empty();
    for (i = 0; i < gst_caps_get_size(in); i++) {
        gst_caps_append_structure_full(out, gst_structure_copy(gst_caps_get_structure(in, i)),
                                       gst_caps_features_new_single("memory:NVMM"));
    }
    return out;
}

static GstPadProbeReturn advertise_nvmm(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    (void)user;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
        GstCaps *caps = NULL;
        GstCaps *nvmm;
        if (GST_EVENT_TYPE(event) != GST_EVENT_CAPS)
            return GST_PAD_PROBE_OK;
        gst_event_parse_caps(event, &caps);
        if (!caps_relabelable(caps))
            return GST_PAD_PROBE_OK;
        nvmm = nvmm_caps_from(caps);
        gst_event_unref(event);
        GST_PAD_PROBE_INFO_DATA(info) = gst_event_new_caps(nvmm);
        gst_caps_unref(nvmm);
        return GST_PAD_PROBE_OK;
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_QUERY_UPSTREAM) {
        GstQuery *query = GST_PAD_PROBE_INFO_QUERY(info);
        if (GST_QUERY_TYPE(query) == GST_QUERY_CAPS) {
            GstCaps *filter = NULL;
            GstCaps *nvmm = gst_caps_from_string(
                "video/x-raw(memory:NVMM), format=(string){ NV12, I420, RGBA, BGRx }");
            GstCaps *result;
            gst_query_parse_caps(query, &filter);
            result = filter ? gst_caps_intersect_full(nvmm, filter, GST_CAPS_INTERSECT_FIRST)
                            : gst_caps_ref(nvmm);
            gst_caps_unref(nvmm);
            gst_query_set_caps_result(query, result);
            gst_caps_unref(result);
            return GST_PAD_PROBE_HANDLED;
        }
        if (GST_QUERY_TYPE(query) == GST_QUERY_ACCEPT_CAPS) {
            GstCaps *caps = NULL;
            gst_query_parse_accept_caps(query, &caps);
            gst_query_set_accept_caps_result(query, caps && !gst_caps_is_empty(caps));
            return GST_PAD_PROBE_HANDLED;
        }
    }
    return GST_PAD_PROBE_OK;
}

static void gst_nv_unixfdsrc_init(GstNvUnixFdSrc *self)
{
    GstPadTemplate *tmpl = gst_static_pad_template_get(&src_template);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", tmpl);
    gst_pad_add_probe(self->ghost_src, GST_PAD_PROBE_TYPE_BUFFER, import_device_surface, self,
                      NULL);
    gst_pad_add_probe(self->ghost_src,
                      GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_QUERY_UPSTREAM,
                      advertise_nvmm, NULL, NULL);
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
    return gst_element_register(plugin, "nvunixfdsink", GST_RANK_PRIMARY, GST_TYPE_NV_UNIXFDSINK) &&
           gst_element_register(plugin, "nvunixfdsrc", GST_RANK_PRIMARY, GST_TYPE_NV_UNIXFDSRC);
}
