/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvof — clean-room GstBaseTransform matching DS 9.1 gst-nvof property
 * names. Two-frame dense flow: HIP 4×4 block-match when the input
 * NvBufSurface is CUDA_DEVICE; CPU Farneback (preset=2) or block-match
 * otherwise. Attaches NvDsOpticalFlowMeta (NVDS_OPTICAL_FLOW_META).
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvof.h"
#include "of_cpu.h"
#include "of_hip.h"
#include "of_meta.h"

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#define DEFAULT_GPU_ID 0
#define DEFAULT_POOL_SIZE 7
#define DEFAULT_PRESET 0
#define DEFAULT_GRID 0

#define FORMATS "NV12, RGBA"

struct _GstNvOf {
    GstBaseTransform parent;
    guint gpu_id;
    gboolean dump_of_meta;
    guint preset_level;
    guint pool_size;
    guint grid_size;
    GstVideoInfo info;
    uint8_t *prev_gray;
    int prev_w;
    int prev_h;
    uint8_t *prev_gray_hip;
    int hip_w;
    int hip_h;
    unsigned long frame_num;
};

enum {
    PROP_0,
    PROP_GPU_DEVICE_ID,
    PROP_DUMP_OF_META,
    PROP_PRESET_LEVEL,
    PROP_POOL_SIZE,
    PROP_GRID_SIZE
};

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

G_DEFINE_TYPE(GstNvOf, gst_nvof, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvof_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvof_debug);

static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static NvBufSurface *peek_surface(GstBuffer *buf)
{
    NvBufSurface *s;
    if (!buf)
        return NULL;
    s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark());
    if (s)
        return s;
    if (gst_buffer_n_memory(buf) != 1)
        return NULL;
    {
        GstMemory *mem = gst_buffer_peek_memory(buf, 0);
        gsize sz = mem ? gst_memory_get_sizes(mem, NULL, NULL) : 0;
        GstMapInfo map = GST_MAP_INFO_INIT;
        if (sz != sizeof(NvBufSurface))
            return NULL;
        if (!gst_buffer_map(buf, &map, GST_MAP_READ))
            return NULL;
        s = (map.size == sizeof(NvBufSurface)) ? (NvBufSurface *)map.data : NULL;
        gst_buffer_unmap(buf, &map);
    }
    return s;
}

static void dump_of(const NvDsOpticalFlowMeta *of)
{
    char name[64];
    FILE *fp;
    gsize n;
    if (!of || !of->data)
        return;
    snprintf(name, sizeof name, "nvof_%lu.bin", of->frame_num);
    fp = fopen(name, "wb");
    if (!fp)
        return;
    n = (gsize)of->rows * (gsize)of->cols;
    if (n)
        fwrite(of->data, of->mv_size ? of->mv_size : sizeof(NvOFFlowVector), n, fp);
    fclose(fp);
}

