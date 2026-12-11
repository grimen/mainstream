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
#include "gstnvdsseimeta.h"
#include "gstnvdsmeta.h"
#include "meta_serialize.h"
#include "nvbufaudio.h"
#include "nvbufsurface.h"

#include <gst/base/gstbasesink.h>
#include <gst/base/gstpushsrc.h>
#include <gst/video/video.h>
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
#define EOS_ACK 0x55435841u
#define EOS_DONE 0x55435844u
#define WIRE_HOST 0u
#define WIRE_SURFACE 1u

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
    gboolean eos_sent;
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

/* A CPU audio batch contains process-local pointers. Transfer its scalar
 * parameters and PCM bytes, then rebuild a batch owned by the receive buffer.
 * The wire format is private to this plugin and deliberately has no pointers. */
static void append_u32(GByteArray *out, guint32 v)
{
    guint32 be = GUINT32_TO_BE(v);
    g_byte_array_append(out, (const guint8 *)&be, sizeof(be));
}

static void append_u64(GByteArray *out, guint64 v)
{
    guint64 be = GUINT64_TO_BE(v);
    g_byte_array_append(out, (const guint8 *)&be, sizeof(be));
}

static gboolean take_u32(const guint8 **p, const guint8 *end, guint32 *v)
{
    guint32 be;
    if ((gsize)(end - *p) < sizeof(be))
        return FALSE;
    memcpy(&be, *p, sizeof(be));
    *p += sizeof(be);
    *v = GUINT32_FROM_BE(be);
    return TRUE;
}

static gboolean take_u64(const guint8 **p, const guint8 *end, guint64 *v)
{
    guint64 be;
    if ((gsize)(end - *p) < sizeof(be))
        return FALSE;
    memcpy(&be, *p, sizeof(be));
    *p += sizeof(be);
    *v = GUINT64_FROM_BE(be);
    return TRUE;
}

static GByteArray *audio_to_wire(GstBuffer *buf)
{
    GstMapInfo map = GST_MAP_INFO_INIT;
    GByteArray *out = NULL;
    NvBufAudio *batch;
    if (!gst_buffer_map(buf, &map, GST_MAP_READ))
        return NULL;
    if (map.size < sizeof(NvBufAudio))
        goto done;
    batch = (NvBufAudio *)map.data;
    if (batch->numFilled > 32 || (batch->numFilled && !batch->audioBuffers))
        goto done;
    out = g_byte_array_new();
    append_u32(out, batch->numFilled);
    for (guint i = 0; i < batch->numFilled; i++) {
        NvBufAudioParams *p = &batch->audioBuffers[i];
        if (!p->dataPtr || !p->dataSize || p->dataSize > 16u * 1024u * 1024u ||
            out->len + p->dataSize > 64u * 1024u * 1024u) {
            g_byte_array_unref(out);
            out = NULL;
            goto done;
        }
        append_u32(out, p->layout);
        append_u32(out, p->format);
        append_u32(out, p->bpf);
        append_u32(out, p->channels);
        append_u32(out, p->rate);
        append_u32(out, p->dataSize);
        append_u32(out, p->padId);
        append_u32(out, p->sourceId);
        append_u64(out, p->ntpTimestamp);
        append_u64(out, p->bufPts);
        append_u64(out, p->duration);
        g_byte_array_append(out, p->dataPtr, p->dataSize);
    }
done:
    gst_buffer_unmap(buf, &map);
    return out;
}

static void audio_batch_free(gpointer data)
{
    NvBufAudio *batch = data;
    for (guint i = 0; i < batch->numFilled; i++)
        g_free(batch->audioBuffers[i].dataPtr);
    g_free(batch->audioBuffers);
    g_free(batch);
}

