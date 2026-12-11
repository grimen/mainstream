/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsxfer — clean-room GstBaseTransform matching the DS 9.1 gst-nvdsxfer
 * table. Copies NvBufSurface / HIP buffers between gpu-id (dest) and the
 * input device (or p2p-gpu-id). Same GPU: hipMemcpy D2D. Peer: hipMemcpyPeer.
 * Host↔device: hipMemcpy H2D/D2H. No format convert/scale.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsxfer.h"

#include <string.h>

#define DEFAULT_GPU_ID 0
#define DEFAULT_P2P_GPU_ID (-1)
#define DEFAULT_BATCH_SIZE 1
#define DEFAULT_POOL_SIZE 4
#define DEFAULT_NVBUF_MEMORY_TYPE 0

#define FORMATS "NV12, I420, RGBA"

struct _GstNvDsXfer {
    GstBaseTransform parent;
    guint gpu_id;
    gint p2p_gpu_id;
    guint batch_size;
    guint buffer_pool_size;
    gint nvbuf_memory_type;
    GstVideoInfo in_info;
    GstVideoInfo out_info;
};

enum {
    PROP_0,
    PROP_GPU_ID,
    PROP_P2P_GPU_ID,
    PROP_BATCH_SIZE,
    PROP_BUFFER_POOL_SIZE,
    PROP_NVBUF_MEMORY_TYPE
};

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                                            "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                                            "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                                            "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                                            "framerate=(fraction)[ 0/1, MAX ]"));

G_DEFINE_TYPE(GstNvDsXfer, gst_nvdsxfer, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvdsxfer_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvdsxfer_debug);

static GType nvbuf_memory_type_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "Default memory allocated, specific to particular platform", "nvbuf-mem-default"},
        {1, "Allocate Pinned/Host cuda memory", "nvbuf-mem-cuda-pinned"},
        {2, "Allocate Device cuda memory", "nvbuf-mem-cuda-device"},
        {3, "Allocate Unified cuda memory", "nvbuf-mem-cuda-unified"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvDsXferBufMemoryType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static NvBufSurfaceColorFormat nv_fmt_from_gst(GstVideoFormat f)
{
    switch (f) {
        case GST_VIDEO_FORMAT_RGBA:
            return NVBUF_COLOR_FORMAT_RGBA;
        case GST_VIDEO_FORMAT_NV12:
            return NVBUF_COLOR_FORMAT_NV12;
        case GST_VIDEO_FORMAT_I420:
            return NVBUF_COLOR_FORMAT_YUV420;
        default:
            return NVBUF_COLOR_FORMAT_INVALID;
    }
}

static NvBufSurfaceMemType mem_from_prop(gint nvbuf_memory_type)
{
    switch (nvbuf_memory_type) {
        case 1:
            return NVBUF_MEM_CUDA_PINNED;
        case 2:
            return NVBUF_MEM_CUDA_DEVICE;
        case 3:
            return NVBUF_MEM_CUDA_UNIFIED;
        default:
            return NVBUF_MEM_CUDA_DEVICE;
    }
}

static NvBufSurface *create_dest(GstNvDsXfer *self, NvBufSurface *src, GstVideoFormat fmt)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    uint32_t batch;
    memset(&p, 0, sizeof(p));
    p.gpuId = self->gpu_id;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mem_from_prop(self->nvbuf_memory_type);
    if (src) {
        p.width = src->surfaceList[0].width;
        p.height = src->surfaceList[0].height;
        p.colorFormat = src->surfaceList[0].colorFormat;
        batch = src->numFilled;
        if (batch > src->batchSize)
            batch = src->batchSize;
    }
    else {
        p.width = (uint32_t)GST_VIDEO_INFO_WIDTH(&self->out_info);
        p.height = (uint32_t)GST_VIDEO_INFO_HEIGHT(&self->out_info);
        p.colorFormat = nv_fmt_from_gst(fmt);
        batch = 1;
    }
    if (batch < 1)
        batch = 1;
    if (p.colorFormat == NVBUF_COLOR_FORMAT_INVALID)
        return NULL;
    if (NvBufSurfaceCreate(&s, batch, &p) == 0 && s)
        return s;
    if (p.memType != NVBUF_MEM_SYSTEM) {
        p.memType = NVBUF_MEM_SYSTEM;
        if (NvBufSurfaceCreate(&s, batch, &p) == 0)
            return s;
    }
    return NULL;
}

