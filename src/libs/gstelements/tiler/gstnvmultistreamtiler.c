/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultistreamtiler — clean-room GstBaseTransform matching the DS 9.1
 * gst-nvmultistreamtiler property names. Batched NvDsBatchMeta + NvBufSurface
 * input is composited into a rows×columns grid of width×height.
 * compute-hw 0 defers to nvbuf-memory-type (0/2 HIP when the input is
 * CUDA_DEVICE, else host). compute-hw 1 is HIP for a CUDA_DEVICE input and
 * does not fall back. compute-hw 2 (VIC) is the host blit: no VIC here.
 * The HIP path composes the whole batch into a reused device output surface
 * in one launch, as DeepStream composites into an NVMM output surface. A
 * memory:NVMM peer receives that surface as the buffer, with no host copy.
 * memory:NVMM is the preferred src caps, as DeepStream's tiler emits it, so a
 * peer that takes both (nvdsosd draws on NVMM surfaces) gets the surface; a
 * system-memory peer gets the frame downloaded once.
 * mainstream patch (patches/tiler-square-seq-grid.patch): expose and honor square-seq-grid for
 * upstream apps.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvmultistreamtiler.h"
#include "tiler_blit.h"
#include "tiler_hip.h"
#include "tiler_output.h"

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <stdint.h>
#include <string.h>

#define DEFAULT_ROWS 1
#define DEFAULT_COLUMNS 1
#define DEFAULT_WIDTH 1280
#define DEFAULT_HEIGHT 720
#define DEFAULT_GPU_ID 0
#define DEFAULT_SHOW_SOURCE (-1)
#define DEFAULT_NVBUF_MEMORY_TYPE 0

#define FORMATS "NV12, RGBA"

/* Same layout as the sample's CustomTile / CustomTileConfig. transfer-none:
 * the caller keeps the allocation alive for as long as the property is set. */
typedef struct {
    uint32_t sourceId;
    float x;
    float y;
    float width;
    float height;
} NvDsTilerCustomTile;

typedef struct {
    NvDsTilerCustomTile *tiles;
    uint32_t length;
} NvDsTilerCustomTileConfig;

struct _GstNvMultiStreamTiler {
    GstBaseTransform parent;
    guint rows;
    guint columns;
    guint width;
    guint height;
    guint gpu_id;
    gint show_source;
    gint nvbuf_memory_type;
    guint compute_hw;
    gboolean square_seq_grid;
    guint source_count;
    const NvDsTilerCustomTileConfig *custom;
    GstVideoInfo in_info;
    GstVideoInfo out_info;
    gboolean out_nvmm;
    GstNvTilerSurfacePool out_pool;
    GstNvTilerPlacement *plan;
    guint plan_cap;
};

enum {
    PROP_0,
    PROP_ROWS,
    PROP_COLUMNS,
    PROP_WIDTH,
    PROP_HEIGHT,
    PROP_GPU_ID,
    PROP_SHOW_SOURCE,
    PROP_NVBUF_MEMORY_TYPE,
    PROP_COMPUTE_HW,
    PROP_SQUARE_SEQ_GRID,
    PROP_CUSTOM_TILE_CONFIG
};

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

/* memory:NVMM first: see transform_caps. */
static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

G_DEFINE_TYPE(GstNvMultiStreamTiler, gst_nvmultistreamtiler, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvmultistreamtiler_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvmultistreamtiler_debug);

