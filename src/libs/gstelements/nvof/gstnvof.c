/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvof — clean-room GstBaseTransform matching DS 9.1 gst-nvof property
 * names. Two-frame dense flow: HIP block-match when the input
 * NvBufSurface is CUDA_DEVICE; CPU Farneback (preset=2) or block-match
 * otherwise. grid-size 1 and 2 are 1×1 and 2×2; every other value is 4×4.
 * Attaches NvDsOpticalFlowMeta (NVDS_OPTICAL_FLOW_META).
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
#include "nvdsmeta.h"

#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#define DEFAULT_GPU_ID 0
#define DEFAULT_POOL_SIZE 7
#define DEFAULT_PRESET 0
#define DEFAULT_GRID 0

#define FORMATS "NV12, RGBA"

typedef struct {
    uint8_t *prev_gray;
    int prev_w;
    int prev_h;
    uint8_t *prev_gray_hip;
    int hip_w;
    int hip_h;
    unsigned long frame_num;
} OfSourceState;

struct _GstNvOf {
    GstBaseTransform parent;
    guint gpu_id;
    gboolean dump_of_meta;
    guint preset_level;
    guint pool_size;
    guint grid_size;
    GstVideoInfo info;
    GHashTable *sources;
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
    g_hash_table_unref(self->sources);
    G_OBJECT_CLASS(gst_nvof_parent_class)->finalize(obj);
}

static void of_source_free(gpointer data)
{
    OfSourceState *state = data;
    g_free(state->prev_gray);
    gst_nv_of_hip_free(&state->prev_gray_hip);
    g_free(state);
}

static OfSourceState *of_source_get(GstNvOf *self, guint source_id)
{
    gpointer key = GUINT_TO_POINTER(source_id);
    OfSourceState *state = g_hash_table_lookup(self->sources, key);
    if (!state) {
        state = g_new0(OfSourceState, 1);
        g_hash_table_insert(self->sources, key, state);
    }
    return state;
}