static GstBuffer *audio_from_wire(const guint8 *data, gsize len)
{
    const guint8 *p = data, *end = data + len;
    guint32 n = 0;
    NvBufAudio *batch;
    GstBuffer *buf;
    if (!take_u32(&p, end, &n) || n > 32)
        return NULL;
    batch = g_new0(NvBufAudio, 1);
    batch->batchSize = n;
    batch->audioBuffers = g_new0(NvBufAudioParams, n);
    for (guint i = 0; i < n; i++) {
        NvBufAudioParams *a = &batch->audioBuffers[i];
        guint32 layout = 0, format = 0;
        if (!take_u32(&p, end, &layout) || !take_u32(&p, end, &format) ||
            !take_u32(&p, end, &a->bpf) || !take_u32(&p, end, &a->channels) ||
            !take_u32(&p, end, &a->rate) || !take_u32(&p, end, &a->dataSize) ||
            !take_u32(&p, end, &a->padId) || !take_u32(&p, end, &a->sourceId) ||
            !take_u64(&p, end, &a->ntpTimestamp) || !take_u64(&p, end, &a->bufPts) ||
            !take_u64(&p, end, &a->duration) || !a->dataSize || (gsize)(end - p) < a->dataSize) {
            audio_batch_free(batch);
            return NULL;
        }
        a->layout = (NvBufAudioLayout)layout;
        a->format = (NvBufAudioFormat)format;
        a->dataPtr = g_memdup2(p, a->dataSize);
        p += a->dataSize;
        batch->numFilled++;
    }
    if (p != end) {
        audio_batch_free(batch);
        return NULL;
    }
    buf = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, batch, sizeof(*batch), 0,
                                      sizeof(*batch), batch, audio_batch_free);
    return buf;
}

static NvBufSurface *video_surface(GstBuffer *buf)
{
    return gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                     g_quark_from_static_string("nvbufsurface"));
}

static void surface_free(gpointer data)
{
    NvBufSurfaceDestroy(data);
}

static GByteArray *surface_to_wire(NvBufSurface *s, guint max_batch)
{
    GByteArray *out;
    guint32 n, i, p, y;
    NvBufSurfaceParams *first;
    if (!s || !s->surfaceList || !s->batchSize)
        return NULL;
    n = s->numFilled ? s->numFilled : s->batchSize;
    if (n > s->batchSize || n > max_batch || n > 64)
        return NULL;
    first = &s->surfaceList[0];
    if ((first->colorFormat != NVBUF_COLOR_FORMAT_NV12 &&
         first->colorFormat != NVBUF_COLOR_FORMAT_YUV420 &&
         first->colorFormat != NVBUF_COLOR_FORMAT_RGBA) ||
        first->width == 0 || first->height == 0 || first->width > 8192 || first->height > 8192)
        return NULL;
    out = g_byte_array_new();
    append_u32(out, n);
    append_u32(out, first->width);
    append_u32(out, first->height);
    append_u32(out, first->colorFormat);
    for (i = 0; i < n; i++) {
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        if (sp->width != first->width || sp->height != first->height ||
            sp->colorFormat != first->colorFormat || NvBufSurfaceSyncForCpu(s, (int)i, -1) != 0 ||
            NvBufSurfaceMap(s, (int)i, -1, NVBUF_MAP_READ) != 0)
            goto fail;
        for (p = 0; p < sp->planeParams.num_planes; p++) {
            guint32 bytes = sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
            guint8 *base = sp->mappedAddr.addr[p];
            if (!base || bytes > sp->planeParams.pitch[p] ||
                (guint64)out->len + (guint64)bytes * sp->planeParams.height[p] >
                    64u * 1024u * 1024u) {
                NvBufSurfaceUnMap(s, (int)i, -1);
                goto fail;
            }
            for (y = 0; y < sp->planeParams.height[p]; y++)
                g_byte_array_append(out, base + (gsize)y * sp->planeParams.pitch[p], bytes);
        }
        NvBufSurfaceUnMap(s, (int)i, -1);
    }
    return out;
fail:
    g_byte_array_unref(out);
    return NULL;
}

