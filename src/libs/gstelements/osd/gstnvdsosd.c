/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsosd — clean-room GstVideoFilter matching the DS 9.1 gst-nvdsosd
 * property names. It draws rectangles (rotated by rotation_angle), lines,
 * arrows, circles, labels, instance masks and the display clock on
 * video/x-raw RGBA/NV12/BGRx from NvDsBatchMeta object/display meta, and
 * blurs objects in GPU process mode (blur-bbox, blur-on-gie-class-ids).
 * The filter is not in-place. A system-memory display peer must not force
 * a tee'd infer branch off memory:NVMM: the sink can stay NVMM while the
 * src is system memory. The frame is copied, then drawn on the output.
 * process-mode default is CPU (0); GPU (1) uses A3 HIP bbox kernels when
 * nvll_osd_hip_kernels is linked, else CPU fallback. Batch meta is not mutated.
 * mainstream patch (patches/native-osd-trace.patch): optional native metadata trace for upstream
 * apps. mainstream patch (patches/osd-instance-mask.patch): render instance masks from object
 * metadata.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsosd.h"

#include "gstnvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "../mux/mux_surface_meta.h"
#include "nvbufsurface.h"
#include "osd_shape_geometry.h"
#include "osd_text.h"
#ifdef HAVE_NVLL_OSD_HIP
#include "osd_gpu.h"
#include <hip/hip_runtime_api.h>
#endif

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

struct _GstNvDsOsd {
    GstVideoFilter parent;
    gboolean display_clock;
    gboolean display_text;
    gboolean display_bbox;
    gboolean display_mask;
    gchar *font;
    guint clock_font_size;
    guint x_clock_offset;
    guint y_clock_offset;
    guint clock_color;
    NvOSD_Mode process_mode;
    guint gpu_id;
    gchar *blur_gie_class_ids;
    GArray *blur_pairs; /* gint pairs: unique_component_id, class_id */
    guint blur_bbox;
    gboolean gpu_fallback_warned;
    gboolean trace_runtime_recorded;
    gboolean nvmm_in;
    gboolean nvmm_out;
    GArray *device_rects; /* OsdGpuRect, reused by every device-surface draw */
#ifdef HAVE_NVLL_OSD_HIP
    GArray *device_shapes;
    GArray *device_blurs;
    OsdGpuBlurScratch blur_scratch;
#endif
};

enum {
    PROP_0,
    PROP_SHOW_CLOCK,
    PROP_SHOW_TEXT,
    PROP_CLOCK_FONT,
    PROP_CLOCK_FONT_SIZE,
    PROP_CLOCK_X_OFFSET,
    PROP_CLOCK_Y_OFFSET,
    PROP_CLOCK_COLOR,
    PROP_PROCESS_MODE,
    PROP_GPU_DEVICE_ID,
    PROP_SHOW_BBOX,
    PROP_SHOW_MASK,
    PROP_BLUR_GIE_CLASS_IDS,
    PROP_BLUR_BBOX
};

#define DEFAULT_FONT_SIZE 12
#define DEFAULT_FONT "Serif"
#define DEFAULT_PROCESS_MODE MODE_CPU
#define MAX_FONT_SIZE 60
#define DEFAULT_GPU_ID 0
#define DEFAULT_CLOCK_COLOR ((guint)G_MAXUINT)
/* MAX_BORDER_WIDTH in includes/nvll_osd_api.h. */
#define OSD_MAX_BORDER_WIDTH 32

#define FORMATS "RGBA, NV12, BGRx"
/* memory:NVMM is listed first so a peer that accepts both fixates NVMM.
 * The unmodified opencv sample forces that feature, and a tee after
 * nvvideoconvert must be able to stay on it. System-memory video/x-raw
 * stays accepted for the CPU path and for a display capsfilter. */
#define OSD_CAPS                                                                                   \
    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "                                   \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw, format=(string){ " FORMATS " }, "                                                \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]"

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(OSD_CAPS));

static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(OSD_CAPS));

G_DEFINE_TYPE(GstNvDsOsd, gst_nvds_osd, GST_TYPE_VIDEO_FILTER);

#define GST_CAT_DEFAULT gst_nvds_osd_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvds_osd_debug);

static guint8 clampu8(gint v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (guint8)v;
}

static void color_u8(const NvOSD_ColorParams *c, guint8 *r, guint8 *g, guint8 *b, guint8 *a)
{
    *r = clampu8((gint)(c->red * 255.0 + 0.5));
    *g = clampu8((gint)(c->green * 255.0 + 0.5));
    *b = clampu8((gint)(c->blue * 255.0 + 0.5));
    *a = clampu8((gint)(c->alpha * 255.0 + 0.5));
}

static void blend_chan(guint8 *dst, guint8 src, guint8 a)
{
    if (a == 0)
        return;
    if (a == 255) {
        *dst = src;
        return;
    }
    *dst = (guint8)(((guint)(*dst) * (255u - a) + (guint)src * a) / 255u);
}

static void put_pixel(GstVideoFrame *f, gint x, gint y, const NvOSD_ColorParams *c)
{
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    if (x < 0 || y < 0 || x >= w || y >= h)
        return;

    guint8 r, g, b, a;
    color_u8(c, &r, &g, &b, &a);
    if (a == 0)
        return;

    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    if (fmt == GST_VIDEO_FORMAT_RGBA) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        guint8 *px = p + y * stride + x * 4;
        blend_chan(&px[0], r, a);
        blend_chan(&px[1], g, a);
        blend_chan(&px[2], b, a);
        if (a == 255)
            px[3] = 255;
        else
            blend_chan(&px[3], 255, a);
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_BGRx) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        guint8 *px = p + y * stride + x * 4;
        blend_chan(&px[0], b, a);
        blend_chan(&px[1], g, a);
        blend_chan(&px[2], r, a);
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        gint ystride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        gint Y = (299 * (gint)r + 587 * (gint)g + 114 * (gint)b) / 1000;
        gint U = (-169 * (gint)r - 331 * (gint)g + 500 * (gint)b) / 1000 + 128;
        gint V = (500 * (gint)r - 419 * (gint)g - 81 * (gint)b) / 1000 + 128;
        blend_chan(yp + y * ystride + x, clampu8(Y), a);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        gint uvstride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
        guint8 *chroma = uv + (y / 2) * uvstride + (x & ~1);
        blend_chan(&chroma[0], clampu8(U), a);
        blend_chan(&chroma[1], clampu8(V), a);
    }
}

static void hline(GstVideoFrame *f, gint x0, gint x1, gint y, const NvOSD_ColorParams *c)
{
    if (x1 < x0) {
        gint t = x0;
        x0 = x1;
        x1 = t;
    }
    for (gint x = x0; x <= x1; x++)
        put_pixel(f, x, y, c);
}

static void vline(GstVideoFrame *f, gint x, gint y0, gint y1, const NvOSD_ColorParams *c)
{
    if (y1 < y0) {
        gint t = y0;
        y0 = y1;
        y1 = t;
    }
    for (gint y = y0; y <= y1; y++)
        put_pixel(f, x, y, c);
}

static void draw_rect(GstVideoFrame *f, const NvOSD_RectParams *rect)
{
    gint W = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint H = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    gint x0 = (gint)rect->left;
    gint y0 = (gint)rect->top;
    gint x1 = x0 + (gint)rect->width;
    gint y1 = y0 + (gint)rect->height;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > W)
        x1 = W;
    if (y1 > H)
        y1 = H;
    if (x0 >= x1 || y0 >= y1)
        return;

    if (rect->has_bg_color)
        for (gint y = y0; y < y1; y++)
            for (gint x = x0; x < x1; x++)
                put_pixel(f, x, y, &rect->bg_color);

    guint bw = rect->border_width;
    if (bw == 0)
        return;
    /* Clip border to the rectangle; extra width fills the box. */
    for (guint i = 0; i < bw; i++) {
        gint t = y0 + (gint)i;
        gint b = y1 - 1 - (gint)i;
        gint l = x0 + (gint)i;
        gint r = x1 - 1 - (gint)i;
        if (l > r || t > b)
            break;
        hline(f, l, r, t, &rect->border_color);
        hline(f, l, r, b, &rect->border_color);
        if (b - t > 1) {
            vline(f, l, t + 1, b - 1, &rect->border_color);
            vline(f, r, t + 1, b - 1, &rect->border_color);
        }
    }
}

static void get_rgb(GstVideoFrame *f, gint x, gint y, guint8 *r, guint8 *g, guint8 *b)
{
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        gint us = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
        gint C = (gint)p[y * stride + x] - 16;
        gint U = (gint)uv[(y / 2) * us + (x & ~1)] - 128;
        gint V = (gint)uv[(y / 2) * us + (x & ~1) + 1] - 128;
        *r = clampu8((298 * C + 409 * V + 128) >> 8);
        *g = clampu8((298 * C - 100 * U - 208 * V + 128) >> 8);
        *b = clampu8((298 * C + 516 * U + 128) >> 8);
        return;
    }
    const guint8 *px = p + y * stride + x * 4;
    if (fmt == GST_VIDEO_FORMAT_BGRx) {
        *r = px[2];
        *g = px[1];
        *b = px[0];
        return;
    }
    *r = px[0];
    *g = px[1];
    *b = px[2];
}

/* An oriented box (NvOSD_RectParams.rotation_angle, degrees, turned about
 * the box centre as cairo_rotate does in the Apache nvll_osd reference).
 * The border lies inside the box like the axis-aligned path. */
static void draw_rotated_rect(GstVideoFrame *f, const NvOSD_RectParams *rect)
{
    gint W = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint H = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    double w = rect->width, h = rect->height, bw = rect->border_width;
    if (w <= 0 || h <= 0)
        return;
    double a = rect->rotation_angle * G_PI / 180.0;
    double ca = cos(a), sa = sin(a);
    double cx = rect->left + w / 2.0, cy = rect->top + h / 2.0;
    double reach = sqrt(w * w + h * h) / 2.0 + 1.0;
    gint x0 = MAX(0, (gint)floor(cx - reach)), x1 = MIN(W - 1, (gint)ceil(cx + reach));
    gint y0 = MAX(0, (gint)floor(cy - reach)), y1 = MIN(H - 1, (gint)ceil(cy + reach));
    for (gint y = y0; y <= y1; y++) {
        for (gint x = x0; x <= x1; x++) {
            double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
            double u = dx * ca + dy * sa + w / 2.0;
            double v = -dx * sa + dy * ca + h / 2.0;
            if (u < 0 || v < 0 || u >= w || v >= h)
                continue;
            if (rect->has_bg_color)
                put_pixel(f, x, y, &rect->bg_color);
            if (bw > 0 && (u < bw || v < bw || u >= w - bw || v >= h - bw))
                put_pixel(f, x, y, &rect->border_color);
        }
    }
}

