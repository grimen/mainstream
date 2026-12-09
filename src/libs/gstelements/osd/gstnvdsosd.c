/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsosd — clean-room GstVideoFilter matching the DS 9.1 gst-nvdsosd
 * property names. v1 draws CPU rectangles on video/x-raw RGBA/NV12/BGRx
 * from NvDsBatchMeta object/display meta.
 * The filter is not in-place. A system-memory display peer must not force
 * a tee'd infer branch off memory:NVMM: the sink can stay NVMM while the
 * src is system memory. The frame is copied, then drawn on the output.
 * process-mode default is CPU (0); GPU (1) uses A3 HIP bbox kernels when
 * nvll_osd_hip_kernels is linked, else CPU fallback. Batch meta is not mutated.
 * mainstream patch (patches/native-osd-trace.patch): optional native metadata trace for upstream apps.
 * mainstream patch (patches/osd-instance-mask.patch): render instance masks from object metadata.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsosd.h"

#include "gstnvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "../mux/mux_surface_meta.h"
#include "nvbufsurface.h"
#include "osd_text.h"
#ifdef HAVE_NVLL_OSD_HIP
#include "osd_gpu.h"
#include <hip/hip_runtime_api.h>
#endif

#include <stdio.h>
#include <string.h>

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
    guint blur_bbox;
    gboolean gpu_fallback_warned;
    gboolean trace_runtime_recorded;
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

static int draw_from_batch_gpu(GstNvDsOsd *self, GstVideoFrame *f, NvDsBatchMeta *batch)
{
    GArray *rects = g_array_new(FALSE, FALSE, sizeof(OsdGpuRect));
    OsdGpuText texts[256];
    collect_rects(self, batch, rects);
    int n = (int)rects->len;
    int nt = collect_texts(self, batch, texts, 256);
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
                draw_rect(f, &obj->rect_params);
        }
        for (NvDisplayMetaList *dl = frame->display_meta_list; dl != NULL; dl = dl->next) {
            NvDsDisplayMeta *dm = (NvDsDisplayMeta *)dl->data;
            if (!dm)
                continue;
            guint n = dm->num_rects;
            if (n > MAX_ELEMENTS_IN_DISPLAY_META)
                n = MAX_ELEMENTS_IN_DISPLAY_META;
            for (guint i = 0; i < n; i++)
                draw_rect(f, &dm->rect_params[i]);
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

static void sync_overlay_for_device(GstNvDsOsd *self, GstBuffer *buf)
{
    if (!self->display_mask || self->process_mode == MODE_CPU)
        return;
    NvBufSurface *surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                      g_quark_from_static_string("nvbufsurface"));
    if (!surface)
        surface = gst_nv_mux_surface_meta_peek(buf);
    if (surface && surface->memType != NVBUF_MEM_SYSTEM) {
#ifdef HAVE_NVLL_OSD_HIP
        if (NvBufSurfaceMapCudaBuffer(surface, 0) == 0) {
            for (guint i = 0; i < surface->numFilled; i++) {
                NvBufSurfaceParams *params = &surface->surfaceList[i];
                for (guint p = 0; p < params->planeParams.num_planes; p++) {
                    const guint8 *src = params->mappedAddr.addr[p];
                    guint8 *dst =
                        (guint8 *)params->mappedAddr.cudaPtr + params->planeParams.offset[p];
                    guint bytes = params->planeParams.width[p] * params->planeParams.bytesPerPix[p];
                    if (!src || !params->mappedAddr.cudaPtr)
                        continue;
                    for (guint y = 0; y < params->planeParams.height[p]; y++) {
                        (void)hipMemcpy(dst + (size_t)y * params->planeParams.pitch[p],
                                        src + (size_t)y * params->planeParams.pitch[p], bytes,
                                        hipMemcpyHostToDevice);
                    }
                }
            }
            (void)NvBufSurfaceUnMapCudaBuffer(surface, 0);
        }
#endif
        (void)NvBufSurfaceSyncForDevice(surface, 0, -1);
    }
}

static GstFlowReturn gst_nvds_osd_transform_frame_ip(GstVideoFilter *filter, GstVideoFrame *frame)
{
    GstNvDsOsd *self = GST_NVDSOSD(filter);
    GstBuffer *buf = frame->buffer;
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch)
        return GST_FLOW_OK;
    trace_batch(self, buf, batch);
    trace_pose_batch(batch);
    draw_masks_from_batch(self, frame, batch);
    if (self->display_mask && self->process_mode == MODE_CPU)
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf),
                                  g_quark_from_static_string("nvbufsurface-host-copy"),
                                  GINT_TO_POINTER(1), NULL);
    sync_overlay_for_device(self, buf);

#ifdef HAVE_NVLL_OSD_HIP
    if (self->process_mode == MODE_GPU && osd_gpu_available()) {
        if (draw_from_batch_gpu(self, frame, batch) == 0)
            return GST_FLOW_OK;
        if (!self->gpu_fallback_warned) {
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
    draw_texts_from_batch(self, frame, batch);
    sync_overlay_for_device(self, buf);
    return GST_FLOW_OK;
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