static GstBuffer *surface_from_wire(const guint8 *data, gsize len, const NvDsUcxProps *props)
{
    const guint8 *cursor = data, *end = data + len;
    guint32 n = 0, width = 0, height = 0, color = 0, i, p, y;
    GstVideoFormat fmt;
    GstVideoInfo info;
    GstVideoFrame frame;
    NvBufSurfaceCreateParams cp = {0};
    NvBufSurface *s = NULL;
    GstBuffer *buf = NULL;
    gboolean frame_mapped = FALSE;
    if (!take_u32(&cursor, end, &n) || !take_u32(&cursor, end, &width) ||
        !take_u32(&cursor, end, &height) || !take_u32(&cursor, end, &color) || n == 0 ||
        n > props->nvbuf_batch_size || n > 64 || width == 0 || height == 0 || width > 8192 ||
        height > 8192)
        return NULL;
    switch (color) {
        case NVBUF_COLOR_FORMAT_NV12:
            fmt = GST_VIDEO_FORMAT_NV12;
            break;
        case NVBUF_COLOR_FORMAT_YUV420:
            fmt = GST_VIDEO_FORMAT_I420;
            break;
        case NVBUF_COLOR_FORMAT_RGBA:
            fmt = GST_VIDEO_FORMAT_RGBA;
            break;
        default:
            return NULL;
    }
    if (!gst_video_info_set_format(&info, fmt, width, height) || info.size == 0 ||
        info.size > 64u * 1024u * 1024u || n > (64u * 1024u * 1024u) / info.size ||
        (guint64)width * height * n > len - 16)
        return NULL;
    cp.gpuId = props->gpu_id;
    cp.width = width;
    cp.height = height;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.colorFormat = (NvBufSurfaceColorFormat)color;
    cp.memType = props->nvbuf_memory_type == 1   ? NVBUF_MEM_CUDA_PINNED
                 : props->nvbuf_memory_type == 2 ? NVBUF_MEM_CUDA_DEVICE
                 : props->nvbuf_memory_type == 3 ? NVBUF_MEM_CUDA_UNIFIED
                                                 : NVBUF_MEM_DEFAULT;
    if (NvBufSurfaceCreate(&s, n, &cp) != 0 || !s)
        return NULL;
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf || !gst_video_frame_map(&frame, &info, buf, GST_MAP_WRITE))
        goto fail;
    frame_mapped = TRUE;
    for (i = 0; i < n; i++) {
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        if (NvBufSurfaceMap(s, (int)i, -1, NVBUF_MAP_WRITE) != 0)
            goto fail;
        for (p = 0; p < sp->planeParams.num_planes; p++) {
            guint32 bytes = sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
            guint8 *dest = sp->mappedAddr.addr[p];
            if (!dest || bytes > sp->planeParams.pitch[p] ||
                (guint64)(end - cursor) < (guint64)bytes * sp->planeParams.height[p]) {
                NvBufSurfaceUnMap(s, (int)i, -1);
                goto fail;
            }
            for (y = 0; y < sp->planeParams.height[p]; y++) {
                memcpy(dest + (gsize)y * sp->planeParams.pitch[p], cursor, bytes);
                if (i == 0 && p < GST_VIDEO_FRAME_N_PLANES(&frame)) {
                    guint8 *host = GST_VIDEO_FRAME_PLANE_DATA(&frame, p);
                    gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, p);
                    if (host && stride >= (gint)bytes)
                        memcpy(host + (gsize)y * stride, cursor, bytes);
                }
                cursor += bytes;
            }
        }
        NvBufSurfaceUnMap(s, (int)i, -1);
        if (NvBufSurfaceSyncForDevice(s, (int)i, -1) != 0)
            goto fail;
    }
    if (cursor != end)
        goto fail;
    gst_video_frame_unmap(&frame);
    s->numFilled = n;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              s, surface_free);
    return buf;
fail:
    if (frame_mapped)
        gst_video_frame_unmap(&frame);
    if (buf)
        gst_buffer_unref(buf);
    if (s)
        NvBufSurfaceDestroy(s);
    return NULL;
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
    G_OBJECT_CLASS(g_type_class_peek_parent(G_OBJECT_GET_CLASS(obj)))->finalize(obj);
}

static gboolean sink_start(GstBaseSink *sink)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)sink;
    GError *err = NULL;
    self->p.hdr = FALSE;
    self->p.eos_sent = FALSE;
    /* stop() closed the previous connection. */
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

/* A blocked accept/send/recv (no client yet, an idle peer, a missing EOS
 * acknowledgement) must not keep a state change to READY from completing. */
static gboolean sink_unlock(GstBaseSink *sink)
{
    nvds_ucx_io_interrupt(((GstNvDsUcxSink *)sink)->p.io);
    return TRUE;
}

static gboolean sink_unlock_stop(GstBaseSink *sink)
{
    nvds_ucx_io_resume(((GstNvDsUcxSink *)sink)->p.io);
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
    nvds_ucx_io_message_begin(self->p.io);
    ok = send_u32(self->p.io, len) && nvds_ucx_io_send(self->p.io, s, len, NULL);
    g_free(s);
    return ok;
}