static GType nvbuf_memory_type_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "Default memory (cuda-device on dGPU)", "nvbuf-mem-default"},
        {1, "Pinned/Host CUDA memory", "nvbuf-mem-cuda-pinned"},
        {2, "Device CUDA memory", "nvbuf-mem-cuda-device"},
        {3, "Unified CUDA memory", "nvbuf-mem-cuda-unified"},
        {4, "Surface array memory (Jetson)", "nvbuf-mem-surface-array"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvTilerBufMemoryType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static void grid_shape(const GstNvMultiStreamTiler *self, guint *cols, guint *rows)
{
    if (self->square_seq_grid && self->source_count) {
        guint square_rows = 1;
        while ((square_rows + 1) * (square_rows + 1) <= self->source_count)
            square_rows++;
        *rows = square_rows;
        *cols = (self->source_count + square_rows - 1) / square_rows;
        return;
    }
    *cols = self->columns ? self->columns : 1;
    *rows = self->rows ? self->rows : 1;
}

static void tile_geom(const GstNvMultiStreamTiler *self, guint tile_index, gint *ox, gint *oy,
                      gint *tw, gint *th)
{
    guint cols, rows;
    grid_shape(self, &cols, &rows);
    guint col, row;
    *tw = (gint)(self->width / cols);
    *th = (gint)(self->height / rows);
    if (*tw < 1)
        *tw = 1;
    if (*th < 1)
        *th = 1;
    if (self->show_source >= 0) {
        *ox = 0;
        *oy = 0;
        *tw = (gint)self->width;
        *th = (gint)self->height;
        return;
    }
    col = tile_index % cols;
    row = tile_index / cols;
    *ox = (gint)(col * (guint)*tw);
    *oy = (gint)(row * (guint)*th);
}

/* 1 = draw, 0 = leave the cleared background, -1 = the custom tile is invalid.
 * Normalized rounding matches custom_tiler_tile_pixels(). */
static int custom_pixels(const GstNvMultiStreamTiler *self, const NvDsTilerCustomTile *tile,
                         gint *ox, gint *oy, gint *tw, gint *th)
{
    double oxd, oyd, twd, thd;
    if (!(tile->x == tile->x && tile->y == tile->y && tile->width == tile->width &&
          tile->height == tile->height))
        return 0;
    if (tile->x < 0.f || tile->y < 0.f || tile->width <= 0.f || tile->height <= 0.f)
        return 0;
    if ((double)tile->x + (double)tile->width > 1.001 ||
        (double)tile->y + (double)tile->height > 1.001)
        return 0;
    oxd = (double)tile->x * (double)self->width;
    oyd = (double)tile->y * (double)self->height;
    twd = (double)tile->width * (double)self->width;
    thd = (double)tile->height * (double)self->height;
    if (oxd > 2147483647.0 || oyd > 2147483647.0 || twd > 2147483647.0 || thd > 2147483647.0)
        return 0;
    *ox = (gint)(oxd + 0.5);
    *oy = (gint)(oyd + 0.5);
    *tw = (gint)(twd + 0.5);
    *th = (gint)(thd + 0.5);
    if (*ox < 0 || *oy < 0 || *tw < 1 || *th < 1)
        return 0;
    if ((guint)*ox > self->width || (guint)*oy > self->height)
        return 0;
    if ((guint)(*ox + *tw) > self->width)
        *tw = (gint)self->width - *ox;
    if ((guint)(*oy + *th) > self->height)
        *th = (gint)self->height - *oy;
    return *tw >= 1 && *th >= 1;
}

static int resolve_tile(const GstNvMultiStreamTiler *self, guint source_id, gint *ox, gint *oy,
                        gint *tw, gint *th)
{
    if (self->show_source >= 0 && (gint)source_id != self->show_source)
        return 0;
    if (self->custom && self->custom->tiles && self->custom->length) {
        const NvDsTilerCustomTile *hit = NULL;
        for (uint32_t i = 0; i < self->custom->length; i++) {
            if (self->custom->tiles[i].sourceId == source_id) {
                hit = &self->custom->tiles[i];
                break;
            }
        }
        if (!hit)
            return 0;
        if (!custom_pixels(self, hit, ox, oy, tw, th))
            return -1;
        return 1;
    }
    {
        guint cols, rows;
        grid_shape(self, &cols, &rows);
        guint tiles = rows * cols;
        if (self->show_source < 0 && source_id >= tiles)
            return 0;
    }
    tile_geom(self, source_id, ox, oy, tw, th);
    return 1;
}

static guint tile_id_for_slot(NvDsBatchMeta *bm, guint slot)
{
    if (!bm)
        return slot;
    for (NvDsFrameMetaList *fl = bm->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        if (fm && fm->batch_id == slot)
            return fm->source_id;
    }
    return slot;
}

static void scale_rect(NvOSD_RectParams *r, gfloat sx, gfloat sy, gfloat ox, gfloat oy)
{
    r->left = r->left * sx + ox;
    r->top = r->top * sy + oy;
    r->width *= sx;
    r->height *= sy;
}

static void transform_batch_meta(GstNvMultiStreamTiler *self, NvDsBatchMeta *batch)
{
    nvds_acquire_meta_lock(batch);
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        gint ox, oy, tw, th;
        gfloat sx, sy;
        guint pw, ph;
        if (!fm)
            continue;
        if (resolve_tile(self, fm->source_id, &ox, &oy, &tw, &th) <= 0)
            continue;
        pw = fm->pipeline_width ? fm->pipeline_width : 1;
        ph = fm->pipeline_height ? fm->pipeline_height : 1;
        sx = (gfloat)tw / (gfloat)pw;
        sy = (gfloat)th / (gfloat)ph;
        for (NvDsObjectMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            if (!obj)
                continue;
            scale_rect(&obj->rect_params, sx, sy, (gfloat)ox, (gfloat)oy);
            obj->text_params.x_offset = (guint)(obj->text_params.x_offset * sx + (gfloat)ox);
            obj->text_params.y_offset = (guint)(obj->text_params.y_offset * sy + (gfloat)oy);
        }
        fm->pipeline_width = self->width;
        fm->pipeline_height = self->height;
    }
    nvds_release_meta_lock(batch);
}