static void draw_any_rect(GstVideoFrame *f, const NvOSD_RectParams *rect)
{
    if (fabsf(rect->rotation_angle) > 0.001f)
        draw_rotated_rect(f, rect);
    else
        draw_rect(f, rect);
}

/* A stroked segment with butt ends: the pixels whose centre lies within
 * width/2 of the segment and between its end points (cairo's default
 * stroke in the Apache nvll_osd reference). Width 0 draws nothing. */
static void stroke_segment(GstVideoFrame *f, double xa, double ya, double xb, double yb,
                           double width, const NvOSD_ColorParams *c)
{
    gint W = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint H = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    double half = width / 2.0;
    OsdStroke stroke = osd_stroke(xa, ya, xb, yb, width);
    if (width <= 0 || stroke.length_squared <= 0)
        return;
    gint x0 = MAX(0, (gint)floor(MIN(xa, xb) - half));
    gint x1 = MIN(W - 1, (gint)ceil(MAX(xa, xb) + half));
    gint y0 = MAX(0, (gint)floor(MIN(ya, yb) - half));
    gint y1 = MIN(H - 1, (gint)ceil(MAX(ya, yb) + half));
    for (gint y = y0; y <= y1; y++) {
        for (gint x = x0; x <= x1; x++) {
            if (osd_stroke_covers(stroke, x, y))
                put_pixel(f, x, y, c);
        }
    }
}

static void draw_line(GstVideoFrame *f, const NvOSD_LineParams *l)
{
    stroke_segment(f, l->x1, l->y1, l->x2, l->y2, l->line_width, &l->line_color);
}

/* Two barbs at (tx,ty) pointing back to (fx,fy): 10% of the integer
 * length at +/-15 degrees, coordinates truncated (nvll_osd reference). */
typedef struct {
    double lx, ly, rx, ry;
} ArrowHead;

static ArrowHead arrow_head_points(double fx, double fy, double tx, double ty)
{
    double h = tx - fx, v = ty - fy;
    double theta = atan2(v, h);
    double sel = trunc(trunc(sqrt(h * h + v * v)) / 10.0);
    double rad = 15.0 * G_PI / 180.0;
    return (ArrowHead){
        trunc(tx + sel * cos(theta - rad + G_PI)),
        trunc(ty + sel * sin(theta - rad + G_PI)),
        trunc(tx + sel * cos(theta + rad + G_PI)),
        trunc(ty + sel * sin(theta + rad + G_PI)),
    };
}

static void arrow_head(GstVideoFrame *f, gint fx, gint fy, gint tx, gint ty, double width,
                       const NvOSD_ColorParams *c)
{
    ArrowHead head = arrow_head_points(fx, fy, tx, ty);
    stroke_segment(f, tx, ty, head.lx, head.ly, width, c);
    stroke_segment(f, tx, ty, head.rx, head.ry, width, c);
}

/* START_HEAD swaps the end points as the reference does. BOTH_HEAD puts a
 * head at each end as the header documents (the Apache CPU reference leaves
 * the points at zero for it and draws nothing visible). The CPU reference
 * draws arrows opaque; the GPU one honours alpha. */
static void draw_arrow(GstVideoFrame *f, const NvOSD_ArrowParams *ap, gboolean opaque)
{
    NvOSD_ColorParams c = ap->arrow_color;
    gint x1 = (gint)ap->x1, y1 = (gint)ap->y1, x2 = (gint)ap->x2, y2 = (gint)ap->y2;
    if (ap->arrow_width > OSD_MAX_BORDER_WIDTH)
        return;
    if (opaque)
        c.alpha = 1.0;
    if (ap->arrow_head == START_HEAD) {
        x1 = (gint)ap->x2;
        y1 = (gint)ap->y2;
        x2 = (gint)ap->x1;
        y2 = (gint)ap->y1;
    }
    stroke_segment(f, x1, y1, x2, y2, ap->arrow_width, &c);
    arrow_head(f, x1, y1, x2, y2, ap->arrow_width, &c);
    if (ap->arrow_head == BOTH_HEAD)
        arrow_head(f, x2, y2, x1, y1, ap->arrow_width, &c);
}

/* Ring of circle_width (0 means 2) centred on the radius, then the
 * background over radius-1 (nvll_osd reference order). */
static void draw_circle(GstVideoFrame *f, const NvOSD_CircleParams *cp)
{
    gint W = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint H = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    double r = cp->radius;
    double half = (cp->circle_width ? cp->circle_width : 2) / 2.0;
    double xc = cp->xc, yc = cp->yc;
    double reach = r + half + 1.0;
    gint x0 = MAX(0, (gint)floor(xc - reach)), x1 = MIN(W - 1, (gint)ceil(xc + reach));
    gint y0 = MAX(0, (gint)floor(yc - reach)), y1 = MIN(H - 1, (gint)ceil(yc + reach));
    double fill = r - 1.0;
    for (gint y = y0; y <= y1; y++) {
        for (gint x = x0; x <= x1; x++) {
            double d = sqrt((x - xc) * (x - xc) + (y - yc) * (y - yc));
            if (fabs(d - r) <= half)
                put_pixel(f, x, y, &cp->circle_color);
            if (cp->has_bg_color && fill >= 0 && d <= fill)
                put_pixel(f, x, y, &cp->bg_color);
        }
    }
}

static void draw_shapes_from_batch(GstNvDsOsd *self, GstVideoFrame *f, NvDsBatchMeta *batch)
{
    gboolean opaque_arrows = self->process_mode == MODE_CPU;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        if (!frame)
            continue;
        for (NvDisplayMetaList *dl = frame->display_meta_list; dl; dl = dl->next) {
            NvDsDisplayMeta *dm = (NvDsDisplayMeta *)dl->data;
            if (!dm)
                continue;
            guint n = MIN(dm->num_lines, MAX_ELEMENTS_IN_DISPLAY_META);
            for (guint i = 0; i < n; i++)
                draw_line(f, &dm->line_params[i]);
            n = MIN(dm->num_arrows, MAX_ELEMENTS_IN_DISPLAY_META);
            for (guint i = 0; i < n; i++)
                draw_arrow(f, &dm->arrow_params[i], opaque_arrows);
            n = MIN(dm->num_circles, MAX_ELEMENTS_IN_DISPLAY_META);
            for (guint i = 0; i < n; i++)
                draw_circle(f, &dm->circle_params[i]);
        }
    }
}

static gboolean blur_wanted(GstNvDsOsd *self, const NvDsObjectMeta *obj)
{
    if (!self->blur_pairs || self->blur_pairs->len == 0)
        return TRUE;
    for (guint i = 0; i + 1 < self->blur_pairs->len; i += 2) {
        if (g_array_index(self->blur_pairs, gint, i) == obj->unique_component_id &&
            g_array_index(self->blur_pairs, gint, i + 1) == obj->class_id)
            return TRUE;
    }
    return FALSE;
}

static const NvOSD_MaskParams *blur_mask(GstNvDsOsd *self, const NvDsObjectMeta *obj)
{
    const NvOSD_MaskParams *mask = &obj->mask_params;
    if (self->blur_bbox != 2 || !mask->data || !mask->width || !mask->height ||
        mask->size / sizeof(float) / mask->width < mask->height)
        return NULL;
    return mask;
}

static gboolean blur_mask_covers(const NvOSD_MaskParams *mask, gint gx, gint gy)
{
    guint mx = (guint)(gx / (float)OSD_BLUR_GRID * mask->width);
    guint my = (guint)(gy / (float)OSD_BLUR_GRID * mask->height);
    return mask->data[(gsize)my * mask->width + mx] != 0.f;
}

/* The cuOSD box blur (cuosd_draw_boxblur in src/utils/nvll_osd_hip): the box
 * is sampled onto a 32x32 grid, each cell averaged over a 7x7 window, and
 * written back by nearest neighbour. Mask cells equal to 0 are kept. */
static void blur_box(GstVideoFrame *f, gint left, gint top, gint right, gint bottom,
                     const NvOSD_MaskParams *mask)
{
    gint W = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint H = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    gint bw = right - left, bh = bottom - top;
    guint8 grid[OSD_BLUR_GRID][OSD_BLUR_GRID][3];
    guint8 out[OSD_BLUR_GRID][OSD_BLUR_GRID][3];
    if (bw < 3 || bh < 3)
        return;
    for (gint iy = 0; iy < OSD_BLUR_GRID; iy++) {
        gint sy = CLAMP((gint)(iy / (float)OSD_BLUR_GRID * (float)bh + 0.5f + top), 0, H - 1);
        for (gint ix = 0; ix < OSD_BLUR_GRID; ix++) {
            gint sx = CLAMP((gint)(ix / (float)OSD_BLUR_GRID * (float)bw + 0.5f + left), 0, W - 1);
            get_rgb(f, sx, sy, &grid[iy][ix][0], &grid[iy][ix][1], &grid[iy][ix][2]);
        }
    }
    for (gint iy = 0; iy < OSD_BLUR_GRID; iy++) {
        for (gint ix = 0; ix < OSD_BLUR_GRID; ix++) {
            guint sum[3] = {0, 0, 0}, n = 0;
            for (gint i = -OSD_BLUR_KERNEL / 2; i <= OSD_BLUR_KERNEL / 2; i++) {
                for (gint j = -OSD_BLUR_KERNEL / 2; j <= OSD_BLUR_KERNEL / 2; j++) {
                    gint u = iy + i, v = ix + j;
                    if (u < 0 || u >= OSD_BLUR_GRID || v < 0 || v >= OSD_BLUR_GRID)
                        continue;
                    for (gint c = 0; c < 3; c++)
                        sum[c] += grid[u][v][c];
                    n++;
                }
            }
            for (gint c = 0; c < 3; c++)
                out[iy][ix][c] = (guint8)(sum[c] / n);
        }
    }
    for (gint y = MAX(top, 0); y < MIN(bottom, H); y++) {
        gint gy = (gint)((y - top) / (float)bh * OSD_BLUR_GRID);
        for (gint x = MAX(left, 0); x < MIN(right, W); x++) {
            gint gx = (gint)((x - left) / (float)bw * OSD_BLUR_GRID);
            NvOSD_ColorParams c;
            if (gx >= OSD_BLUR_GRID || gy >= OSD_BLUR_GRID)
                continue;
            if (mask && !blur_mask_covers(mask, gx, gy))
                continue;
            c.red = out[gy][gx][0] / 255.0;
            c.green = out[gy][gx][1] / 255.0;
            c.blue = out[gy][gx][2] / 255.0;
            c.alpha = 1.0;
            put_pixel(f, x, y, &c);
        }
    }
}