static GstFlowReturn sink_send(GstBaseSink *sink, GstBuffer *buf)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)sink;
    GstMapInfo map = GST_MAP_INFO_INIT;
    GByteArray *packed = NULL;
    GstVideoSEIMeta *sei;
    GstBuffer *meta_copy = NULL;
    guint32 meta_len = 0;
    guint32 wire_kind = WIRE_HOST;
    gsize size;
    const guint8 *data;
    gboolean ok;
    if (!self->p.hdr) {
        if (!sink_send_caps(self))
            return GST_FLOW_ERROR;
        self->p.hdr = TRUE;
    }
    if (self->p.buf_type == 1) {
        packed = audio_to_wire(buf);
        if (!packed)
            return GST_FLOW_ERROR;
    }
    else if (self->p.buf_type == 0 && video_surface(buf)) {
        packed = surface_to_wire(video_surface(buf), self->p.nvbuf_batch_size);
        if (!packed)
            return GST_FLOW_ERROR;
        wire_kind = WIRE_SURFACE;
    }
    else if (!gst_buffer_map(buf, &map, GST_MAP_READ)) {
        return GST_FLOW_ERROR;
    }
    sei = gst_buffer_get_video_sei_meta(buf);
    if ((!sei || !sei->sei_metadata_ptr) && self->p.buf_type == 0 &&
        gst_buffer_get_nvds_batch_meta(buf)) {
        meta_copy = gst_buffer_copy(buf);
        if (!meta_copy) {
            if (packed)
                g_byte_array_unref(packed);
            else
                gst_buffer_unmap(buf, &map);
            return GST_FLOW_ERROR;
        }
        nvds_meta_serialize_builtin(meta_copy);
        sei = gst_buffer_get_video_sei_meta(meta_copy);
    }
    if (sei && sei->sei_metadata_size &&
        (!sei->sei_metadata_ptr || sei->sei_metadata_size > (1u << 20))) {
        if (packed)
            g_byte_array_unref(packed);
        else
            gst_buffer_unmap(buf, &map);
        if (meta_copy)
            gst_buffer_unref(meta_copy);
        return GST_FLOW_ERROR;
    }
    if (sei && sei->sei_metadata_ptr && sei->sei_metadata_size <= (1u << 20))
        meta_len = sei->sei_metadata_size;
    size = packed ? packed->len : map.size;
    data = packed ? packed->data : map.data;
    /* An unlock (flush) lets a frame that has started finish (ucx_io.h). */
    nvds_ucx_io_message_begin(self->p.io);
    ok = size <= 64u * 1024u * 1024u &&
         send_u64(self->p.io, GST_BUFFER_PTS_IS_VALID(buf) ? GST_BUFFER_PTS(buf) : 0) &&
         send_u64(self->p.io, GST_BUFFER_DURATION_IS_VALID(buf) ? GST_BUFFER_DURATION(buf) : 0) &&
         send_u32(self->p.io, wire_kind) && send_u32(self->p.io, (guint32)size) &&
         (size == 0 || nvds_ucx_io_send(self->p.io, data, size, NULL)) &&
         send_u32(self->p.io, meta_len) &&
         (meta_len == 0 || nvds_ucx_io_send(self->p.io, sei->sei_metadata_ptr, meta_len, NULL));
    if (packed)
        g_byte_array_unref(packed);
    else
        gst_buffer_unmap(buf, &map);
    if (meta_copy)
        gst_buffer_unref(meta_copy);
    return ok ? GST_FLOW_OK : GST_FLOW_ERROR;
}

static GstFlowReturn sink_render(GstBaseSink *sink, GstBuffer *buf)
{
    GstFlowReturn ret = sink_send(sink, buf);
    if (ret == GST_FLOW_ERROR && nvds_ucx_io_interrupted(((GstNvDsUcxSink *)sink)->p.io))
        return GST_FLOW_FLUSHING;
    return ret;
}