static void gst_nvdsxfer_set_property(GObject *obj, guint prop_id, const GValue *value,
                                      GParamSpec *pspec)
{
    GstNvDsXfer *self = GST_NVDSXFER(obj);
    switch (prop_id) {
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_P2P_GPU_ID:
            self->p2p_gpu_id = g_value_get_int(value);
            break;
        case PROP_BATCH_SIZE:
            self->batch_size = g_value_get_uint(value);
            if (self->batch_size < 1)
                self->batch_size = 1;
            break;
        case PROP_BUFFER_POOL_SIZE: {
            guint v = g_value_get_uint(value);
            if (v < 2)
                v = 2;
            if (v > 16)
                v = 16;
            self->buffer_pool_size = v;
            break;
        }
        case PROP_NVBUF_MEMORY_TYPE:
            self->nvbuf_memory_type = g_value_get_enum(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvdsxfer_get_property(GObject *obj, guint prop_id, GValue *value, GParamSpec *pspec)
{
    GstNvDsXfer *self = GST_NVDSXFER(obj);
    switch (prop_id) {
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_P2P_GPU_ID:
            g_value_set_int(value, self->p2p_gpu_id);
            break;
        case PROP_BATCH_SIZE:
            g_value_set_uint(value, self->batch_size);
            break;
        case PROP_BUFFER_POOL_SIZE:
            g_value_set_uint(value, self->buffer_pool_size);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            g_value_set_enum(value, self->nvbuf_memory_type);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static gboolean gst_nvdsxfer_set_caps(GstBaseTransform *base, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvDsXfer *self = GST_NVDSXFER(base);
    if (!gst_video_info_from_caps(&self->in_info, incaps))
        return FALSE;
    if (!gst_video_info_from_caps(&self->out_info, outcaps))
        return FALSE;
    gst_base_transform_set_passthrough(base, FALSE);
    gst_base_transform_set_in_place(base, FALSE);
    return TRUE;
}

/* One buffer in, one frame out. The input is either a raw frame or a DS
 * batch whose memory is the NvBufSurface itself (sizeof(NvBufSurface), as
 * nvstreammux emits), so the output size must not scale with the input. */
static gboolean gst_nvdsxfer_transform_size(GstBaseTransform *base, GstPadDirection direction,
                                            GstCaps *caps, gsize size, GstCaps *othercaps,
                                            gsize *othersize)
{
    GstVideoInfo info;
    (void)base;
    (void)direction;
    (void)caps;
    (void)size;
    if (!othercaps || !othersize || !gst_video_info_from_caps(&info, othercaps))
        return FALSE;
    *othersize = GST_VIDEO_INFO_SIZE(&info);
    return TRUE;
}

static GstCaps *gst_nvdsxfer_transform_caps(GstBaseTransform *base, GstPadDirection direction,
                                            GstCaps *caps, GstCaps *filter)
{
    GstCaps *ret;
    (void)base;
    (void)direction;
    ret = caps ? gst_caps_copy(caps) : gst_caps_new_any();
    if (filter) {
        GstCaps *f = gst_caps_intersect(ret, filter);
        gst_caps_unref(ret);
        ret = f;
    }
    return ret;
}

static GstFlowReturn gst_nvdsxfer_transform(GstBaseTransform *base, GstBuffer *inbuf,
                                            GstBuffer *outbuf)
{
    GstNvDsXfer *self = GST_NVDSXFER(base);
    NvBufSurface *in_s = gst_nv_xfer_peek_surface(inbuf);
    NvBufSurface *out_s;
    GstVideoFormat fmt = GST_VIDEO_INFO_FORMAT(&self->out_info);

    if (in_s) {
        /* batch-size is the "Maximum number of buffers in a batch" (Gst-nvdsxfer
         * property table): a larger batch is an error, not cut to fit. */
        guint filled = in_s->numFilled < in_s->batchSize ? in_s->numFilled : in_s->batchSize;
        if (filled > self->batch_size) {
            GST_ELEMENT_ERROR(
                self, STREAM, FAILED,
                ("batch of %u buffers exceeds batch-size %u", filled, self->batch_size), (NULL));
            return GST_FLOW_ERROR;
        }
    }
    out_s = create_dest(self, in_s, fmt);
    if (!out_s)
        return GST_FLOW_ERROR;
    if (in_s) {
        if (!gst_nv_xfer_copy_surface(in_s, out_s, self->p2p_gpu_id)) {
            NvBufSurfaceDestroy(out_s);
            return GST_FLOW_ERROR;
        }
    }
    else {
        GstVideoFrame in_f, out_f;
        if (!gst_video_frame_map(&in_f, &self->in_info, inbuf, GST_MAP_READ)) {
            NvBufSurfaceDestroy(out_s);
            return GST_FLOW_ERROR;
        }
        if (!gst_video_frame_map(&out_f, &self->out_info, outbuf, GST_MAP_WRITE)) {
            gst_video_frame_unmap(&in_f);
            NvBufSurfaceDestroy(out_s);
            return GST_FLOW_ERROR;
        }
        {
            guint p, y;
            for (p = 0; p < GST_VIDEO_FRAME_N_PLANES(&in_f) && p < GST_VIDEO_FRAME_N_PLANES(&out_f);
                 p++) {
                guint8 *s = GST_VIDEO_FRAME_PLANE_DATA(&in_f, p);
                guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(&out_f, p);
                gint ss = GST_VIDEO_FRAME_PLANE_STRIDE(&in_f, p);
                gint ds = GST_VIDEO_FRAME_PLANE_STRIDE(&out_f, p);
                gint rows = GST_VIDEO_FRAME_COMP_HEIGHT(&in_f, p);
                gint w = GST_VIDEO_FRAME_COMP_WIDTH(&in_f, p) *
                         (gint)GST_VIDEO_FRAME_COMP_PSTRIDE(&in_f, p);
                if (w > ds)
                    w = ds;
                for (y = 0; y < (guint)rows; y++)
                    memcpy(d + y * ds, s + y * ss, (size_t)w);
            }
        }
        gst_video_frame_unmap(&in_f);
        gst_video_frame_unmap(&out_f);
        /* One filled frame. Every memory type is filled: system, pinned and
         * unified map to host memory, device memory is copied by the map. */
        out_s->numFilled = 1;
        {
            GstVideoFrame tmp;
            if (gst_video_frame_map(&tmp, &self->out_info, outbuf, GST_MAP_READ)) {
                if (NvBufSurfaceMap(out_s, 0, -1, NVBUF_MAP_WRITE) == 0) {
                    guint p;
                    for (p = 0; p < out_s->surfaceList[0].planeParams.num_planes &&
                                p < GST_VIDEO_FRAME_N_PLANES(&tmp);
                         p++) {
                        guint8 *s = GST_VIDEO_FRAME_PLANE_DATA(&tmp, p);
                        guint8 *d = out_s->surfaceList[0].mappedAddr.addr[p];
                        guint y, rows = out_s->surfaceList[0].planeParams.height[p];
                        guint bytes = out_s->surfaceList[0].planeParams.width[p] *
                                      out_s->surfaceList[0].planeParams.bytesPerPix[p];
                        gint ss = GST_VIDEO_FRAME_PLANE_STRIDE(&tmp, p);
                        if (d && s) {
                            for (y = 0; y < rows; y++)
                                memcpy(d + y * out_s->surfaceList[0].planeParams.pitch[p],
                                       s + y * ss, bytes);
                        }
                    }
                    NvBufSurfaceUnMap(out_s, 0, -1);
                    NvBufSurfaceSyncForDevice(out_s, 0, -1);
                }
                gst_video_frame_unmap(&tmp);
            }
        }
    }
    gst_nv_xfer_attach_surface(outbuf, out_s);
    return GST_FLOW_OK;
}

static void gst_nvdsxfer_class_init(GstNvDsXferClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvdsxfer_debug, "nvdsxfer", 0, "nvdsxfer");

    gobject_class->set_property = gst_nvdsxfer_set_property;
    gobject_class->get_property = gst_nvdsxfer_get_property;

    g_object_class_install_property(
        gobject_class, PROP_GPU_ID,
        g_param_spec_uint("gpu-id", "gpu-id", "Set GPU Device ID (destination)", 0, G_MAXUINT,
                          DEFAULT_GPU_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_P2P_GPU_ID,
        g_param_spec_int("p2p-gpu-id", "p2p-gpu-id",
                         "Set P2P GPU ID to enable P2P access. Default P2P access disabled.", -1,
                         1024, DEFAULT_P2P_GPU_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_BATCH_SIZE,
                                    g_param_spec_uint("batch-size", "batch-size",
                                                      "Maximum number of buffers in a batch", 0,
                                                      G_MAXUINT, DEFAULT_BATCH_SIZE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_BUFFER_POOL_SIZE,
                                    g_param_spec_uint("buffer-pool-size", "buffer-pool-size",
                                                      "Maximum number of buffers in internal pool",
                                                      2, 16, DEFAULT_POOL_SIZE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_NVBUF_MEMORY_TYPE,
        g_param_spec_enum("nvbuf-memory-type", "nvbuf-memory-type",
                          "Type of NvBufSurface Memory to be allocated for output buffers",
                          nvbuf_memory_type_get_type(), DEFAULT_NVBUF_MEMORY_TYPE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_set_static_metadata(element_class, "NvDsXfer", "Filter/Video",
                                          "DeepStream-compatible HIP peer / D2D NvBufSurface copy",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    trans->set_caps = GST_DEBUG_FUNCPTR(gst_nvdsxfer_set_caps);
    trans->transform_caps = GST_DEBUG_FUNCPTR(gst_nvdsxfer_transform_caps);
    trans->transform = GST_DEBUG_FUNCPTR(gst_nvdsxfer_transform);
    trans->transform_size = GST_DEBUG_FUNCPTR(gst_nvdsxfer_transform_size);
    trans->passthrough_on_same_caps = FALSE;
}

static void gst_nvdsxfer_init(GstNvDsXfer *self)
{
    self->gpu_id = DEFAULT_GPU_ID;
    self->p2p_gpu_id = DEFAULT_P2P_GPU_ID;
    self->batch_size = DEFAULT_BATCH_SIZE;
    self->buffer_pool_size = DEFAULT_POOL_SIZE;
    self->nvbuf_memory_type = DEFAULT_NVBUF_MEMORY_TYPE;
    gst_video_info_init(&self->in_info);
    gst_video_info_init(&self->out_info);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvdsxfer_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdsxfer", GST_RANK_PRIMARY, GST_TYPE_NVDSXFER);
}