/* Gst-nvdsosd docs: blurring is GPU process mode only. blur-bbox 1 blurs the
 * box, 2 the mask when the object has one. An empty blur-on-gie-class-ids
 * blurs every object. The blur runs on the host frame before the boxes are
 * drawn; it costs nothing while blur-bbox is 0. */
static void blur_objects(GstNvDsOsd *self, GstVideoFrame *f, NvDsBatchMeta *batch)
{
    if (!self->blur_bbox || self->process_mode != MODE_GPU)
        return;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            if (!obj || !blur_wanted(self, obj))
                continue;
            const NvOSD_RectParams *r = &obj->rect_params;
            blur_box(f, (gint)r->left, (gint)r->top, (gint)(r->left + r->width),
                     (gint)(r->top + r->height), blur_mask(self, obj));
        }
    }
}

static void parse_blur_pairs(GstNvDsOsd *self)
{
    gchar **pairs;
    g_array_set_size(self->blur_pairs, 0);
    if (!self->blur_gie_class_ids)
        return;
    pairs = g_strsplit(self->blur_gie_class_ids, ";", -1);
    for (gchar **p = pairs; *p; p++) {
        gchar **ids = g_strsplit(g_strstrip(*p), ",", -1);
        gchar *end_gie = NULL, *end_cls = NULL;
        if (g_strv_length(ids) == 2) {
            gint gie = (gint)g_ascii_strtoll(ids[0], &end_gie, 10);
            gint cls = (gint)g_ascii_strtoll(ids[1], &end_cls, 10);
            if (end_gie != ids[0] && *end_gie == '\0' && end_cls != ids[1] && *end_cls == '\0') {
                g_array_append_val(self->blur_pairs, gie);
                g_array_append_val(self->blur_pairs, cls);
            }
            else
                GST_WARNING_OBJECT(self, "blur-on-gie-class-ids: ignoring '%s'", *p);
        }
        else if ((*p)[0])
            GST_WARNING_OBJECT(self, "blur-on-gie-class-ids: ignoring '%s'", *p);
        g_strfreev(ids);
    }
    g_strfreev(pairs);
}

static void spec_from_text_params(OsdTextSpec *s, const NvOSD_TextParams *tp)
{
    guint8 r, g, b, a;
    memset(s, 0, sizeof(*s));
    if (!tp || !tp->display_text || tp->display_text[0] == '\0')
        return;
    s->x = (int)tp->x_offset;
    s->y = (int)tp->y_offset;
    s->text = tp->display_text;
    s->font_size = tp->font_params.font_size;
    color_u8(&tp->font_params.font_color, &r, &g, &b, &a);
    s->r = r;
    s->g = g;
    s->b = b;
    s->a = (float)tp->font_params.font_color.alpha;
    if (tp->set_bg_clr) {
        s->has_bg = 1;
        color_u8(&tp->text_bg_clr, &r, &g, &b, &a);
        s->br = r;
        s->bg = g;
        s->bb = b;
        s->ba = (float)tp->text_bg_clr.alpha;
    }
    s->font_name = tp->font_params.font_name;
}

static void draw_text_spec(GstVideoFrame *f, const OsdTextSpec *spec)
{
    OsdTextBlit blits[256];
    const OsdTextAtlas *atlas;
    int n;
    if (!spec || !spec->text || spec->text[0] == '\0')
        return;
    if (osd_text_validate(spec->text) != 0)
        return;
    atlas = osd_text_atlas_acquire(spec->font_size, spec->font_name);
    if (!atlas)
        return;
    if (spec->has_bg) {
        int x0, y0, x1, y1;
        NvOSD_ColorParams bg;
        bg.red = spec->br / 255.0;
        bg.green = spec->bg / 255.0;
        bg.blue = spec->bb / 255.0;
        bg.alpha = spec->ba;
        osd_text_bounds(spec, &x0, &y0, &x1, &y1);
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++)
                put_pixel(f, x, y, &bg);
    }
    n = osd_text_layout_atlas(atlas, spec, blits, 256);
    if (n < 0)
        return;
    for (int i = 0; i < n; i++) {
        const OsdTextBlit *b = &blits[i];
        for (int y = 0; y < b->dst_h; y++) {
            int sy = b->src_y;
            if (b->dst_h > 0)
                sy += y * b->src_h / b->dst_h;
            for (int x = 0; x < b->dst_w; x++) {
                int sx = b->src_x;
                unsigned char cov;
                NvOSD_ColorParams c;
                if (b->dst_w > 0)
                    sx += x * b->src_w / b->dst_w;
                if (sx < 0 || sy < 0 || sx >= atlas->width || sy >= atlas->height)
                    continue;
                cov = atlas->a8[sy * atlas->width + sx];
                if (cov == 0)
                    continue;
                c.red = b->r / 255.0;
                c.green = b->g / 255.0;
                c.blue = b->b / 255.0;
                c.alpha = b->a * ((double)cov / 255.0);
                put_pixel(f, b->dst_x + x, b->dst_y + y, &c);
            }
        }
    }
}

/* display-clock: the local time at x/y-clock-offset in clock-font,
 * clock-font-size and clock-color (0xRRGGBBAA, Gst-nvdsosd docs). The
 * string follows the Apache nvll_osd reference: CPU mode prints
 * "Y-M-D  HH:MM:SS" (put_text_cpu), GPU mode "YYYY-MM-DD HH:MM:SS"
 * (cuosd_draw_clock). */
static gboolean clock_text(GstNvDsOsd *self, char *text, gsize size, OsdTextSpec *spec)
{
    struct tm tm;
    time_t now = time(NULL);
    guint c = self->clock_color;
    if (!self->display_clock || !localtime_r(&now, &tm))
        return FALSE;
    if (self->process_mode == MODE_CPU)
        g_snprintf(text, size, "%d-%d-%d  %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                   tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    else if (!strftime(text, size, "%Y-%m-%d %H:%M:%S", &tm))
        return FALSE;
    *spec = (OsdTextSpec){
        .x = (int)MIN(self->x_clock_offset, (guint)G_MAXINT),
        .y = (int)MIN(self->y_clock_offset, (guint)G_MAXINT),
        .text = text,
        .font_size = self->clock_font_size,
        .font_name = self->font,
        .r = (c >> 24) & 0xff,
        .g = (c >> 16) & 0xff,
        .b = (c >> 8) & 0xff,
        .a = (float)(c & 0xff) / 255.f,
    };
    return TRUE;
}

static void draw_clock(GstNvDsOsd *self, GstVideoFrame *f)
{
    char text[64];
    OsdTextSpec spec;
    if (clock_text(self, text, sizeof(text), &spec))
        draw_text_spec(f, &spec);
}

static void draw_texts_from_batch(GstNvDsOsd *self, GstVideoFrame *f, NvDsBatchMeta *batch)
{
    if (!self->display_text || !batch)
        return;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl != NULL; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol != NULL; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            OsdTextSpec spec;
            if (!obj)
                continue;
            spec_from_text_params(&spec, &obj->text_params);
            draw_text_spec(f, &spec);
        }
        for (NvDisplayMetaList *dl = frame->display_meta_list; dl != NULL; dl = dl->next) {
            NvDsDisplayMeta *dm = (NvDsDisplayMeta *)dl->data;
            guint n;
            if (!dm)
                continue;
            n = dm->num_labels;
            if (n > MAX_ELEMENTS_IN_DISPLAY_META)
                n = MAX_ELEMENTS_IN_DISPLAY_META;
            for (guint i = 0; i < n; i++) {
                OsdTextSpec spec;
                spec_from_text_params(&spec, &dm->text_params[i]);
                draw_text_spec(f, &spec);
            }
        }
    }
}

#ifdef HAVE_NVLL_OSD_HIP
static guint8 clampu8_local(gint v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (guint8)v;
}

static void nv12_to_rgba(const GstVideoFrame *f, guint8 *rgba)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
    int ys = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    int us = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int Y = yp[y * ys + x];
            int U = uv[(y / 2) * us + (x & ~1)] - 128;
            int V = uv[(y / 2) * us + (x & ~1) + 1] - 128;
            int C = Y - 16;
            guint8 *p = rgba + (y * w + x) * 4;
            p[0] = clampu8_local((298 * C + 409 * V + 128) >> 8);
            p[1] = clampu8_local((298 * C - 100 * U - 208 * V + 128) >> 8);
            p[2] = clampu8_local((298 * C + 516 * U + 128) >> 8);
            p[3] = 255;
        }
    }
}

static void rgba_to_nv12(GstVideoFrame *f, const guint8 *rgba)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
    int ys = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    int us = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const guint8 *p = rgba + (y * w + x) * 4;
            int r = p[0], g = p[1], b = p[2];
            yp[y * ys + x] = clampu8_local((299 * r + 587 * g + 114 * b) / 1000);
            if ((y & 1) == 0 && (x & 1) == 0) {
                uv[(y / 2) * us + x] = clampu8_local((-169 * r - 331 * g + 500 * b) / 1000 + 128);
                uv[(y / 2) * us + x + 1] = clampu8_local((500 * r - 419 * g - 81 * b) / 1000 + 128);
            }
        }
    }
}