static gboolean sink_event(GstBaseSink *sink, GstEvent *event)
{
    GstNvDsUcxSink *self = (GstNvDsUcxSink *)sink;
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS && self->p.io && !self->p.eos_sent) {
        self->p.eos_sent = TRUE;
        if (!self->p.hdr)
            (void)sink_send_caps(self);
        nvds_ucx_io_message_begin(self->p.io);
        (void)send_u64(self->p.io, 0);
        (void)send_u64(self->p.io, 0);
        (void)send_u32(self->p.io, WIRE_HOST);
        if (!send_u32(self->p.io, EOS_LEN))
            return FALSE;
        /* UCX stream-send completion only means the local bytes were queued.
         * The peer acknowledges EOS after consuming every preceding frame. */
        guint32 ack = 0;
        nvds_ucx_io_message_begin(self->p.io);
        if (!recv_u32(self->p.io, &ack) || ack != EOS_ACK || !send_u32(self->p.io, EOS_DONE))
            return FALSE;
    }
    return GST_BASE_SINK_CLASS(g_type_class_peek_parent(G_OBJECT_GET_CLASS(sink)))
        ->event(sink, event);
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
    sink_class->unlock = GST_DEBUG_FUNCPTR(sink_unlock);
    sink_class->unlock_stop = GST_DEBUG_FUNCPTR(sink_unlock_stop);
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
    sink_class->unlock = GST_DEBUG_FUNCPTR(sink_unlock);
    sink_class->unlock_stop = GST_DEBUG_FUNCPTR(sink_unlock_stop);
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
    G_OBJECT_CLASS(g_type_class_peek_parent(G_OBJECT_GET_CLASS(obj)))->finalize(obj);
}