/* Placements of the filled slots in slot order; numFilled counts the valid
 * buffers (nvbufsurface.h), so 0 tiles none. -1: a custom tile is invalid. */
static gint build_plan(GstNvMultiStreamTiler *self, NvBufSurface *in_s, NvDsBatchMeta *bm)
{
    guint n = in_s->numFilled;
    gint k = 0;
    if (n > in_s->batchSize)
        n = in_s->batchSize;
    if (n > self->plan_cap) {
        self->plan = g_renew(GstNvTilerPlacement, self->plan, n);
        self->plan_cap = n;
    }
    for (guint i = 0; i < n; i++) {
        GstNvTilerPlacement *pl = &self->plan[k];
        int placed =
            resolve_tile(self, tile_id_for_slot(bm, i), &pl->ox, &pl->oy, &pl->tw, &pl->th);
        if (placed < 0)
            return -1;
        if (placed == 0)
            continue;
        pl->slot = i;
        k++;
    }
    return k;
}

static gboolean host_compose(GstNvMultiStreamTiler *self, GstBuffer *inbuf, NvBufSurface *in_s,
                             NvDsBatchMeta *bm, GstVideoFrame *out_f);

/* Host blit of a host-alias batch into a host-alias output surface. */
static gboolean host_compose_surface(GstNvMultiStreamTiler *self, NvBufSurface *in_s,
                                     NvDsBatchMeta *bm, NvBufSurface *dst)
{
    if (NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_WRITE) != 0)
        return FALSE;
    const NvBufSurfaceParams *sp = &dst->surfaceList[0];
    GstVideoFrame out_f;
    memset(&out_f, 0, sizeof(out_f));
    out_f.info = self->out_info;
    for (guint p = 0; p < sp->planeParams.num_planes; p++) {
        out_f.data[p] = sp->mappedAddr.addr[p];
        GST_VIDEO_INFO_PLANE_STRIDE(&out_f.info, p) = (gint)sp->planeParams.pitch[p];
    }
    gboolean ok = host_compose(self, NULL, in_s, bm, &out_f);
    return NvBufSurfaceUnMap(dst, 0, -1) == 0 && ok;
}

/* Composes the batch into a pooled device surface. A system-memory output
 * frame receives one download of it; a memory:NVMM output buffer becomes
 * the surface descriptor. On FALSE outbuf keeps its own memory, so the host
 * blit can still compose into it. */