static OsdGpuRect gpu_rect_from_meta(const NvOSD_RectParams *rp)
{
    OsdGpuRect r;
    r.x0 = (int)rp->left;
    r.y0 = (int)rp->top;
    r.x1 = (int)(rp->left + rp->width);
    r.y1 = (int)(rp->top + rp->height);
    r.border_width = rp->border_width;
    r.r = clampu8_local((gint)(rp->border_color.red * 255.0 + 0.5));
    r.g = clampu8_local((gint)(rp->border_color.green * 255.0 + 0.5));
    r.b = clampu8_local((gint)(rp->border_color.blue * 255.0 + 0.5));
    r.a = (float)rp->border_color.alpha;
    r.has_fill = rp->has_bg_color ? 1 : 0;
    r.fr = clampu8_local((gint)(rp->bg_color.red * 255.0 + 0.5));
    r.fg = clampu8_local((gint)(rp->bg_color.green * 255.0 + 0.5));
    r.fb = clampu8_local((gint)(rp->bg_color.blue * 255.0 + 0.5));
    r.fa = (float)rp->bg_color.alpha;
    r.rotation_angle = rp->rotation_angle;
    return r;
}

static void collect_rects(GstNvDsOsd *self, NvDsBatchMeta *batch, GArray *out)
{
    if (!self->display_bbox || !batch)
        return;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            if (!obj)
                continue;
            OsdGpuRect r = gpu_rect_from_meta(&obj->rect_params);
            g_array_append_val(out, r);
        }
        for (NvDisplayMetaList *dl = frame->display_meta_list; dl; dl = dl->next) {
            NvDsDisplayMeta *dm = (NvDsDisplayMeta *)dl->data;
            if (!dm)
                continue;
            guint nrect = dm->num_rects;
            if (nrect > MAX_ELEMENTS_IN_DISPLAY_META)
                nrect = MAX_ELEMENTS_IN_DISPLAY_META;
            for (guint i = 0; i < nrect; i++) {
                OsdGpuRect r = gpu_rect_from_meta(&dm->rect_params[i]);
                g_array_append_val(out, r);
            }
        }
    }
}

static int collect_texts(GstNvDsOsd *self, NvDsBatchMeta *batch, OsdGpuText *out, int cap)
{
    int n = 0;
    if (!self->display_text || !batch)
        return 0;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl && n < cap; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol && n < cap; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            OsdTextSpec spec;
            OsdGpuText *t;
            if (!obj)
                continue;
            spec_from_text_params(&spec, &obj->text_params);
            if (!spec.text)
                continue;
            t = &out[n++];
            memset(t, 0, sizeof(*t));
            t->x = spec.x;
            t->y = spec.y;
            t->text = spec.text;
            t->font_size = spec.font_size;
            t->r = spec.r;
            t->g = spec.g;
            t->b = spec.b;
            t->a = spec.a;
            t->has_bg = spec.has_bg;
            t->br = spec.br;
            t->bg = spec.bg;
            t->bb = spec.bb;
            t->ba = spec.ba;
            t->font_name = spec.font_name;
        }
        for (NvDisplayMetaList *dl = frame->display_meta_list; dl && n < cap; dl = dl->next) {
            NvDsDisplayMeta *dm = (NvDsDisplayMeta *)dl->data;
            guint nlab;
            if (!dm)
                continue;
            nlab = dm->num_labels;
            if (nlab > MAX_ELEMENTS_IN_DISPLAY_META)
                nlab = MAX_ELEMENTS_IN_DISPLAY_META;
            for (guint i = 0; i < nlab && n < cap; i++) {
                OsdTextSpec spec;
                OsdGpuText *t;
                spec_from_text_params(&spec, &dm->text_params[i]);
                if (!spec.text)
                    continue;
                t = &out[n++];
                memset(t, 0, sizeof(*t));
                t->x = spec.x;
                t->y = spec.y;
                t->text = spec.text;
                t->font_size = spec.font_size;
                t->r = spec.r;
                t->g = spec.g;
                t->b = spec.b;
                t->a = spec.a;
                t->has_bg = spec.has_bg;
                t->br = spec.br;
                t->bg = spec.bg;
                t->bb = spec.bb;
                t->ba = spec.ba;
                t->font_name = spec.font_name;
            }
        }
    }
    return n;
}

/* Labels one HIP draw takes. A frame with more draws on the host instead of
 * losing the rest. */
#define OSD_GPU_MAX_TEXTS 256

/* 0 drawn, 1 too many labels for one HIP draw, -1 HIP failure. */
static int draw_from_batch_gpu(GstNvDsOsd *self, GstVideoFrame *f, NvDsBatchMeta *batch)
{
    OsdGpuText texts[OSD_GPU_MAX_TEXTS + 1];
    int nt = collect_texts(self, batch, texts, OSD_GPU_MAX_TEXTS + 1);
    if (nt > OSD_GPU_MAX_TEXTS)
        return 1;
    GArray *rects = g_array_new(FALSE, FALSE, sizeof(OsdGpuRect));
    collect_rects(self, batch, rects);
    int n = (int)rects->len;
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    if (n == 0 && nt == 0) {
        g_array_free(rects, TRUE);
        return 0;
    }
    if (fmt == GST_VIDEO_FORMAT_RGBA) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        int stride = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        int rc = osd_gpu_draw_rgba(p, w, h, stride, (int)self->gpu_id,
                                   (const OsdGpuRect *)rects->data, n, texts, nt);
        g_array_free(rects, TRUE);
        return rc;
    }
    if (fmt == GST_VIDEO_FORMAT_BGRx) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        int stride = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        guint8 *tmp = (guint8 *)g_malloc((gsize)w * (gsize)h * 4);
        if (!tmp) {
            g_array_free(rects, TRUE);
            return -1;
        }
        for (int y = 0; y < h; y++) {
            guint8 *row = p + y * stride;
            guint8 *d = tmp + y * w * 4;
            for (int x = 0; x < w; x++) {
                d[x * 4 + 0] = row[x * 4 + 2];
                d[x * 4 + 1] = row[x * 4 + 1];
                d[x * 4 + 2] = row[x * 4 + 0];
                d[x * 4 + 3] = 255;
            }
        }
        int rc = osd_gpu_draw_rgba(tmp, w, h, w * 4, (int)self->gpu_id,
                                   (const OsdGpuRect *)rects->data, n, texts, nt);
        if (rc == 0) {
            for (int y = 0; y < h; y++) {
                guint8 *row = p + y * stride;
                guint8 *s = tmp + y * w * 4;
                for (int x = 0; x < w; x++) {
                    row[x * 4 + 0] = s[x * 4 + 2];
                    row[x * 4 + 1] = s[x * 4 + 1];
                    row[x * 4 + 2] = s[x * 4 + 0];
                }
            }
        }
        g_free(tmp);
        g_array_free(rects, TRUE);
        return rc;
    }
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *tmp = (guint8 *)g_malloc((gsize)w * (gsize)h * 4);
        if (!tmp) {
            g_array_free(rects, TRUE);
            return -1;
        }
        nv12_to_rgba(f, tmp);
        int rc = osd_gpu_draw_rgba(tmp, w, h, w * 4, (int)self->gpu_id,
                                   (const OsdGpuRect *)rects->data, n, texts, nt);
        if (rc == 0)
            rgba_to_nv12(f, tmp);
        g_free(tmp);
        g_array_free(rects, TRUE);
        return rc;
    }
    g_array_free(rects, TRUE);
    return -1;
}
#endif

static void draw_masks_from_batch(GstNvDsOsd *self, GstVideoFrame *f, NvDsBatchMeta *batch)
{
    if (!self->display_mask || !batch)
        return;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = fl->data;
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = ol->data;
            if (!obj)
                continue;
            const NvOSD_MaskParams *mask = &obj->mask_params;
            gint rw = (gint)obj->rect_params.width;
            gint rh = (gint)obj->rect_params.height;
            size_t count = (size_t)mask->width * mask->height;
            if (!mask->data || !mask->width || !mask->height || rw <= 0 || rh <= 0 ||
                mask->size / sizeof(float) < count)
                continue;
            NvOSD_ColorParams color = obj->rect_params.border_color;
            color.alpha = 0.35;
            float threshold = mask->threshold > 0.f ? mask->threshold : 0.5f;
            for (gint y = 0; y < rh; y++) {
                guint my = (guint)y * mask->height / (guint)rh;
                for (gint x = 0; x < rw; x++) {
                    guint mx = (guint)x * mask->width / (guint)rw;
                    if (mask->data[my * mask->width + mx] > threshold)
                        put_pixel(f, (gint)obj->rect_params.left + x,
                                  (gint)obj->rect_params.top + y, &color);
                }
            }
        }
    }
}

static void draw_from_batch(GstNvDsOsd *self, GstVideoFrame *f, NvDsBatchMeta *batch)
{
    if (!self->display_bbox || !batch)
        return;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl != NULL; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol != NULL; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            if (obj)
                draw_any_rect(f, &obj->rect_params);
        }
        for (NvDisplayMetaList *dl = frame->display_meta_list; dl != NULL; dl = dl->next) {
            NvDsDisplayMeta *dm = (NvDsDisplayMeta *)dl->data;
            if (!dm)
                continue;
            guint n = dm->num_rects;
            if (n > MAX_ELEMENTS_IN_DISPLAY_META)
                n = MAX_ELEMENTS_IN_DISPLAY_META;
            for (guint i = 0; i < n; i++)
                draw_any_rect(f, &dm->rect_params[i]);
        }
    }
}

G_LOCK_DEFINE_STATIC(osd_trace);