static gboolean src_start(GstBaseSrc *src)
{
    GstNvDsUcxSrc *self = (GstNvDsUcxSrc *)src;
    GError *err = NULL;
    self->p.hdr = FALSE;
    /* stop() closed the previous connection. */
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

/* Shutdown must not wait for the peer's next frame. A live PLAYING -> PAUSED
 * does not wait for create() and is not followed by unlock_stop, so leave the
 * stream intact there; the frame then arrives after PLAYING resumes. */
static gboolean src_unlock(GstBaseSrc *src)
{
    if (GST_STATE(src) == GST_STATE_PLAYING && GST_STATE_NEXT(src) == GST_STATE_PAUSED)
        return TRUE;
    nvds_ucx_io_interrupt(((GstNvDsUcxSrc *)src)->p.io);
    return TRUE;
}

static gboolean src_unlock_stop(GstBaseSrc *src)
{
    nvds_ucx_io_resume(((GstNvDsUcxSrc *)src)->p.io);
    return TRUE;
}

static GstFlowReturn src_receive(GstPushSrc *src, GstBuffer **buf)
{
    GstNvDsUcxSrc *self = (GstNvDsUcxSrc *)src;
    guint64 pts = 0, dur = 0;
    guint32 len = 0, meta_len = 0, wire_kind = WIRE_HOST;
    GstBuffer *b;
    GstMapInfo map;

    if (!self->p.hdr) {
        guint32 clen = 0;
        gchar *cs;
        GstCaps *caps;
        nvds_ucx_io_message_begin(self->p.io);
        if (!recv_u32(self->p.io, &clen) || clen > 1u << 20)
            return GST_FLOW_ERROR;
        cs = g_malloc(clen + 1);
        if (!nvds_ucx_io_recv(self->p.io, cs, clen, NULL)) {
            g_free(cs);
            return GST_FLOW_ERROR;
        }
        cs[clen] = 0;
        GST_DEBUG_OBJECT(self, "UCX peer caps: %s", cs);
        caps = gst_caps_from_string(cs);
        g_free(cs);
        if (!caps)
            caps = gst_caps_new_any();
        GstCaps *accepted = gst_pad_peer_query_caps(GST_BASE_SRC_PAD(self), caps);
        /* mainstream change: the mode-2 server requires NVMM caps;
         * preserve the client's feature whenever the downstream accepts it. */
        if (self->is_server && accepted && gst_caps_is_empty(accepted) &&
            gst_caps_get_size(caps) == 1 &&
            gst_structure_has_name(gst_caps_get_structure(caps, 0), "video/x-raw")) {
            caps = gst_caps_make_writable(caps);
            gst_caps_set_features(caps, 0, gst_caps_features_new("memory:NVMM", NULL));
        }
        if (accepted)
            gst_caps_unref(accepted);
        gst_base_src_set_caps(GST_BASE_SRC(self), caps);
        gst_caps_unref(caps);
        self->p.hdr = TRUE;
    }
    /* An unlock (flush) lets a frame that has started arrive in full (ucx_io.h). */
    nvds_ucx_io_message_begin(self->p.io);
    if (!recv_u64(self->p.io, &pts) || !recv_u64(self->p.io, &dur) ||
        !recv_u32(self->p.io, &wire_kind) || !recv_u32(self->p.io, &len))
        return GST_FLOW_ERROR;
    if (len == EOS_LEN) {
        guint32 done = 0;
        if (!send_u32(self->p.io, EOS_ACK) || !recv_u32(self->p.io, &done) || done != EOS_DONE)
            return GST_FLOW_ERROR;
        return GST_FLOW_EOS;
    }
    if (len > 64u * 1024u * 1024u)
        return GST_FLOW_ERROR;
    if (wire_kind == WIRE_SURFACE && self->p.buf_type == 0) {
        guint8 *wire = g_malloc(len);
        if (!nvds_ucx_io_recv(self->p.io, wire, len, NULL)) {
            g_free(wire);
            return GST_FLOW_ERROR;
        }
        b = surface_from_wire(wire, len, &self->p);
        g_free(wire);
        if (!b)
            return GST_FLOW_ERROR;
    }
    else if (wire_kind == WIRE_HOST && self->p.buf_type == 1) {
        guint8 *wire = g_malloc(len);
        if (!nvds_ucx_io_recv(self->p.io, wire, len, NULL)) {
            g_free(wire);
            return GST_FLOW_ERROR;
        }
        b = audio_from_wire(wire, len);
        g_free(wire);
        if (!b)
            return GST_FLOW_ERROR;
    }
    else if (wire_kind == WIRE_HOST) {
        b = gst_buffer_new_allocate(NULL, len, NULL);
        if (!b)
            return GST_FLOW_ERROR;
        if (len && !gst_buffer_map(b, &map, GST_MAP_WRITE)) {
            gst_buffer_unref(b);
            return GST_FLOW_ERROR;
        }
        if (len && !nvds_ucx_io_recv(self->p.io, map.data, len, NULL)) {
            gst_buffer_unmap(b, &map);
            gst_buffer_unref(b);
            return GST_FLOW_ERROR;
        }
        if (len)
            gst_buffer_unmap(b, &map);
    }
    else
        return GST_FLOW_ERROR;
    if (!recv_u32(self->p.io, &meta_len) || meta_len > (1u << 20)) {
        gst_buffer_unref(b);
        return GST_FLOW_ERROR;
    }
    if (meta_len) {
        GstVideoSEIMeta *sei = gst_buffer_add_video_sei_meta(b);
        if (!sei) {
            gst_buffer_unref(b);
            return GST_FLOW_ERROR;
        }
        sei->sei_metadata_ptr = g_malloc(meta_len);
        sei->sei_metadata_size = meta_len;
        sei->sei_metadata_type = (guint)GST_USER_SEI_META;
        if (!nvds_ucx_io_recv(self->p.io, sei->sei_metadata_ptr, meta_len, NULL)) {
            gst_buffer_unref(b);
            return GST_FLOW_ERROR;
        }
        if (self->p.buf_type == 0)
            nvds_meta_deserialize_builtin(b);
    }
    if (wire_kind == WIRE_SURFACE) {
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(b);
        NvBufSurface *surface = video_surface(b);
        guint slot = 0;
        if (batch && surface) {
            for (NvDsMetaList *item = batch->frame_meta_list; item && slot < surface->numFilled;
                 item = item->next, slot++) {
                NvDsFrameMeta *frame_meta = item->data;
                frame_meta->batch_id = slot;
            }
        }
    }
    GST_BUFFER_PTS(b) = pts;
    GST_BUFFER_DURATION(b) = dur;
    *buf = b;
    return GST_FLOW_OK;
}

static GstFlowReturn src_create(GstPushSrc *src, GstBuffer **buf)
{
    GstFlowReturn ret = src_receive(src, buf);
    if (ret == GST_FLOW_ERROR && nvds_ucx_io_interrupted(((GstNvDsUcxSrc *)src)->p.io))
        return GST_FLOW_FLUSHING;
    return ret;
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
    base->unlock = GST_DEBUG_FUNCPTR(src_unlock);
    base->unlock_stop = GST_DEBUG_FUNCPTR(src_unlock_stop);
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
    base->unlock = GST_DEBUG_FUNCPTR(src_unlock);
    base->unlock_stop = GST_DEBUG_FUNCPTR(src_unlock_stop);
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