static void gst_nvof_set_property(GObject *obj, guint prop_id, const GValue *value,
                                  GParamSpec *pspec)
{
    GstNvOf *self = GST_NVOF(obj);
    switch (prop_id) {
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_DUMP_OF_META:
            self->dump_of_meta = g_value_get_boolean(value);
            break;
        case PROP_PRESET_LEVEL:
            self->preset_level = g_value_get_uint(value);
            break;
        case PROP_POOL_SIZE:
            self->pool_size = g_value_get_uint(value);
            break;
        case PROP_GRID_SIZE:
            self->grid_size = g_value_get_uint(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvof_get_property(GObject *obj, guint prop_id, GValue *value, GParamSpec *pspec)
{
    GstNvOf *self = GST_NVOF(obj);
    switch (prop_id) {
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_DUMP_OF_META:
            g_value_set_boolean(value, self->dump_of_meta);
            break;
        case PROP_PRESET_LEVEL:
            g_value_set_uint(value, self->preset_level);
            break;
        case PROP_POOL_SIZE:
            g_value_set_uint(value, self->pool_size);
            break;
        case PROP_GRID_SIZE:
            g_value_set_uint(value, self->grid_size);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvof_finalize(GObject *obj)
{
    GstNvOf *self = GST_NVOF(obj);
    g_free(self->prev_gray);
    self->prev_gray = NULL;
    gst_nv_of_hip_free(&self->prev_gray_hip);
    G_OBJECT_CLASS(gst_nvof_parent_class)->finalize(obj);
}

static gboolean gst_nvof_set_caps(GstBaseTransform *base, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvOf *self = GST_NVOF(base);
    (void)outcaps;
    if (!gst_video_info_from_caps(&self->info, incaps))
        return FALSE;
    gst_base_transform_set_in_place(base, TRUE);
    gst_base_transform_set_passthrough(base, FALSE);
    g_free(self->prev_gray);
    self->prev_gray = NULL;
    self->prev_w = 0;
    self->prev_h = 0;
    gst_nv_of_hip_free(&self->prev_gray_hip);
    self->hip_w = 0;
    self->hip_h = 0;
    return TRUE;
}

static gboolean gst_nvof_get_unit_size(GstBaseTransform *base, GstCaps *caps, gsize *size)
{
    GstVideoInfo info;
    (void)base;
    if (!caps || !size || !gst_video_info_from_caps(&info, caps))
        return FALSE;
    *size = GST_VIDEO_INFO_SIZE(&info);
    return TRUE;
}

static GstFlowReturn gst_nvof_transform_ip(GstBaseTransform *base, GstBuffer *buf)
{
    GstNvOf *self = GST_NVOF(base);
    int w = (int)GST_VIDEO_INFO_WIDTH(&self->info);
    int h = (int)GST_VIDEO_INFO_HEIGHT(&self->info);
    unsigned cols, rows;
    NvDsOpticalFlowMeta *of;
    NvBufSurface *surf;
    gboolean hip_ok = FALSE;
    int preset = (int)self->preset_level;

    if (w < OF_GRID_PX || h < OF_GRID_PX)
        return GST_FLOW_OK;
    cols = (unsigned)(w / OF_GRID_PX);
    rows = (unsigned)(h / OF_GRID_PX);
    of = of_meta_new(rows, cols, self->frame_num++);
    if (!of)
        return GST_FLOW_ERROR;

    surf = peek_surface(buf);
    if (surf && surf->memType == NVBUF_MEM_CUDA_DEVICE && gst_nv_of_hip_available())
        hip_ok = gst_nv_of_hip_flow(surf, 0, self->gpu_id, preset, &self->prev_gray_hip,
                                    &self->hip_w, &self->hip_h, (NvOFFlowVector *)of->data,
                                    (unsigned int *)of->cost, rows, cols);

    if (!hip_ok) {
        GstVideoFrame f;
        const uint8_t *src = NULL;
        int spitch = 0, sw = w, sh = h;
        uint8_t *gray;
        int gpitch = w;
        gboolean nv12 = GST_VIDEO_INFO_FORMAT(&self->info) == GST_VIDEO_FORMAT_NV12;
        gray = g_malloc((gsize)w * (gsize)h);
        if (!gray) {
            of_meta_free(of);
            return GST_FLOW_ERROR;
        }
        if (surf && surf->surfaceList) {
            if (NvBufSurfaceMap(surf, 0, -1, NVBUF_MAP_READ) != 0) {
                g_free(gray);
                of_meta_free(of);
                return GST_FLOW_ERROR;
            }
            src = (const uint8_t *)surf->surfaceList[0].mappedAddr.addr[0];
            spitch = (int)surf->surfaceList[0].planeParams.pitch[0];
            sw = (int)surf->surfaceList[0].width;
            sh = (int)surf->surfaceList[0].height;
            nv12 = surf->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_NV12;
            if (src) {
                if (nv12)
                    of_gray_nv12(src, sw, sh, spitch, gray, gpitch);
                else
                    of_gray_rgba(src, sw, sh, spitch, gray, gpitch);
            }
            NvBufSurfaceUnMap(surf, 0, -1);
        }
        else {
            if (!gst_video_frame_map(&f, &self->info, buf, GST_MAP_READ)) {
                g_free(gray);
                of_meta_free(of);
                return GST_FLOW_ERROR;
            }
            src = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
            spitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
            sw = (int)GST_VIDEO_FRAME_WIDTH(&f);
            sh = (int)GST_VIDEO_FRAME_HEIGHT(&f);
            if (src) {
                if (nv12)
                    of_gray_nv12(src, sw, sh, spitch, gray, gpitch);
                else
                    of_gray_rgba(src, sw, sh, spitch, gray, gpitch);
            }
            gst_video_frame_unmap(&f);
        }
        if (!self->prev_gray || self->prev_w != w || self->prev_h != h) {
            g_free(self->prev_gray);
            self->prev_gray = gray;
            self->prev_w = w;
            self->prev_h = h;
        }
        else {
            of_flow_cpu(self->prev_gray, gray, w, h, gpitch, preset, (NvOFFlowVector *)of->data,
                        (unsigned int *)of->cost, rows, cols);
            g_free(self->prev_gray);
            self->prev_gray = gray;
        }
    }

    if (self->dump_of_meta)
        dump_of(of);
    of_meta_attach(buf, of);
    return GST_FLOW_OK;
}

static void gst_nvof_class_init(GstNvOfClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvof_debug, "nvof", 0, "nvof");

    gobject_class->set_property = gst_nvof_set_property;
    gobject_class->get_property = gst_nvof_get_property;
    gobject_class->finalize = gst_nvof_finalize;

    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint("gpu-id", "gpu-id", "GPU device ID", 0, G_MAXUINT, DEFAULT_GPU_ID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_DUMP_OF_META,
        g_param_spec_boolean("dump-of-meta", "dump-of-meta",
                             "Dump optical flow map vector into a .bin file", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_PRESET_LEVEL,
        g_param_spec_uint("preset-level", "preset-level", "0 FAST, 1 MEDIUM, 2 SLOW (Farneback)", 0,
                          2, DEFAULT_PRESET,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_POOL_SIZE,
        g_param_spec_uint("pool-size", "pool-size", "Internal motion-vector buffer pool size", 1,
                          G_MAXUINT, DEFAULT_POOL_SIZE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_GRID_SIZE,
        g_param_spec_uint("grid-size", "grid-size", "Flow vector block size (0 = 4x4)", 0, 4,
                          DEFAULT_GRID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));

    gst_element_class_set_static_metadata(element_class, "nvof", "Filter/Video",
                                          "DeepStream-compatible dense optical flow",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    trans->set_caps = GST_DEBUG_FUNCPTR(gst_nvof_set_caps);
    trans->transform_ip = GST_DEBUG_FUNCPTR(gst_nvof_transform_ip);
    trans->get_unit_size = GST_DEBUG_FUNCPTR(gst_nvof_get_unit_size);
    trans->passthrough_on_same_caps = FALSE;
}

static void gst_nvof_init(GstNvOf *self)
{
    self->gpu_id = DEFAULT_GPU_ID;
    self->dump_of_meta = FALSE;
    self->preset_level = DEFAULT_PRESET;
    self->pool_size = DEFAULT_POOL_SIZE;
    self->grid_size = DEFAULT_GRID;
    self->prev_gray = NULL;
    self->prev_w = 0;
    self->prev_h = 0;
    self->prev_gray_hip = NULL;
    self->hip_w = 0;
    self->hip_h = 0;
    self->frame_num = 0;
    gst_video_info_init(&self->info);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvof_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvof", GST_RANK_PRIMARY, GST_TYPE_NVOF);
}