static void trace_batch(GstNvDsOsd *self, GstBuffer *buf, NvDsBatchMeta *batch)
{
    const char *path = g_getenv("PARALLEL_INFERENCE_TRACE_PATH");
    if (!path || !*path)
        return;

    G_LOCK(osd_trace);
    FILE *out = fopen(path, "a");
    if (!out) {
        G_UNLOCK(osd_trace);
        return;
    }
    if (!self->trace_runtime_recorded) {
        fprintf(out, "OUTPUT\t%s\n", GST_OBJECT_NAME(self));
        GstPad *sink = GST_BASE_TRANSFORM_SINK_PAD(self);
        GstCaps *caps = gst_pad_get_current_caps(sink);
        gchar *text = caps ? gst_caps_to_string(caps) : NULL;
        fprintf(out, "RUNTIME\tCAPS\t%s\n", text ? text : "unknown");
        g_free(text);
        if (caps)
            gst_caps_unref(caps);

        GString *memory = g_string_new(NULL);
        guint count = gst_buffer_n_memory(buf);
        g_string_printf(memory, "blocks=%u", count);
        for (guint i = 0; i < count; i++) {
            GstMemory *block = gst_buffer_peek_memory(buf, i);
            const char *allocator =
                block && block->allocator ? GST_OBJECT_NAME(block->allocator) : "none";
            g_string_append_printf(memory, ";allocator=%s", allocator ? allocator : "unnamed");
        }
        fprintf(out, "RUNTIME\tMEMORY\t%s\n", memory->str);
        g_string_free(memory, TRUE);

        GstElementFactory *factory = gst_element_get_factory(GST_ELEMENT(self));
        const char *factory_name =
            factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : NULL;
        const char *plugin_name =
            factory ? gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(factory)) : NULL;
        fprintf(out, "RUNTIME\tPLUGIN\t%s;plugin=%s\n", factory_name ? factory_name : "unknown",
                plugin_name ? plugin_name : "unknown");
        fprintf(out, "RUNTIME\tDEVICE_PROPERTY\t%u\n", self->gpu_id);
        self->trace_runtime_recorded = TRUE;
    }
    for (NvDsMetaList *frame_node = batch->frame_meta_list; frame_node;
         frame_node = frame_node->next) {
        NvDsFrameMeta *frame = frame_node->data;
        if (!frame)
            continue;
        for (NvDsMetaList *object_node = frame->obj_meta_list; object_node;
             object_node = object_node->next) {
            NvDsObjectMeta *object = object_node->data;
            if (object)
                fprintf(out, "OBJECT\t%u\t%u\t%d\n", frame->frame_num, frame->source_id,
                        object->unique_component_id);
        }
    }
    fclose(out);
    G_UNLOCK(osd_trace);
}

static void trace_pose_batch(NvDsBatchMeta *batch)
{
    const char *path = g_getenv("BODYPOSE_3D_TRACE_PATH");
    if (!path || !*path)
        return;
    FILE *out = fopen(path, "a");
    if (!out)
        return;
    for (NvDsMetaList *frame_node = batch->frame_meta_list; frame_node;
         frame_node = frame_node->next) {
        NvDsFrameMeta *frame = frame_node->data;
        if (!frame)
            continue;
        guint lines = 0;
        for (NvDisplayMetaList *dl = frame->display_meta_list; dl; dl = dl->next) {
            NvDsDisplayMeta *display = dl->data;
            if (display)
                lines += display->num_lines;
        }
        fprintf(out, "BODYPOSE_3D_SKELETON frame=%d lines=%u\n", frame->frame_num, lines);
        for (NvDsUserMetaList *ul = frame->frame_user_meta_list; ul; ul = ul->next) {
            NvDsUserMeta *user = ul->data;
            if (!user || user->base_meta.meta_type != NVDS_EVENT_MSG_META)
                continue;
            NvDsEventMsgMeta *msg = user->user_meta_data;
            if (!msg || !msg->pose.joints || msg->pose.num_joints <= 0)
                continue;
            fprintf(out, "BODYPOSE_3D_BROKER frame=%d object_id=%llu n=%d pose3d=", msg->frameId,
                    (unsigned long long)msg->trackingId, msg->pose.num_joints);
            for (int joint = 0; joint < msg->pose.num_joints; joint++) {
                NvDsJoint *point = &msg->pose.joints[joint];
                fprintf(out, "%s%.6f,%.6f,%.6f,%.6f", joint ? "," : "", point->x, point->y,
                        point->z, point->confidence);
            }
            fprintf(out, "\n");
        }
    }
    fclose(out);
}

static GQuark host_copy_quark(void)
{
    return g_quark_from_static_string("nvbufsurface-host-copy");
}

/* The NvBufSurface of an NVMM buffer whose pixels live in device memory. Such
 * a surface is the frame: the buffer's GstMemory is either the surface struct
 * (nvstreammux device output) or a host copy that device consumers ignore. */
static NvBufSurface *buffer_surface(GstBuffer *buf)
{
    NvBufSurface *s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                g_quark_from_static_string("nvbufsurface"));
    if (!s)
        s = gst_nv_mux_surface_meta_peek(buf);
    if (!s || s->memType == NVBUF_MEM_SYSTEM || !s->surfaceList || s->numFilled < 1 ||
        !s->surfaceList[0].dataPtr)
        return NULL;
    return s;
}

static NvBufSurface *device_surface(GstNvDsOsd *self, GstBuffer *buf)
{
    /* System-memory caps carry the pixels in the GstMemory. */
    return self->nvmm_in ? buffer_surface(buf) : NULL;
}

static gboolean map_surface_frame(GstNvDsOsd *self, NvBufSurfaceParams *sp, GstVideoFrame *frame,
                                  GstMapFlags flags);

/* System-memory caps with a device surface of the same frame beside the
 * host pixels (nvmultistreamtiler output): an NVMM consumer further down
 * reads the surface, so it gets the drawn host frame too. A surface of
 * another layout (metadata copied from an earlier NVMM buffer) is left. */
static void write_back_to_surface(GstNvDsOsd *self, GstVideoFrame *frame)
{
    NvBufSurface *s = buffer_surface(frame->buffer);
    if (!s || NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_WRITE) != 0)
        return;
    GstVideoFrame dst;
    gboolean ok = map_surface_frame(self, &s->surfaceList[0], &dst, GST_MAP_WRITE);
    if (ok) {
        ok = gst_video_frame_copy(&dst, frame);
        gst_video_frame_unmap(&dst);
    }
    if (NvBufSurfaceUnMap(s, 0, -1) != 0 || !ok)
        GST_DEBUG_OBJECT(self, "device surface beside the host frame not updated");
}

static void draw_frame(GstNvDsOsd *self, GstVideoFrame *frame, NvDsBatchMeta *batch)
{
    blur_objects(self, frame, batch);
    draw_masks_from_batch(self, frame, batch);

#ifdef HAVE_NVLL_OSD_HIP
    if (self->process_mode == MODE_GPU && osd_gpu_available()) {
        int rc = draw_from_batch_gpu(self, frame, batch);
        if (rc == 0) {
            /* Lines, arrows, circles and the clock have no HIP kernel here
             * (DS: cuosd_draw_line/arrow/circle/clock); they draw on this
             * host frame after the HIP draw. */
            draw_shapes_from_batch(self, frame, batch);
            draw_clock(self, frame);
            return;
        }
        if (rc < 0 && !self->gpu_fallback_warned) {
            GST_WARNING_OBJECT(self, "HIP OSD draw failed; falling back to CPU");
            self->gpu_fallback_warned = TRUE;
        }
    }
    else if (self->process_mode != MODE_CPU && !self->gpu_fallback_warned) {
        GST_WARNING_OBJECT(self, "process-mode=%d: no HIP device; CPU fallback",
                           (int)self->process_mode);
        self->gpu_fallback_warned = TRUE;
    }
#else
    if (self->process_mode != MODE_CPU && !self->gpu_fallback_warned) {
        GST_WARNING_OBJECT(self,
                           "process-mode=%d requested but HIP OSD (packet A3) is not available; "
                           "falling back to CPU",
                           (int)self->process_mode);
        self->gpu_fallback_warned = TRUE;
    }
#endif

    draw_from_batch(self, frame, batch);
    draw_shapes_from_batch(self, frame, batch);
    draw_texts_from_batch(self, frame, batch);
    draw_clock(self, frame);
}

/* Draws the frame metas whose batch_id is slot onto frame, each with the
 * batch's frame list cut to that frame meta for the draw. */
static void draw_slot(GstNvDsOsd *self, GstVideoFrame *frame, NvDsBatchMeta *batch, guint slot)
{
    NvDsFrameMetaList *all = batch->frame_meta_list;
    for (NvDsFrameMetaList *l = all; l; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        if (!fm || fm->batch_id != slot)
            continue;
        GList one = {fm, NULL, NULL};
        batch->frame_meta_list = &one;
        draw_frame(self, frame, batch);
    }
    batch->frame_meta_list = all;
}

/* A host frame: the whole batch (slot < 0), or only the frame metas of one
 * surface of a batch. */
static GstFlowReturn draw_host(GstNvDsOsd *self, GstVideoFrame *frame, gint slot)
{
    GstBuffer *buf = frame->buffer;
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch)
        return GST_FLOW_OK;
    trace_batch(self, buf, batch);
    trace_pose_batch(batch);
    if (self->display_mask && self->process_mode == MODE_CPU)
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), host_copy_quark(), GINT_TO_POINTER(1),
                                  NULL);
    if (slot < 0)
        draw_frame(self, frame, batch);
    else
        draw_slot(self, frame, batch, (guint)slot);
    if (!self->nvmm_in)
        write_back_to_surface(self, frame);
    return GST_FLOW_OK;
}

static GstFlowReturn gst_nvds_osd_transform_frame_ip(GstVideoFilter *filter, GstVideoFrame *frame)
{
    return draw_host(GST_NVDSOSD(filter), frame, -1);
}

/* A host view of one mapped frame of a surface (one GstMemory per plane). */
static gboolean map_surface_frame(GstNvDsOsd *self, NvBufSurfaceParams *sp, GstVideoFrame *frame,
                                  GstMapFlags flags)
{
    const GstVideoInfo *info = &GST_VIDEO_FILTER(self)->in_info;
    guint planes = sp->planeParams.num_planes;
    gsize offset[GST_VIDEO_MAX_PLANES] = {0};
    gint stride[GST_VIDEO_MAX_PLANES] = {0};
    gsize total = 0;
    if (planes != GST_VIDEO_INFO_N_PLANES(info) || sp->width != (guint)GST_VIDEO_INFO_WIDTH(info) ||
        sp->height != (guint)GST_VIDEO_INFO_HEIGHT(info) ||
        sp->planeParams.bytesPerPix[0] != (guint)GST_VIDEO_INFO_COMP_PSTRIDE(info, 0))
        return FALSE;
    GstBuffer *view = gst_buffer_new();
    for (guint p = 0; p < planes; p++) {
        gsize size = (gsize)sp->planeParams.pitch[p] * sp->planeParams.height[p];
        if (!sp->mappedAddr.addr[p] || size == 0) {
            gst_buffer_unref(view);
            return FALSE;
        }
        gst_buffer_append_memory(
            view, gst_memory_new_wrapped(0, sp->mappedAddr.addr[p], size, 0, size, NULL, NULL));
        offset[p] = total;
        stride[p] = (gint)sp->planeParams.pitch[p];
        total += size;
    }
    gst_buffer_add_video_meta_full(view, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_INFO_FORMAT(info),
                                   GST_VIDEO_INFO_WIDTH(info), GST_VIDEO_INFO_HEIGHT(info), planes,
                                   offset, stride);
    gboolean ok = gst_video_frame_map(frame, info, view, flags);
    gst_buffer_unref(view); /* the mapped frame holds its own reference */
    return ok;
}