static gboolean device_compose(GstNvMultiStreamTiler *self, NvBufSurface *in_s, NvDsBatchMeta *bm,
                               GstBuffer *outbuf)
{
    NvBufSurfaceColorFormat cfmt;
    NvBufSurfaceCreateParams p;
    NvBufSurface *dst;
    GstVideoFrame out_f;
    gboolean ok;
    gint n = build_plan(self, in_s, bm);
    if (n < 0)
        return FALSE;
    if (!gst_nv_tiler_format_to_nvbuf(GST_VIDEO_INFO_FORMAT(&self->out_info), &cfmt) ||
        !gst_nv_tiler_output_params(cfmt, self->width, self->height, self->gpu_id, &p))
        return FALSE;
    dst = gst_nv_tiler_pool_acquire(&self->out_pool, &p);
    if (!dst)
        return FALSE;
    if (self->out_nvmm && gst_nv_tiler_is_host_alias(in_s) && gst_nv_tiler_is_host_alias(dst)) {
        ok = host_compose_surface(self, in_s, bm, dst);
    }
    else if (self->out_nvmm) {
        ok = gst_nv_tiler_hip_compose(in_s, self->plan, (guint)n, dst, NULL);
    }
    else {
        ok = gst_video_frame_map(&out_f, &self->out_info, outbuf, GST_MAP_WRITE);
        if (ok) {
            ok = gst_nv_tiler_hip_compose(in_s, self->plan, (guint)n, dst, &out_f);
            gst_video_frame_unmap(&out_f);
        }
    }
    if (!ok) {
        NvBufSurfaceDestroy(dst);
        return FALSE;
    }
    dst->numFilled = 1;
    if (self->out_nvmm)
        return gst_nv_tiler_attach_descriptor(outbuf, dst);
    gst_nv_tiler_attach_surface(outbuf, dst);
    return TRUE;
}

static gboolean host_compose(GstNvMultiStreamTiler *self, GstBuffer *inbuf, NvBufSurface *in_s,
                             NvDsBatchMeta *bm, GstVideoFrame *out_f)
{
    gst_nv_tiler_clear_frame(out_f);
    if (in_s) {
        gint n = build_plan(self, in_s, bm);
        if (n < 0)
            return FALSE;
        for (gint k = 0; k < n; k++) {
            const GstNvTilerPlacement *pl = &self->plan[k];
            if (!gst_nv_tiler_blit_surface_tile(in_s, pl->slot, out_f, pl->ox, pl->oy, pl->tw,
                                                pl->th))
                return FALSE;
        }
        return TRUE;
    }
    {
        GstVideoFrame in_f;
        gint ox, oy, tw, th;
        if (!gst_video_frame_map(&in_f, &self->in_info, inbuf, GST_MAP_READ))
            return FALSE;
        {
            int placed = resolve_tile(self, 0, &ox, &oy, &tw, &th);
            if (placed <= 0) {
                gst_video_frame_unmap(&in_f);
                return placed == 0;
            }
        }
        gboolean ok = gst_nv_tiler_blit_frame_tile(&in_f, out_f, ox, oy, tw, th);
        gst_video_frame_unmap(&in_f);
        return ok;
    }
}