static gboolean gst_nvof_set_caps(GstBaseTransform *base, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvOf *self = GST_NVOF(base);
    (void)outcaps;
    if (!gst_video_info_from_caps(&self->info, incaps))
        return FALSE;
    gst_base_transform_set_in_place(base, TRUE);
    gst_base_transform_set_passthrough(base, FALSE);
    g_hash_table_remove_all(self->sources);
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

/* 0, 3, 4, and any other value that is not 1 or 2 stay on the 4px grid. */
static int of_grid_px(guint grid_size)
{
    if (grid_size == 1)
        return 1;
    if (grid_size == 2)
        return 2;
    return OF_GRID_PX;
}

static gboolean compute_flow(GstNvOf *self, GstBuffer *buf, NvBufSurface *surf, guint slot,
                             OfSourceState *state, NvDsOpticalFlowMeta *of, int grid_px)
{
    int w = (int)GST_VIDEO_INFO_WIDTH(&self->info);
    int h = (int)GST_VIDEO_INFO_HEIGHT(&self->info);
    gboolean hip_ok = FALSE;
    int preset = (int)self->preset_level;

    if (surf &&
        (!surf->surfaceList || slot >= surf->batchSize || slot >= surf->numFilled ||
         surf->surfaceList[slot].width != (guint)w || surf->surfaceList[slot].height != (guint)h))
        return FALSE;
    if (surf && surf->memType == NVBUF_MEM_CUDA_DEVICE && gst_nv_of_hip_available())
        hip_ok = gst_nv_of_hip_flow(surf, slot, self->gpu_id, preset, &state->prev_gray_hip,
                                    &state->hip_w, &state->hip_h, (NvOFFlowVector *)of->data,
                                    (unsigned int *)of->cost, of->rows, of->cols, grid_px);

    if (hip_ok) {
        g_clear_pointer(&state->prev_gray, g_free);
        state->prev_w = 0;
        state->prev_h = 0;
    }
    else {
        GstVideoFrame f;
        const uint8_t *src = NULL;
        int spitch = 0;
        uint8_t *gray;
        int gpitch = w;
        gboolean nv12 = GST_VIDEO_INFO_FORMAT(&self->info) == GST_VIDEO_FORMAT_NV12;
        gst_nv_of_hip_free(&state->prev_gray_hip);
        state->hip_w = 0;
        state->hip_h = 0;
        gray = g_malloc((gsize)w * (gsize)h);
        if (!gray)
            return FALSE;
        if (surf && surf->surfaceList) {
            if (NvBufSurfaceMap(surf, (int)slot, -1, NVBUF_MAP_READ) != 0) {
                g_free(gray);
                return FALSE;
            }
            src = (const uint8_t *)surf->surfaceList[slot].mappedAddr.addr[0];
            spitch = (int)surf->surfaceList[slot].planeParams.pitch[0];
            nv12 = surf->surfaceList[slot].colorFormat == NVBUF_COLOR_FORMAT_NV12;
            if (src) {
                if (nv12)
                    of_gray_nv12(src, w, h, spitch, gray, gpitch);
                else
                    of_gray_rgba(src, w, h, spitch, gray, gpitch);
            }
            NvBufSurfaceUnMap(surf, (int)slot, -1);
        }
        else {
            if (!gst_video_frame_map(&f, &self->info, buf, GST_MAP_READ)) {
                g_free(gray);
                return FALSE;
            }
            src = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
            spitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
            if (src) {
                if (nv12)
                    of_gray_nv12(src, w, h, spitch, gray, gpitch);
                else
                    of_gray_rgba(src, w, h, spitch, gray, gpitch);
            }
            gst_video_frame_unmap(&f);
        }
        if (!src) {
            g_free(gray);
            return FALSE;
        }
        if (!state->prev_gray || state->prev_w != w || state->prev_h != h) {
            g_free(state->prev_gray);
            state->prev_gray = gray;
            state->prev_w = w;
            state->prev_h = h;
        }
        else {
            of_flow_cpu(state->prev_gray, gray, w, h, gpitch, preset, (NvOFFlowVector *)of->data,
                        (unsigned int *)of->cost, of->rows, of->cols, grid_px);
            g_free(state->prev_gray);
            state->prev_gray = gray;
        }
    }
    return TRUE;
}

static GstFlowReturn gst_nvof_transform_ip(GstBaseTransform *base, GstBuffer *buf)
{
    GstNvOf *self = GST_NVOF(base);
    int w = (int)GST_VIDEO_INFO_WIDTH(&self->info);
    int h = (int)GST_VIDEO_INFO_HEIGHT(&self->info);
    NvBufSurface *surf = peek_surface(buf);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    GList *fl;
    gboolean first = TRUE;

    int grid_px = of_grid_px(self->grid_size);

    if (w < grid_px || h < grid_px)
        return GST_FLOW_OK;
    if (batch && batch->frame_meta_list) {
        if (!surf && batch->frame_meta_list->next)
            return GST_FLOW_ERROR;
        for (fl = batch->frame_meta_list; fl; fl = fl->next) {
            NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
            OfSourceState *state;
            NvDsOpticalFlowMeta *of;
            unsigned long frame_num;
            if (!frame)
                continue;
            state = of_source_get(self, frame->source_id);
            frame_num = frame->frame_num >= 0 ? (unsigned long)frame->frame_num : state->frame_num;
            state->frame_num = frame_num + 1;
            of = of_meta_new((unsigned)(h / grid_px), (unsigned)(w / grid_px), frame_num);
            if (!of || !compute_flow(self, buf, surf, frame->batch_id, state, of, grid_px)) {
                of_meta_free(of);
                return GST_FLOW_ERROR;
            }
            if (self->dump_of_meta)
                dump_of(of);
            if (first) {
                of_meta_attach(buf, of);
                first = FALSE;
            }
            else {
                of_meta_attach_frame(batch, frame, of);
            }
        }
        return GST_FLOW_OK;
    }
    {
        OfSourceState *state = of_source_get(self, 0);
        NvDsOpticalFlowMeta *of =
            of_meta_new((unsigned)(h / grid_px), (unsigned)(w / grid_px), state->frame_num++);
        if (!of || !compute_flow(self, buf, surf, 0, state, of, grid_px)) {
            of_meta_free(of);
            return GST_FLOW_ERROR;
        }
        if (self->dump_of_meta)
            dump_of(of);
        of_meta_attach(buf, of);
    }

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
    self->sources = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, of_source_free);
    gst_video_info_init(&self->info);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvof_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvof", GST_RANK_PRIMARY, GST_TYPE_NVOF);
}