#ifdef HAVE_NVLL_OSD_HIP
static OsdGpuColor device_color(const NvOSD_ColorParams *color)
{
    OsdGpuColor result;
    color_u8(color, &result.r, &result.g, &result.b, &result.a);
    return result;
}

static void append_segment(GArray *shapes, double x0, double y0, double x1, double y1, double width,
                           OsdGpuColor color)
{
    OsdGpuShape shape = {.geometry.segment = {x0, y0, x1, y1, width}, .color = color};
    g_array_append_val(shapes, shape);
}

static void append_arrow_head(GArray *shapes, double x0, double y0, double x1, double y1,
                              double width, OsdGpuColor color)
{
    ArrowHead head = arrow_head_points(x0, y0, x1, y1);
    append_segment(shapes, x1, y1, head.lx, head.ly, width, color);
    append_segment(shapes, x1, y1, head.rx, head.ry, width, color);
}

static void collect_shapes(NvDsBatchMeta *batch, GArray *shapes)
{
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = fl->data;
        if (!frame)
            continue;
        for (NvDisplayMetaList *dl = frame->display_meta_list; dl; dl = dl->next) {
            NvDsDisplayMeta *dm = dl->data;
            if (!dm)
                continue;
            for (guint i = 0; i < MIN(dm->num_lines, MAX_ELEMENTS_IN_DISPLAY_META); i++) {
                const NvOSD_LineParams *line = &dm->line_params[i];
                append_segment(shapes, line->x1, line->y1, line->x2, line->y2, line->line_width,
                               device_color(&line->line_color));
            }
            for (guint i = 0; i < MIN(dm->num_arrows, MAX_ELEMENTS_IN_DISPLAY_META); i++) {
                const NvOSD_ArrowParams *arrow = &dm->arrow_params[i];
                if (arrow->arrow_width > OSD_MAX_BORDER_WIDTH)
                    continue;
                gboolean reverse = arrow->arrow_head == START_HEAD;
                double x0 = (gint)(reverse ? arrow->x2 : arrow->x1);
                double y0 = (gint)(reverse ? arrow->y2 : arrow->y1);
                double x1 = (gint)(reverse ? arrow->x1 : arrow->x2);
                double y1 = (gint)(reverse ? arrow->y1 : arrow->y2);
                OsdGpuColor color = device_color(&arrow->arrow_color);
                append_segment(shapes, x0, y0, x1, y1, arrow->arrow_width, color);
                append_arrow_head(shapes, x0, y0, x1, y1, arrow->arrow_width, color);
                if (arrow->arrow_head == BOTH_HEAD)
                    append_arrow_head(shapes, x1, y1, x0, y0, arrow->arrow_width, color);
            }
            for (guint i = 0; i < MIN(dm->num_circles, MAX_ELEMENTS_IN_DISPLAY_META); i++) {
                const NvOSD_CircleParams *circle = &dm->circle_params[i];
                OsdGpuShape shape = {
                    .geometry.circle = {circle->xc, circle->yc, circle->radius,
                                        circle->circle_width ? circle->circle_width : 2},
                    .color = device_color(&circle->circle_color),
                    .is_circle = TRUE,
                };
                if (circle->has_bg_color)
                    shape.fill = device_color(&circle->bg_color);
                g_array_append_val(shapes, shape);
            }
        }
    }
}

static void collect_blurs(GstNvDsOsd *self, NvDsBatchMeta *batch, GArray *blurs)
{
    if (!self->blur_bbox)
        return;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = fl->data;
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = ol->data;
            if (!obj || !blur_wanted(self, obj))
                continue;
            const NvOSD_RectParams *r = &obj->rect_params;
            OsdGpuBlur blur = {
                .left = (gint)r->left,
                .top = (gint)r->top,
                .right = (gint)(r->left + r->width),
                .bottom = (gint)(r->top + r->height),
            };
            if ((int64_t)blur.right - blur.left < 3 || (int64_t)blur.bottom - blur.top < 3)
                continue;
            const NvOSD_MaskParams *mask = blur_mask(self, obj);
            if (!mask) {
                memset(blur.mask_rows, 0xff, sizeof(blur.mask_rows));
            }
            else {
                for (gint y = 0; y < OSD_BLUR_GRID; y++)
                    for (gint x = 0; x < OSD_BLUR_GRID; x++)
                        if (blur_mask_covers(mask, x, y))
                            blur.mask_rows[y] |= UINT32_C(1) << x;
            }
            g_array_append_val(blurs, blur);
        }
    }
}

static gboolean device_draw_only(GstNvDsOsd *self, NvDsBatchMeta *batch)
{
    if (!self->display_mask)
        return TRUE;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = fl->data;
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = ol->data;
            if (obj && obj->mask_params.data)
                return FALSE;
        }
    }
    return TRUE;
}

static GstFlowReturn draw_on_device(GstNvDsOsd *self, NvBufSurface *s, guint index,
                                    NvDsBatchMeta *batch)
{
    const GstVideoInfo *info = &GST_VIDEO_FILTER(self)->in_info;
    NvBufSurfaceParams *sp = &s->surfaceList[index];
    if (self->process_mode != MODE_GPU || GST_VIDEO_INFO_FORMAT(info) != GST_VIDEO_FORMAT_RGBA ||
        (s->memType != NVBUF_MEM_CUDA_DEVICE && s->memType != NVBUF_MEM_CUDA_UNIFIED) ||
        sp->width != (guint)GST_VIDEO_INFO_WIDTH(info) ||
        sp->height != (guint)GST_VIDEO_INFO_HEIGHT(info) || !osd_gpu_available() ||
        !device_draw_only(self, batch))
        return GST_FLOW_NOT_SUPPORTED;
    OsdGpuText texts[OSD_GPU_MAX_TEXTS + 1];
    int nt = collect_texts(self, batch, texts, OSD_GPU_MAX_TEXTS + 1);
    if (nt > OSD_GPU_MAX_TEXTS)
        return GST_FLOW_NOT_SUPPORTED;
    char clock[64];
    OsdTextSpec spec;
    OsdGpuText clock_label;
    gboolean show_clock = clock_text(self, clock, sizeof(clock), &spec);
    if (show_clock)
        clock_label = (OsdGpuText){
            .x = spec.x,
            .y = spec.y,
            .text = spec.text,
            .font_size = spec.font_size,
            .font_name = spec.font_name,
            .r = spec.r,
            .g = spec.g,
            .b = spec.b,
            .a = spec.a,
        };
    GArray *rects = self->device_rects;
    GArray *shapes = self->device_shapes;
    GArray *blurs = self->device_blurs;
    g_array_set_size(rects, 0);
    g_array_set_size(shapes, 0);
    g_array_set_size(blurs, 0);
    collect_rects(self, batch, rects);
    collect_shapes(batch, shapes);
    collect_blurs(self, batch, blurs);
    int rc;
    if (shapes->len || blurs->len || show_clock) {
        const OsdGpuOverlays overlays = {
            .rects = (const OsdGpuRect *)rects->data,
            .nrects = (int)rects->len,
            .texts = texts,
            .ntexts = nt,
            .shapes = (const OsdGpuShape *)shapes->data,
            .nshapes = (int)shapes->len,
            .blurs = (const OsdGpuBlur *)blurs->data,
            .nblurs = (int)blurs->len,
            .clock = show_clock ? &clock_label : NULL,
            .blur_scratch = &self->blur_scratch,
        };
        rc = osd_gpu_draw_rgba_device_overlays(sp->dataPtr, (int)sp->width, (int)sp->height,
                                               (int)sp->pitch, (int)self->gpu_id, &overlays);
    }
    else {
        rc = osd_gpu_draw_rgba_device(sp->dataPtr, (int)sp->width, (int)sp->height, (int)sp->pitch,
                                      (int)self->gpu_id, (const OsdGpuRect *)rects->data,
                                      (int)rects->len, texts, nt);
    }
    if (rc == OSD_GPU_DRAW_INCOMPLETE) {
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Unable to draw on the NVMM surface"),
                          ("HIP left an incomplete overlay on the device surface"));
        return GST_FLOW_ERROR;
    }
    if (rc != 0 && !self->gpu_fallback_warned) {
        GST_WARNING_OBJECT(self,
                           "HIP OSD draw on the device surface failed; drawing on a host map");
        self->gpu_fallback_warned = TRUE;
    }
    return rc == 0 ? GST_FLOW_OK : GST_FLOW_NOT_SUPPORTED;
}
#endif

/* Supported GPU overlays draw in device memory. The host fallback writes
 * changes to the surface on unmap. */
static GstFlowReturn draw_surface_frame(GstNvDsOsd *self, NvBufSurface *s, guint index,
                                        NvDsBatchMeta *batch)
{
#ifdef HAVE_NVLL_OSD_HIP
    GstFlowReturn flow = draw_on_device(self, s, index, batch);
    if (flow != GST_FLOW_NOT_SUPPORTED)
        return flow;
#endif
    if (NvBufSurfaceMap(s, (int)index, -1, NVBUF_MAP_READ_WRITE) != 0) {
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Unable to map info from buffer"),
                          ("cannot map the NVMM surface"));
        return GST_FLOW_ERROR;
    }
    GstVideoFrame frame;
    gboolean mapped = map_surface_frame(self, &s->surfaceList[index], &frame, GST_MAP_READWRITE);
    if (mapped) {
        draw_frame(self, &frame, batch);
        gst_video_frame_unmap(&frame);
    }
    if (NvBufSurfaceUnMap(s, (int)index, -1) != 0 || !mapped) {
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Unable to draw on the NVMM surface"),
                          ("surface layout differs from the caps or write-back failed"));
        return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}