static void gst_nvmultistreamtiler_set_property(GObject *obj, guint prop_id, const GValue *value,
                                                GParamSpec *pspec)
{
    GstNvMultiStreamTiler *self = GST_NVMULTISTREAMTILER(obj);
    switch (prop_id) {
        case PROP_ROWS:
            self->rows = g_value_get_uint(value);
            if (self->rows < 1)
                self->rows = 1;
            break;
        case PROP_COLUMNS:
            self->columns = g_value_get_uint(value);
            if (self->columns < 1)
                self->columns = 1;
            break;
        case PROP_WIDTH:
            self->width = g_value_get_uint(value);
            if (self->width < 1)
                self->width = 1;
            break;
        case PROP_HEIGHT:
            self->height = g_value_get_uint(value);
            if (self->height < 1)
                self->height = 1;
            break;
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_SHOW_SOURCE:
            self->show_source = g_value_get_int(value);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            self->nvbuf_memory_type = g_value_get_enum(value);
            break;
        case PROP_COMPUTE_HW:
            self->compute_hw = g_value_get_uint(value);
            break;
        case PROP_SQUARE_SEQ_GRID:
            self->square_seq_grid = g_value_get_boolean(value);
            break;
        case PROP_CUSTOM_TILE_CONFIG:
            self->custom = g_value_get_pointer(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
    if (GST_IS_BASE_TRANSFORM(obj) && GST_STATE(obj) >= GST_STATE_PAUSED)
        gst_base_transform_reconfigure_src(GST_BASE_TRANSFORM(obj));
}

static void gst_nvmultistreamtiler_get_property(GObject *obj, guint prop_id, GValue *value,
                                                GParamSpec *pspec)
{
    GstNvMultiStreamTiler *self = GST_NVMULTISTREAMTILER(obj);
    switch (prop_id) {
        case PROP_ROWS:
            g_value_set_uint(value, self->rows);
            break;
        case PROP_COLUMNS:
            g_value_set_uint(value, self->columns);
            break;
        case PROP_WIDTH:
            g_value_set_uint(value, self->width);
            break;
        case PROP_HEIGHT:
            g_value_set_uint(value, self->height);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_SHOW_SOURCE:
            g_value_set_int(value, self->show_source);
            break;
        case PROP_NVBUF_MEMORY_TYPE:
            g_value_set_enum(value, self->nvbuf_memory_type);
            break;
        case PROP_COMPUTE_HW:
            g_value_set_uint(value, self->compute_hw);
            break;
        case PROP_SQUARE_SEQ_GRID:
            g_value_set_boolean(value, self->square_seq_grid);
            break;
        case PROP_CUSTOM_TILE_CONFIG:
            g_value_set_pointer(value, (gpointer)self->custom);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static gboolean gst_nvmultistreamtiler_set_caps(GstBaseTransform *base, GstCaps *incaps,
                                                GstCaps *outcaps)
{
    GstNvMultiStreamTiler *self = GST_NVMULTISTREAMTILER(base);
    if (!gst_video_info_from_caps(&self->in_info, incaps))
        return FALSE;
    if (!gst_video_info_from_caps(&self->out_info, outcaps))
        return FALSE;
    {
        GstCapsFeatures *feat = gst_caps_get_features(outcaps, 0);
        self->out_nvmm = feat && gst_caps_features_contains(feat, "memory:NVMM");
    }
    gst_base_transform_set_in_place(base, FALSE);
    gst_base_transform_set_passthrough(base, FALSE);
    return TRUE;
}

/* One input batch buffer yields exactly one output frame, so the output size
 * is one frame of othercaps whatever the input buffer holds. Unit sizes would
 * scale it by the input size: a memory:NVMM unit of 1 byte turned a 1080p
 * raw-pixel batch into a 4.3 TB allocation. */
static gboolean gst_nvmultistreamtiler_transform_size(GstBaseTransform *base,
                                                      GstPadDirection direction, GstCaps *caps,
                                                      gsize size, GstCaps *othercaps,
                                                      gsize *othersize)
{
    GstVideoInfo info;
    (void)base;
    (void)direction;
    (void)caps;
    (void)size;
    if (!gst_video_info_from_caps(&info, othercaps))
        return FALSE;
    *othersize = GST_VIDEO_INFO_SIZE(&info);
    return TRUE;
}

static GstCaps *gst_nvmultistreamtiler_transform_caps(GstBaseTransform *base,
                                                      GstPadDirection direction, GstCaps *caps,
                                                      GstCaps *filter)
{
    GstNvMultiStreamTiler *self = GST_NVMULTISTREAMTILER(base);
    GstCaps *ret;
    guint i, n;
    if (!caps)
        return NULL;
    ret = gst_caps_copy(caps);
    n = gst_caps_get_size(ret);
    for (i = 0; i < n; i++) {
        GstStructure *s = gst_caps_get_structure(ret, i);
        GstCapsFeatures *feat = gst_caps_get_features(ret, i);
        gst_structure_set_name(s, "video/x-raw");
        /* Every structure becomes system memory here, whatever the other pad
         * uses; the memory:NVMM alternatives are added below. */
        if (feat && !gst_caps_features_is_any(feat) &&
            gst_caps_features_contains(feat, "memory:NVMM"))
            gst_caps_set_features(
                ret, i, gst_caps_features_new(GST_CAPS_FEATURE_MEMORY_SYSTEM_MEMORY, NULL));
        if (direction == GST_PAD_SINK) {
            gst_structure_set(s, "width", G_TYPE_INT, (gint)self->width, "height", G_TYPE_INT,
                              (gint)self->height, NULL);
        }
        else {
            gst_structure_set(s, "width", GST_TYPE_INT_RANGE, 1, G_MAXINT, "height",
                              GST_TYPE_INT_RANGE, 1, G_MAXINT, NULL);
        }
    }
    /* Both directions also offer memory:NVMM. Src answers put it first:
     * DeepStream's tiler emits an NVMM surface, so a peer that takes both
     * (nvdsosd, fakesink) receives the device surface without a host copy,
     * and system memory stays for peers that take only host frames. Sink
     * answers put it after system memory: a peer that has already fixed that
     * feature (the IPC super-resolution capsfilter) must still link. */
    if (!gst_caps_is_any(ret) && !gst_caps_is_empty(ret)) {
        GstCaps *nvmm = gst_caps_copy(ret);
        guint m = gst_caps_get_size(nvmm);
        for (guint j = 0; j < m; j++)
            gst_caps_set_features(nvmm, j, gst_caps_features_new("memory:NVMM", NULL));
        if (direction == GST_PAD_SINK) {
            gst_caps_append(nvmm, ret);
            ret = nvmm;
        }
        else
            gst_caps_append(ret, nvmm);
    }
    if (filter) {
        GstCaps *f = gst_caps_intersect(ret, filter);
        gst_caps_unref(ret);
        ret = f;
    }
    return ret;
}

static GstFlowReturn gst_nvmultistreamtiler_transform(GstBaseTransform *base, GstBuffer *inbuf,
                                                      GstBuffer *outbuf)
{
    GstNvMultiStreamTiler *self = GST_NVMULTISTREAMTILER(base);
    GstVideoFrame out_f;
    NvBufSurface *in_s;
    NvDsBatchMeta *bm;
    GstNvTilerPath path;
    gboolean ok;
    in_s = gst_nv_tiler_peek_surface(inbuf);
    bm = gst_buffer_get_nvds_batch_meta(inbuf);
    self->source_count = bm ? g_list_length(bm->frame_meta_list) : 0;
    path = gst_nv_tiler_select_path(self->compute_hw, self->nvbuf_memory_type, in_s);
    ok = path != GST_NV_TILER_PATH_HOST && device_compose(self, in_s, bm, outbuf);
    if (!ok) {
        /* GPU preference must not silently host-blit a failed HIP compose. A
         * host alias is the explicit opt-in to run without a GPU. */
        if (path == GST_NV_TILER_PATH_DEVICE_ONLY && !gst_nv_tiler_is_host_alias(in_s))
            return GST_FLOW_ERROR;
        if (!gst_video_frame_map(&out_f, &self->out_info, outbuf, GST_MAP_WRITE))
            return GST_FLOW_ERROR;
        ok = host_compose(self, inbuf, in_s, bm, &out_f);
        gst_video_frame_unmap(&out_f);
    }
    if (!ok)
        return GST_FLOW_ERROR;
    {
        NvDsBatchMeta *out_bm = gst_buffer_get_nvds_batch_meta(outbuf);
        if (out_bm)
            transform_batch_meta(self, out_bm);
    }
    return GST_FLOW_OK;
}

/* Pooled output surfaces still held downstream stay alive until released. */
static gboolean gst_nvmultistreamtiler_stop(GstBaseTransform *base)
{
    GstNvMultiStreamTiler *self = GST_NVMULTISTREAMTILER(base);
    gst_nv_tiler_pool_clear(&self->out_pool);
    return TRUE;
}

static void gst_nvmultistreamtiler_finalize(GObject *obj)
{
    GstNvMultiStreamTiler *self = GST_NVMULTISTREAMTILER(obj);
    gst_nv_tiler_pool_clear(&self->out_pool);
    g_free(self->plan);
    self->plan = NULL;
    self->plan_cap = 0;
    G_OBJECT_CLASS(gst_nvmultistreamtiler_parent_class)->finalize(obj);
}

static void gst_nvmultistreamtiler_class_init(GstNvMultiStreamTilerClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvmultistreamtiler_debug, "nvmultistreamtiler", 0,
                            "nvmultistreamtiler");

    gobject_class->set_property = gst_nvmultistreamtiler_set_property;
    gobject_class->get_property = gst_nvmultistreamtiler_get_property;
    gobject_class->finalize = gst_nvmultistreamtiler_finalize;

    g_object_class_install_property(
        gobject_class, PROP_ROWS,
        g_param_spec_uint("rows", "rows", "Number of rows in 2D tiled output", 1, G_MAXUINT,
                          DEFAULT_ROWS, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_COLUMNS,
        g_param_spec_uint("columns", "columns", "Number of columns in 2D tiled output", 1,
                          G_MAXUINT, DEFAULT_COLUMNS, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_WIDTH,
        g_param_spec_uint("width", "width", "Width of 2D tiled output in pixels", 1, G_MAXUINT,
                          DEFAULT_WIDTH, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_HEIGHT,
        g_param_spec_uint("height", "height", "Height of 2D tiled output in pixels", 1, G_MAXUINT,
                          DEFAULT_HEIGHT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_GPU_ID,
                                    g_param_spec_uint("gpu-id", "gpu-id", "GPU device ID", 0,
                                                      G_MAXUINT, DEFAULT_GPU_ID,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SHOW_SOURCE,
        g_param_spec_int("show-source", "show-source",
                         "Scale and show frames from a single source. -1: composite all", -1,
                         G_MAXINT, DEFAULT_SHOW_SOURCE,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_NVBUF_MEMORY_TYPE,
        g_param_spec_enum("nvbuf-memory-type", "nvbuf-memory-type",
                          "Type of NvBufSurface allocated", nvbuf_memory_type_get_type(),
                          DEFAULT_NVBUF_MEMORY_TYPE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    g_object_class_install_property(
        gobject_class, PROP_COMPUTE_HW,
        g_param_spec_uint(
            "compute-hw", "compute-hw",
            "Compute preference: 0 auto, 1 GPU, 2 VIC (host fallback when unavailable)", 0, 2, 0,
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SQUARE_SEQ_GRID,
        g_param_spec_boolean("square-seq-grid", "square-seq-grid",
                             "Use a square sequence grid instead of rows and columns", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CUSTOM_TILE_CONFIG,
        g_param_spec_pointer(
            "custom-tile-config", "custom-tile-config",
            "Optional CustomTileConfig (transfer-none). Normalized rectangles replace the grid; "
            "pixels outside them stay the cleared background.",
            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_set_static_metadata(element_class, "NvMultiStreamTiler", "Filter/Video",
                                          "DeepStream-compatible 2D tile compositor",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    trans->set_caps = GST_DEBUG_FUNCPTR(gst_nvmultistreamtiler_set_caps);
    trans->transform_caps = GST_DEBUG_FUNCPTR(gst_nvmultistreamtiler_transform_caps);
    trans->transform = GST_DEBUG_FUNCPTR(gst_nvmultistreamtiler_transform);
    trans->transform_size = GST_DEBUG_FUNCPTR(gst_nvmultistreamtiler_transform_size);
    trans->stop = GST_DEBUG_FUNCPTR(gst_nvmultistreamtiler_stop);
    trans->passthrough_on_same_caps = FALSE;
}

static void gst_nvmultistreamtiler_init(GstNvMultiStreamTiler *self)
{
    self->rows = DEFAULT_ROWS;
    self->columns = DEFAULT_COLUMNS;
    self->custom = NULL;
    self->width = DEFAULT_WIDTH;
    self->height = DEFAULT_HEIGHT;
    self->gpu_id = DEFAULT_GPU_ID;
    self->show_source = DEFAULT_SHOW_SOURCE;
    self->nvbuf_memory_type = DEFAULT_NVBUF_MEMORY_TYPE;
    self->compute_hw = 0;
    gst_video_info_init(&self->in_info);
    gst_video_info_init(&self->out_info);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvmultistreamtiler_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvmultistreamtiler", GST_RANK_PRIMARY,
                                GST_TYPE_NVMULTISTREAMTILER);
}