/* DS draws on the NVMM surface itself, each frame meta on
 * surfaceList[batch_id] (nvdsmeta.h). A single-surface buffer
 * (nvmultistreamtiler output) takes the whole batch. The surface then holds
 * the overlay, so a host copy the buffer carried is stale. */
static GstFlowReturn draw_surface(GstNvDsOsd *self, GstBuffer *buf, NvBufSurface *s)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_FLOW_OK;
    trace_batch(self, buf, batch);
    trace_pose_batch(batch);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), host_copy_quark(), NULL, NULL);
    if (s->numFilled == 1)
        return draw_surface_frame(self, s, 0, batch);
    /* One draw per frame meta with the frame list cut to it. */
    NvDsFrameMetaList *all = batch->frame_meta_list;
    GstFlowReturn ret = GST_FLOW_OK;
    for (NvDsFrameMetaList *l = all; l && ret == GST_FLOW_OK; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        if (!fm)
            continue;
        if (fm->batch_id >= s->numFilled) {
            GST_WARNING_OBJECT(self, "frame batch_id %u has no surface (numFilled %u); skipped",
                               fm->batch_id, s->numFilled);
            continue;
        }
        GList one = {fm, NULL, NULL};
        batch->frame_meta_list = &one;
        ret = draw_surface_frame(self, s, fm->batch_id, batch);
    }
    batch->frame_meta_list = all;
    return ret;
}

/* NVMM in, system memory out: the device surface is the frame to copy. */
static gboolean copy_from_surface(GstNvDsOsd *self, NvBufSurface *s, GstVideoFrame *out)
{
    if (NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) != 0)
        return FALSE;
    GstVideoFrame in;
    gboolean ok = map_surface_frame(self, &s->surfaceList[0], &in, GST_MAP_READ);
    if (ok) {
        ok = gst_video_frame_copy(out, &in);
        gst_video_frame_unmap(&in);
    }
    return NvBufSurfaceUnMap(s, 0, -1) == 0 && ok;
}

/* NVMM in, system memory out: the device surface is the frame. The input is
 * not mapped as a video frame, since its only memory can be the
 * NvBufSurface descriptor (nvmultistreamtiler output). */
static GstFlowReturn transform_from_surface(GstNvDsOsd *self, NvBufSurface *s, GstBuffer *out)
{
    GstVideoFrame out_frame;
    GstFlowReturn ret;
    if (!gst_video_frame_map(&out_frame, &GST_VIDEO_FILTER(self)->out_info, out,
                             GST_MAP_READWRITE)) {
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Unable to map info from buffer"),
                          ("cannot map the system-memory output frame"));
        return GST_FLOW_ERROR;
    }
    if (!copy_from_surface(self, s, &out_frame)) {
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("Unable to map info from buffer"),
                          ("cannot copy the frame from the NVMM surface"));
        ret = GST_FLOW_ERROR;
    }
    /* A system-memory frame out of a batch is its first surface. */
    else if (s->numFilled > 1)
        ret = draw_host(self, &out_frame, 0);
    else
        ret = gst_nvds_osd_transform_frame_ip(GST_VIDEO_FILTER(self), &out_frame);
    gst_video_frame_unmap(&out_frame);
    return ret;
}

/* The element is never in place (instance_init), so NVMM to NVMM reaches
 * transform with the input as output (prepare_output_buffer below). */
static GstFlowReturn gst_nvds_osd_transform(GstBaseTransform *base, GstBuffer *in, GstBuffer *out)
{
    GstNvDsOsd *self = GST_NVDSOSD(base);
    NvBufSurface *s = device_surface(self, in);
    if (s && in == out)
        return draw_surface(self, in, s);
    if (s)
        return transform_from_surface(self, s, out);
    return GST_BASE_TRANSFORM_CLASS(gst_nvds_osd_parent_class)->transform(base, in, out);
}

/* NVMM on both sides (set_info keeps format and size equal): draw in place on
 * the shared surface, as DS does, instead of letting GstBaseTransform copy a
 * buffer it cannot make writable into a downstream buffer. */
static GstFlowReturn gst_nvds_osd_prepare_output_buffer(GstBaseTransform *base, GstBuffer *in,
                                                        GstBuffer **out)
{
    GstNvDsOsd *self = GST_NVDSOSD(base);
    if (self->nvmm_out && device_surface(self, in)) {
        *out = in;
        return GST_FLOW_OK;
    }
    return GST_BASE_TRANSFORM_CLASS(gst_nvds_osd_parent_class)
        ->prepare_output_buffer(base, in, out);
}

static void osd_append_memory(GstCaps *dest, GstStructure *fields, gboolean nvmm)
{
    GstCaps *one = gst_caps_new_full(fields, NULL);
    if (nvmm)
        gst_caps_set_features(one, 0, gst_caps_features_new("memory:NVMM", NULL));
    else
        gst_caps_set_features(one, 0, gst_caps_features_new_empty());
    gst_caps_append(dest, one);
}

/* Sink caps stay memory:NVMM when the src peer is system memory, so a tee
 * does not download every branch. Format and size still follow the other
 * side. A system-memory-only filter on the sink query is widened so it
 * cannot strip NVMM. */
static GstCaps *gst_nvds_osd_transform_caps(GstBaseTransform *base, GstPadDirection direction,
                                            GstCaps *caps, GstCaps *filter)
{
    GstCaps *tmpl;
    GstCaps *out;
    GstCaps *allowed;
    gboolean nvmm_first = TRUE;

    GstNvDsOsd *self = GST_NVDSOSD(base);
    tmpl = gst_static_pad_template_get_caps(direction == GST_PAD_SRC ? &sink_tmpl : &src_tmpl);
    out = gst_caps_new_empty();
    if (!caps || gst_caps_is_empty(caps) || gst_caps_is_any(caps)) {
        gst_caps_append(out, gst_caps_ref(tmpl));
    }
    else {
        if (direction == GST_PAD_SINK) {
            const GstCapsFeatures *feat = gst_caps_get_features(caps, 0);
            gboolean in_nvmm = feat && gst_caps_features_contains(feat, "memory:NVMM");
            gboolean filter_wants_nvmm = FALSE;
            if (filter && !gst_caps_is_any(filter)) {
                guint fn = gst_caps_get_size(filter);
                for (guint i = 0; i < fn; i++) {
                    const GstCapsFeatures *ff = gst_caps_get_features(filter, i);
                    if (!ff || gst_caps_features_is_any(ff) ||
                        gst_caps_features_contains(ff, "memory:NVMM")) {
                        filter_wants_nvmm = TRUE;
                        break;
                    }
                }
            }
            nvmm_first = self->display_mask && self->process_mode == MODE_CPU
                             ? FALSE
                             : in_nvmm || filter_wants_nvmm;
        }
        guint n = gst_caps_get_size(caps);
        for (guint i = 0; i < n; i++) {
            const GstStructure *src = gst_caps_get_structure(caps, i);
            GstStructure *first;
            GstStructure *second;
            if (!src)
                continue;
            first = gst_structure_copy(src);
            gst_structure_set_name(first, "video/x-raw");
            second = gst_structure_copy(first);
            if (nvmm_first) {
                osd_append_memory(out, first, TRUE);
                osd_append_memory(out, second, FALSE);
            }
            else {
                osd_append_memory(out, first, FALSE);
                osd_append_memory(out, second, TRUE);
            }
        }
    }
    allowed = gst_caps_intersect_full(out, tmpl, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref(out);
    gst_caps_unref(tmpl);
    if (filter && direction == GST_PAD_SRC && !gst_caps_is_any(filter)) {
        GstCaps *wide = gst_caps_copy(filter);
        guint wn = gst_caps_get_size(wide);
        for (guint i = 0; i < wn; i++)
            gst_caps_set_features(wide, i, gst_caps_features_new_any());
        GstCaps *filtered = gst_caps_intersect_full(allowed, wide, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(wide);
        gst_caps_unref(allowed);
        allowed = filtered;
    }
    else if (filter) {
        GstCaps *filtered = gst_caps_intersect_full(allowed, filter, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(allowed);
        allowed = filtered;
    }
    return allowed;
}

/* System memory in (a NVMM input never reaches here: see transform). */
static GstFlowReturn gst_nvds_osd_transform_frame(GstVideoFilter *filter, GstVideoFrame *in_frame,
                                                  GstVideoFrame *out_frame)
{
    if (in_frame->buffer != out_frame->buffer && !gst_video_frame_copy(out_frame, in_frame))
        return GST_FLOW_ERROR;
    return gst_nvds_osd_transform_frame_ip(filter, out_frame);
}

static gboolean gst_nvds_osd_set_info(GstVideoFilter *filter, GstCaps *incaps,
                                      GstVideoInfo *in_info, GstCaps *outcaps,
                                      GstVideoInfo *out_info)
{
    (void)filter;
    (void)incaps;
    (void)outcaps;
    GstCapsFeatures *in_features = gst_caps_get_features(incaps, 0);
    GST_NVDSOSD(filter)->nvmm_in =
        in_features && gst_caps_features_contains(in_features, "memory:NVMM");
    GstCapsFeatures *out_features = gst_caps_get_features(outcaps, 0);
    GST_NVDSOSD(filter)->nvmm_out =
        out_features && gst_caps_features_contains(out_features, "memory:NVMM");
    GstVideoFormat fmt = GST_VIDEO_INFO_FORMAT(in_info);
    if (fmt != GST_VIDEO_INFO_FORMAT(out_info))
        return FALSE;
    if (GST_VIDEO_INFO_WIDTH(in_info) != GST_VIDEO_INFO_WIDTH(out_info) ||
        GST_VIDEO_INFO_HEIGHT(in_info) != GST_VIDEO_INFO_HEIGHT(out_info))
        return FALSE;
    return fmt == GST_VIDEO_FORMAT_RGBA || fmt == GST_VIDEO_FORMAT_NV12 ||
           fmt == GST_VIDEO_FORMAT_BGRx;
}

static GType gst_nvds_osd_process_mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {MODE_CPU, "CPU_MODE", "MODE_CPU"}, {MODE_GPU, "GPU_MODE", "MODE_GPU"}, {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvDsOsdMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static void gst_nvds_osd_set_property(GObject *obj, guint prop_id, const GValue *value,
                                      GParamSpec *pspec)
{
    GstNvDsOsd *self = GST_NVDSOSD(obj);
    switch (prop_id) {
        case PROP_SHOW_CLOCK:
            self->display_clock = g_value_get_boolean(value);
            break;
        case PROP_SHOW_TEXT:
            self->display_text = g_value_get_boolean(value);
            break;
        case PROP_SHOW_BBOX:
            self->display_bbox = g_value_get_boolean(value);
            break;
        case PROP_SHOW_MASK:
            self->display_mask = g_value_get_boolean(value);
            break;
        case PROP_CLOCK_FONT:
            g_free(self->font);
            self->font = g_value_dup_string(value);
            if (!self->font)
                self->font = g_strdup(DEFAULT_FONT);
            break;
        case PROP_CLOCK_FONT_SIZE:
            self->clock_font_size = g_value_get_uint(value);
            break;
        case PROP_CLOCK_X_OFFSET:
            self->x_clock_offset = g_value_get_uint(value);
            break;
        case PROP_CLOCK_Y_OFFSET:
            self->y_clock_offset = g_value_get_uint(value);
            break;
        case PROP_CLOCK_COLOR:
            self->clock_color = g_value_get_uint(value);
            break;
        case PROP_PROCESS_MODE:
            self->process_mode = (NvOSD_Mode)g_value_get_enum(value);
#ifndef HAVE_NVLL_OSD_HIP
            if (self->process_mode != MODE_CPU) {
                GST_WARNING_OBJECT(self, "process-mode=%d: HIP OSD unavailable, CPU fallback",
                                   (int)self->process_mode);
                self->gpu_fallback_warned = TRUE;
            }
#endif
            break;
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_BLUR_GIE_CLASS_IDS:
            g_free(self->blur_gie_class_ids);
            self->blur_gie_class_ids = g_value_dup_string(value);
            parse_blur_pairs(self);
            break;
        case PROP_BLUR_BBOX:
            self->blur_bbox = g_value_get_uint(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvds_osd_get_property(GObject *obj, guint prop_id, GValue *value, GParamSpec *pspec)
{
    GstNvDsOsd *self = GST_NVDSOSD(obj);
    switch (prop_id) {
        case PROP_SHOW_CLOCK:
            g_value_set_boolean(value, self->display_clock);
            break;
        case PROP_SHOW_TEXT:
            g_value_set_boolean(value, self->display_text);
            break;
        case PROP_SHOW_BBOX:
            g_value_set_boolean(value, self->display_bbox);
            break;
        case PROP_SHOW_MASK:
            g_value_set_boolean(value, self->display_mask);
            break;
        case PROP_CLOCK_FONT:
            g_value_set_string(value, self->font ? self->font : DEFAULT_FONT);
            break;
        case PROP_CLOCK_FONT_SIZE:
            g_value_set_uint(value, self->clock_font_size);
            break;
        case PROP_CLOCK_X_OFFSET:
            g_value_set_uint(value, self->x_clock_offset);
            break;
        case PROP_CLOCK_Y_OFFSET:
            g_value_set_uint(value, self->y_clock_offset);
            break;
        case PROP_CLOCK_COLOR:
            g_value_set_uint(value, self->clock_color);
            break;
        case PROP_PROCESS_MODE:
            g_value_set_enum(value, self->process_mode);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_BLUR_GIE_CLASS_IDS:
            g_value_set_string(value, self->blur_gie_class_ids);
            break;
        case PROP_BLUR_BBOX:
            g_value_set_uint(value, self->blur_bbox);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvds_osd_finalize(GObject *obj)
{
    GstNvDsOsd *self = GST_NVDSOSD(obj);
    g_free(self->font);
    g_free(self->blur_gie_class_ids);
    g_array_free(self->blur_pairs, TRUE);
    g_clear_pointer(&self->device_rects, g_array_unref);
#ifdef HAVE_NVLL_OSD_HIP
    g_clear_pointer(&self->device_shapes, g_array_unref);
    g_clear_pointer(&self->device_blurs, g_array_unref);
    if (osd_gpu_blur_scratch_clear(&self->blur_scratch) != 0)
        GST_WARNING_OBJECT(self, "could not release HIP blur scratch memory");
#endif
    G_OBJECT_CLASS(gst_nvds_osd_parent_class)->finalize(obj);
}

static void gst_nvds_osd_class_init(GstNvDsOsdClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);
    GstVideoFilterClass *vfilter = GST_VIDEO_FILTER_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvds_osd_debug, "nvdsosd", 0, "nvdsosd");

    gobject_class->set_property = gst_nvds_osd_set_property;
    gobject_class->get_property = gst_nvds_osd_get_property;
    gobject_class->finalize = gst_nvds_osd_finalize;

    g_object_class_install_property(gobject_class, PROP_SHOW_CLOCK,
                                    g_param_spec_boolean("display-clock", "clock",
                                                         "Whether to display clock", FALSE,
                                                         G_PARAM_READWRITE));
    g_object_class_install_property(gobject_class, PROP_SHOW_TEXT,
                                    g_param_spec_boolean("display-text", "text",
                                                         "Whether to display text", TRUE,
                                                         G_PARAM_READWRITE));
    g_object_class_install_property(gobject_class, PROP_SHOW_BBOX,
                                    g_param_spec_boolean("display-bbox", "text",
                                                         "Whether to display bounding boxes", TRUE,
                                                         G_PARAM_READWRITE));
    g_object_class_install_property(gobject_class, PROP_SHOW_MASK,
                                    g_param_spec_boolean("display-mask", "text",
                                                         "Whether to display instance mask", TRUE,
                                                         G_PARAM_READWRITE));
    g_object_class_install_property(
        gobject_class, PROP_CLOCK_FONT,
        g_param_spec_string("clock-font", "clock-font", "Clock Font to be set", DEFAULT_FONT,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CLOCK_FONT_SIZE,
        g_param_spec_uint("clock-font-size", "clock-font-size", "font size of the clock", 0,
                          MAX_FONT_SIZE, DEFAULT_FONT_SIZE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_CLOCK_X_OFFSET,
        g_param_spec_uint("x-clock-offset", "x-clock-offset", "x-clock-offset", 0, G_MAXUINT, 0,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_CLOCK_Y_OFFSET,
        g_param_spec_uint("y-clock-offset", "y-clock-offset", "y-clock-offset", 0, G_MAXUINT, 0,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_CLOCK_COLOR,
        g_param_spec_uint("clock-color", "clock-color", "clock-color", 0, G_MAXUINT,
                          DEFAULT_CLOCK_COLOR,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_PROCESS_MODE,
        g_param_spec_enum("process-mode", "Process Mode",
                          "Rect and text draw process mode (0=CPU, 1=GPU/HIP when available)",
                          gst_nvds_osd_process_mode_get_type(), DEFAULT_PROCESS_MODE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint("gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT,
                          DEFAULT_GPU_ID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_BLUR_GIE_CLASS_IDS,
        g_param_spec_string(
            "blur-on-gie-class-ids", "Blur on GIE Class Ids",
            "Blur the bbox generated by GIE with the unique ID and class ID", NULL,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_BLUR_BBOX,
        g_param_spec_uint(
            "blur-bbox", "Blur Bbox",
            "Blur mode, (0):Disable, (1)blur the entire bbox area of object,\n"
            "\t\t\t(2)Blur the mask area of object if there is a mask, swith to "
            "Blur_Bbox if no mask.",
            0, 2, 0,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));

    gst_element_class_set_static_metadata(element_class, "NvDsOsd plugin", "NvDsOsd functionality",
                                          "Gstreamer bounding box draw element",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    trans->passthrough_on_same_caps = FALSE;
    trans->transform_ip_on_passthrough = FALSE;
    trans->transform_caps = GST_DEBUG_FUNCPTR(gst_nvds_osd_transform_caps);
    trans->transform = GST_DEBUG_FUNCPTR(gst_nvds_osd_transform);
    trans->prepare_output_buffer = GST_DEBUG_FUNCPTR(gst_nvds_osd_prepare_output_buffer);
    vfilter->set_info = GST_DEBUG_FUNCPTR(gst_nvds_osd_set_info);
    vfilter->transform_frame = GST_DEBUG_FUNCPTR(gst_nvds_osd_transform_frame);
    vfilter->transform_frame_ip = GST_DEBUG_FUNCPTR(gst_nvds_osd_transform_frame_ip);
}

static void gst_nvds_osd_init(GstNvDsOsd *self)
{
    self->display_clock = FALSE;
    self->display_text = TRUE;
    self->display_bbox = TRUE;
    self->display_mask = FALSE;
    self->font = g_strdup(DEFAULT_FONT);
    self->clock_font_size = DEFAULT_FONT_SIZE;
    self->x_clock_offset = 0;
    self->y_clock_offset = 0;
    self->clock_color = DEFAULT_CLOCK_COLOR;
    self->process_mode = DEFAULT_PROCESS_MODE;
    self->gpu_id = DEFAULT_GPU_ID;
    self->blur_gie_class_ids = NULL;
    self->blur_pairs = g_array_new(FALSE, FALSE, sizeof(gint));
#ifdef HAVE_NVLL_OSD_HIP
    self->device_rects = g_array_new(FALSE, FALSE, sizeof(OsdGpuRect));
    self->device_shapes = g_array_new(FALSE, FALSE, sizeof(OsdGpuShape));
    self->device_blurs = g_array_new(FALSE, FALSE, sizeof(OsdGpuBlur));
#endif
    self->blur_bbox = 0;
    self->gpu_fallback_warned = FALSE;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
    /* Default prefer-passthrough puts the downstream system-memory caps
     * ahead of memory:NVMM, so a tee downloads every branch. */
    gst_base_transform_set_prefer_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvds_osd_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdsosd", GST_RANK_PRIMARY, GST_TYPE_NVDSOSD);
}
