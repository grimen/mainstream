/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host (CPU) contract tests for nvvideoconvert.
 *
 * Expected values come from external definitions, not from the converter:
 *  - ITU-R BT.601 limited-range ("studio swing") YUV <-> RGB equations.
 *  - GStreamer raw video format layouts (NV12, I420, UYVY, RGBA, BGRx, RGB,
 *    BGR, GRAY8) as documented for GstVideoFormat.
 *  - Gst-nvvideoconvert properties (DeepStream docs): flip-method names
 *    (1 counterclockwise, 3 clockwise, 5 upper-right-diagonal,
 *    7 upper-left-diagonal, ...), src-crop/dest-crop "left:top:width:height",
 *    interpolation-method (0 nearest, 1 bilinear, 6 default = nearest),
 *    allow-odd-crop, nvbuf-memory-type (2 = cuda-device).
 *  - GstBaseTransform caps/size rules and the NVMM convention that an NVMM
 *    buffer carries an NvBufSurface (includes/nvbufsurface.h).
 */
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <gst/gst.h>
#include <gst/check/gstharness.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include "gstnvvideoconvert.h"
#include "convert.h"
#include "nvbufsurface.h"

/* Diagnostic counters the plugin exports (looked up by name by the apps). */
guint64 gst_nv_convert_va_direct_import_count(void);
guint64 gst_nv_convert_va_host_bridge_count(void);

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- frame helpers (GStreamer format layouts) -------------------------- */

typedef struct {
    GstBuffer *buf;
    GstVideoInfo info;
    GstVideoFrame f;
} Frame;

static void frame_new(Frame *fr, GstVideoFormat fmt, int w, int h)
{
    gst_video_info_set_format(&fr->info, fmt, (guint)w, (guint)h);
    fr->buf = gst_buffer_new_allocate(NULL, fr->info.size, NULL);
    gst_buffer_memset(fr->buf, 0, 0, fr->info.size);
    gboolean ok = gst_video_frame_map(&fr->f, &fr->info, fr->buf, GST_MAP_READWRITE);
    CHECK(ok, "map frame");
}

static void frame_free(Frame *fr)
{
    gst_video_frame_unmap(&fr->f);
    gst_buffer_unref(fr->buf);
}

static guint8 *pl(Frame *fr, int p)
{
    return GST_VIDEO_FRAME_PLANE_DATA(&fr->f, p);
}

static int st(Frame *fr, int p)
{
    return GST_VIDEO_FRAME_PLANE_STRIDE(&fr->f, p);
}

/* Write one YUV sample at (x,y); chroma is shared by the 2x2 (4:2:0) or 2x1
 * (4:2:2) block, so callers fill whole blocks with the same U/V. */
static void put_yuv(Frame *fr, int x, int y, guint8 Y, guint8 U, guint8 V)
{
    switch (GST_VIDEO_INFO_FORMAT(&fr->info)) {
        case GST_VIDEO_FORMAT_NV12:
            pl(fr, 0)[y * st(fr, 0) + x] = Y;
            pl(fr, 1)[(y / 2) * st(fr, 1) + (x & ~1)] = U;
            pl(fr, 1)[(y / 2) * st(fr, 1) + (x & ~1) + 1] = V;
            break;
        case GST_VIDEO_FORMAT_I420:
            pl(fr, 0)[y * st(fr, 0) + x] = Y;
            pl(fr, 1)[(y / 2) * st(fr, 1) + x / 2] = U;
            pl(fr, 2)[(y / 2) * st(fr, 2) + x / 2] = V;
            break;
        case GST_VIDEO_FORMAT_UYVY: {
            guint8 *px = pl(fr, 0) + y * st(fr, 0) + (x & ~1) * 2;
            px[0] = U;
            px[(x & 1) ? 3 : 1] = Y;
            px[2] = V;
            break;
        }
        default:
            CHECK(0, "put_yuv format");
    }
}

static void get_yuv(Frame *fr, int x, int y, guint8 *Y, guint8 *U, guint8 *V)
{
    *Y = *U = *V = 0; /* defined even when an unknown format fails the CHECK */
    switch (GST_VIDEO_INFO_FORMAT(&fr->info)) {
        case GST_VIDEO_FORMAT_NV12:
            *Y = pl(fr, 0)[y * st(fr, 0) + x];
            *U = pl(fr, 1)[(y / 2) * st(fr, 1) + (x & ~1)];
            *V = pl(fr, 1)[(y / 2) * st(fr, 1) + (x & ~1) + 1];
            break;
        case GST_VIDEO_FORMAT_I420:
            *Y = pl(fr, 0)[y * st(fr, 0) + x];
            *U = pl(fr, 1)[(y / 2) * st(fr, 1) + x / 2];
            *V = pl(fr, 2)[(y / 2) * st(fr, 2) + x / 2];
            break;
        case GST_VIDEO_FORMAT_UYVY: {
            const guint8 *px = pl(fr, 0) + y * st(fr, 0) + (x & ~1) * 2;
            *U = px[0];
            *Y = px[(x & 1) ? 3 : 1];
            *V = px[2];
            break;
        }
        default:
            CHECK(0, "get_yuv format");
    }
}

/* Byte order per GstVideoFormat: RGBA r,g,b,a; BGRx b,g,r,x; RGB r,g,b;
 * BGR b,g,r; GRAY8 one luma byte. */
static void put_rgb(Frame *fr, int x, int y, guint8 r, guint8 g, guint8 b, guint8 a)
{
    GstVideoFormat fmt = GST_VIDEO_INFO_FORMAT(&fr->info);
    int bpp = GST_VIDEO_INFO_COMP_PSTRIDE(&fr->info, 0);
    guint8 *px = pl(fr, 0) + y * st(fr, 0) + x * bpp;
    switch (fmt) {
        case GST_VIDEO_FORMAT_RGBA:
            px[0] = r, px[1] = g, px[2] = b, px[3] = a;
            break;
        case GST_VIDEO_FORMAT_BGRx:
            px[0] = b, px[1] = g, px[2] = r, px[3] = 0xEE;
            break;
        case GST_VIDEO_FORMAT_RGB:
            px[0] = r, px[1] = g, px[2] = b;
            break;
        case GST_VIDEO_FORMAT_BGR:
            px[0] = b, px[1] = g, px[2] = r;
            break;
        case GST_VIDEO_FORMAT_GRAY8:
            px[0] = r;
            break;
        default:
            CHECK(0, "put_rgb format");
    }
}

static void get_rgb(Frame *fr, int x, int y, guint8 *r, guint8 *g, guint8 *b, guint8 *a)
{
    GstVideoFormat fmt = GST_VIDEO_INFO_FORMAT(&fr->info);
    int bpp = GST_VIDEO_INFO_COMP_PSTRIDE(&fr->info, 0);
    const guint8 *px = pl(fr, 0) + y * st(fr, 0) + x * bpp;
    *r = *g = *b = 0; /* defined even when an unknown format fails the CHECK */
    *a = 255;
    switch (fmt) {
        case GST_VIDEO_FORMAT_RGBA:
            *r = px[0], *g = px[1], *b = px[2], *a = px[3];
            break;
        case GST_VIDEO_FORMAT_BGRx:
            *b = px[0], *g = px[1], *r = px[2];
            break;
        case GST_VIDEO_FORMAT_RGB:
            *r = px[0], *g = px[1], *b = px[2];
            break;
        case GST_VIDEO_FORMAT_BGR:
            *b = px[0], *g = px[1], *r = px[2];
            break;
        case GST_VIDEO_FORMAT_GRAY8:
            *r = *g = *b = px[0];
            break;
        default:
            CHECK(0, "get_rgb format");
    }
}

static void fill_yuv(Frame *fr, guint8 Y, guint8 U, guint8 V)
{
    for (int y = 0; y < GST_VIDEO_INFO_HEIGHT(&fr->info); y++)
        for (int x = 0; x < GST_VIDEO_INFO_WIDTH(&fr->info); x++)
            put_yuv(fr, x, y, Y, U, V);
}

static void fill_rgb(Frame *fr, guint8 r, guint8 g, guint8 b, guint8 a)
{
    for (int y = 0; y < GST_VIDEO_INFO_HEIGHT(&fr->info); y++)
        for (int x = 0; x < GST_VIDEO_INFO_WIDTH(&fr->info); x++)
            put_rgb(fr, x, y, r, g, b, a);
}

/* ---- BT.601 limited-range reference equations ---------------------------- */

static int clamp255(double v)
{
    v = floor(v + 0.5);
    return v < 0 ? 0 : v > 255 ? 255 : (int)v;
}

static void ref_yuv_to_rgb(int Y, int U, int V, int *r, int *g, int *b)
{
    double y = 255.0 / 219.0 * (Y - 16);
    double cb = 255.0 / 224.0 * (U - 128);
    double cr = 255.0 / 224.0 * (V - 128);
    *r = clamp255(y + 1.402 * cr);
    *g = clamp255(y - 0.344136 * cb - 0.714136 * cr);
    *b = clamp255(y + 1.772 * cb);
}

static void ref_rgb_to_yuv(int r, int g, int b, int *Y, int *U, int *V)
{
    *Y = clamp255(16.0 + (65.481 * r + 128.553 * g + 24.966 * b) / 255.0);
    *U = clamp255(128.0 + (-37.797 * r - 74.203 * g + 112.0 * b) / 255.0);
    *V = clamp255(128.0 + (112.0 * r - 93.786 * g - 18.214 * b) / 255.0);
}

static int near(int a, int b, int tol)
{
    return abs(a - b) <= tol;
}

static const GstNvCrop NOCROP = {0};

/* ---- colour conversion ------------------------------------------------- */

static const struct {
    guint8 Y, U, V;
    const char *name;
} yuv_points[] = {
    /* Codes outside the 16..235 nominal range (super-black/white) clamp. */
    {0, 128, 128, "super-black"}, {255, 128, 128, "super-white"}, {16, 128, 128, "black"},
    {235, 128, 128, "white"},     {126, 128, 128, "mid grey"},    {81, 90, 240, "red"},
    {145, 54, 34, "green"},       {41, 240, 110, "blue"},
};

static void test_yuv_inputs_to_rgb_outputs(void)
{
    const GstVideoFormat ins[] = {GST_VIDEO_FORMAT_NV12, GST_VIDEO_FORMAT_I420,
                                  GST_VIDEO_FORMAT_UYVY};
    const GstVideoFormat outs[] = {GST_VIDEO_FORMAT_RGBA, GST_VIDEO_FORMAT_BGRx,
                                   GST_VIDEO_FORMAT_RGB, GST_VIDEO_FORMAT_BGR};
    for (guint i = 0; i < G_N_ELEMENTS(ins); i++)
        for (guint o = 0; o < G_N_ELEMENTS(outs); o++)
            for (guint c = 0; c < G_N_ELEMENTS(yuv_points); c++) {
                Frame in, out;
                frame_new(&in, ins[i], 4, 4);
                frame_new(&out, outs[o], 4, 4);
                fill_yuv(&in, yuv_points[c].Y, yuv_points[c].U, yuv_points[c].V);
                CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 0, 0, TRUE),
                      "yuv->rgb convert");
                int er, eg, eb;
                ref_yuv_to_rgb(yuv_points[c].Y, yuv_points[c].U, yuv_points[c].V, &er, &eg, &eb);
                gboolean ok = TRUE;
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++) {
                        guint8 r, g, b, a;
                        get_rgb(&out, x, y, &r, &g, &b, &a);
                        ok = ok && near(r, er, 2) && near(g, eg, 2) && near(b, eb, 2) && a == 255;
                    }
                char msg[128];
                snprintf(msg, sizeof msg, "BT.601 %s %s->%s", yuv_points[c].name,
                         gst_video_format_to_string(ins[i]), gst_video_format_to_string(outs[o]));
                CHECK(ok, msg);
                frame_free(&in);
                frame_free(&out);
            }
}

static const struct {
    guint8 r, g, b;
    const char *name;
} rgb_points[] = {
    {0, 0, 0, "black"},   {255, 255, 255, "white"}, {255, 0, 0, "red"},
    {0, 255, 0, "green"}, {0, 0, 255, "blue"},      {200, 100, 50, "orange"},
};

static void test_rgb_inputs_to_yuv_outputs(void)
{
    const GstVideoFormat ins[] = {GST_VIDEO_FORMAT_RGBA, GST_VIDEO_FORMAT_BGRx,
                                  GST_VIDEO_FORMAT_RGB, GST_VIDEO_FORMAT_BGR};
    const GstVideoFormat outs[] = {GST_VIDEO_FORMAT_NV12, GST_VIDEO_FORMAT_I420,
                                   GST_VIDEO_FORMAT_UYVY};
    for (guint i = 0; i < G_N_ELEMENTS(ins); i++)
        for (guint o = 0; o < G_N_ELEMENTS(outs); o++)
            for (guint c = 0; c < G_N_ELEMENTS(rgb_points); c++) {
                Frame in, out;
                frame_new(&in, ins[i], 4, 4);
                frame_new(&out, outs[o], 4, 4);
                fill_rgb(&in, rgb_points[c].r, rgb_points[c].g, rgb_points[c].b, 255);
                CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 0, 0, TRUE),
                      "rgb->yuv convert");
                int eY, eU, eV;
                ref_rgb_to_yuv(rgb_points[c].r, rgb_points[c].g, rgb_points[c].b, &eY, &eU, &eV);
                gboolean ok = TRUE;
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++) {
                        guint8 Y, U, V;
                        get_yuv(&out, x, y, &Y, &U, &V);
                        ok = ok && near(Y, eY, 1) && near(U, eU, 1) && near(V, eV, 1);
                    }
                char msg[128];
                snprintf(msg, sizeof msg, "BT.601 %s %s->%s", rgb_points[c].name,
                         gst_video_format_to_string(ins[i]), gst_video_format_to_string(outs[o]));
                CHECK(ok, msg);
                frame_free(&in);
                frame_free(&out);
            }
}

/* RGB family to RGB family keeps exact channel values; RGBA keeps alpha. */
static void test_packed_rgb_byte_orders(void)
{
    const GstVideoFormat fmts[] = {GST_VIDEO_FORMAT_RGBA, GST_VIDEO_FORMAT_BGRx,
                                   GST_VIDEO_FORMAT_RGB, GST_VIDEO_FORMAT_BGR};
    for (guint i = 0; i < G_N_ELEMENTS(fmts); i++)
        for (guint o = 0; o < G_N_ELEMENTS(fmts); o++) {
            Frame in, out;
            frame_new(&in, fmts[i], 3, 2);
            frame_new(&out, fmts[o], 3, 2);
            for (int y = 0; y < 2; y++)
                for (int x = 0; x < 3; x++)
                    put_rgb(&in, x, y, (guint8)(10 + x), (guint8)(100 + y), (guint8)(200 + x + y),
                            77);
            CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 6, 0, TRUE),
                  "packed convert");
            gboolean ok = TRUE;
            for (int y = 0; y < 2; y++)
                for (int x = 0; x < 3; x++) {
                    guint8 r, g, b, a;
                    get_rgb(&out, x, y, &r, &g, &b, &a);
                    ok = ok && r == 10 + x && g == 100 + y && b == 200 + x + y;
                    if (fmts[o] == GST_VIDEO_FORMAT_RGBA)
                        ok = ok && a == (fmts[i] == GST_VIDEO_FORMAT_RGBA ? 77 : 255);
                }
            char msg[96];
            snprintf(msg, sizeof msg, "exact channels %s->%s", gst_video_format_to_string(fmts[i]),
                     gst_video_format_to_string(fmts[o]));
            CHECK(ok, msg);
            frame_free(&in);
            frame_free(&out);
        }
}

/* GRAY8 is full-range luma: grey level v is RGB (v,v,v), BT.601 limited
 * Y = 16 + 219 v / 255 with neutral chroma. */
static void test_gray8(void)
{
    const guint8 levels[] = {0, 60, 128, 255};
    for (guint l = 0; l < G_N_ELEMENTS(levels); l++) {
        guint8 v = levels[l];
        Frame gray, rgba, nv12, back;
        frame_new(&gray, GST_VIDEO_FORMAT_GRAY8, 4, 4);
        frame_new(&rgba, GST_VIDEO_FORMAT_RGBA, 4, 4);
        frame_new(&nv12, GST_VIDEO_FORMAT_NV12, 4, 4);
        frame_new(&back, GST_VIDEO_FORMAT_GRAY8, 4, 4);
        fill_rgb(&gray, v, v, v, 255);
        CHECK(gst_nv_convert_frame(&gray.f, &rgba.f, &NOCROP, &NOCROP, 0, 0, TRUE), "gray->rgba");
        guint8 r, g, b, a;
        get_rgb(&rgba, 3, 3, &r, &g, &b, &a);
        CHECK(r == v && g == v && b == v && a == 255, "GRAY8 level is neutral RGB");
        CHECK(gst_nv_convert_frame(&gray.f, &nv12.f, &NOCROP, &NOCROP, 0, 0, TRUE), "gray->nv12");
        guint8 Y, U, V;
        get_yuv(&nv12, 2, 2, &Y, &U, &V);
        CHECK(near(Y, clamp255(16 + 219.0 * v / 255.0), 1) && near(U, 128, 1) && near(V, 128, 1),
              "GRAY8 -> limited-range luma, neutral chroma");
        CHECK(gst_nv_convert_frame(&rgba.f, &back.f, &NOCROP, &NOCROP, 0, 0, TRUE), "rgba->gray");
        get_rgb(&back, 1, 1, &r, &g, &b, &a);
        CHECK(r == v, "neutral RGB -> GRAY8 level");
        frame_free(&gray);
        frame_free(&rgba);
        frame_free(&nv12);
        frame_free(&back);
    }
}

/* GRAY8 is luma. GStreamer negotiates GRAY8 as full range with the BT.601
 * matrix (videoconvert caps colorimetry=1:4:0:0: GST_VIDEO_COLOR_RANGE_0_255,
 * GST_VIDEO_COLOR_MATRIX_BT601), so Y = 0.299 R + 0.587 G + 0.114 B. */
static int ref_gray(int r, int g, int b)
{
    return clamp255(0.299 * r + 0.587 * g + 0.114 * b);
}

/* Colour into GRAY8 stores luma, from packed RGB and from YUV input alike:
 * pure red is dark grey, not white, and pure blue is not black. */
static void test_gray8_luma_from_colour(void)
{
    static const guint8 colours[][3] = {
        {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {40, 200, 90}, {255, 255, 255}};
    static const GstVideoFormat ins[] = {GST_VIDEO_FORMAT_RGBA, GST_VIDEO_FORMAT_BGRx,
                                         GST_VIDEO_FORMAT_RGB, GST_VIDEO_FORMAT_BGR};
    for (guint i = 0; i < G_N_ELEMENTS(ins); i++)
        for (guint c = 0; c < G_N_ELEMENTS(colours); c++) {
            Frame in, out;
            int r = colours[c][0], g = colours[c][1], b = colours[c][2];
            frame_new(&in, ins[i], 4, 2);
            frame_new(&out, GST_VIDEO_FORMAT_GRAY8, 4, 2);
            fill_rgb(&in, (guint8)r, (guint8)g, (guint8)b, 255);
            CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 0, 0, TRUE),
                  "colour -> GRAY8");
            char msg[96];
            snprintf(msg, sizeof msg, "%s %d,%d,%d -> GRAY8 luma",
                     gst_video_format_to_string(ins[i]), r, g, b);
            CHECK(near(pl(&out, 0)[0], ref_gray(r, g, b), 1) &&
                      near(pl(&out, 0)[st(&out, 0) + 3], ref_gray(r, g, b), 1),
                  msg);
            frame_free(&in);
            frame_free(&out);
        }
    /* Limited-range BT.601 red (Y 81, U 90, V 240) decodes to RGB, then to luma. */
    static const GstVideoFormat yuvs[] = {GST_VIDEO_FORMAT_NV12, GST_VIDEO_FORMAT_I420,
                                          GST_VIDEO_FORMAT_UYVY};
    for (guint i = 0; i < G_N_ELEMENTS(yuvs); i++) {
        Frame in, out;
        int r, g, b;
        frame_new(&in, yuvs[i], 4, 2);
        frame_new(&out, GST_VIDEO_FORMAT_GRAY8, 4, 2);
        fill_yuv(&in, 81, 90, 240);
        ref_yuv_to_rgb(81, 90, 240, &r, &g, &b);
        CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 0, 0, TRUE), "YUV -> GRAY8");
        char msg[96];
        snprintf(msg, sizeof msg, "%s red -> GRAY8 luma", gst_video_format_to_string(yuvs[i]));
        CHECK(near(pl(&out, 0)[1], ref_gray(r, g, b), 2), msg);
        frame_free(&in);
        frame_free(&out);
    }
}

/* ---- geometry ---------------------------------------------------------- */

/* Unique colour per source pixel, so the source location of every output
 * pixel can be read back. */
static void fill_coords(Frame *fr)
{
    for (int y = 0; y < GST_VIDEO_INFO_HEIGHT(&fr->info); y++)
        for (int x = 0; x < GST_VIDEO_INFO_WIDTH(&fr->info); x++)
            put_rgb(fr, x, y, (guint8)(20 * x + 1), (guint8)(20 * y + 1), 9, 255);
}

static gboolean pixel_from(Frame *out, int x, int y, int sx, int sy)
{
    guint8 r, g, b, a;
    get_rgb(out, x, y, &r, &g, &b, &a);
    return r == 20 * sx + 1 && g == 20 * sy + 1 && b == 9;
}

/* Source pixel for output (x,y) of a W x H source, by the flip-method names
 * in the Gst-nvvideoconvert property documentation (same orientation
 * vocabulary as GStreamer's videoflip / GstVideoOrientationMethod). */
static void flip_source(int method, int W, int H, int x, int y, int *sx, int *sy)
{
    switch (method) {
        case 1: /* counterclockwise: the right column becomes the top row */
            *sx = W - 1 - y, *sy = x;
            break;
        case 2: /* rotate-180 */
            *sx = W - 1 - x, *sy = H - 1 - y;
            break;
        case 3: /* clockwise: the left column, bottom up, becomes the top row */
            *sx = y, *sy = H - 1 - x;
            break;
        case 4: /* horizontal-flip: mirror left/right */
            *sx = W - 1 - x, *sy = y;
            break;
        case 5: /* upper-right-diagonal: mirror across the UR-LL diagonal */
            *sx = W - 1 - y, *sy = H - 1 - x;
            break;
        case 6: /* vertical-flip: mirror top/bottom */
            *sx = x, *sy = H - 1 - y;
            break;
        case 7: /* upper-left-diagonal: transpose */
            *sx = y, *sy = x;
            break;
        default:
            *sx = x, *sy = y;
    }
}

static void check_flip(int method, int W, int H)
{
    gboolean swap = method == 1 || method == 3 || method == 5 || method == 7;
    int OW = swap ? H : W, OH = swap ? W : H;
    Frame in, out;
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, W, H);
    frame_new(&out, GST_VIDEO_FORMAT_RGBA, OW, OH);
    fill_coords(&in);
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 0, method, TRUE), "flip convert");
    gboolean ok = TRUE;
    for (int y = 0; y < OH; y++)
        for (int x = 0; x < OW; x++) {
            int sx, sy;
            flip_source(method, W, H, x, y, &sx, &sy);
            ok = ok && pixel_from(&out, x, y, sx, sy);
        }
    char msg[96];
    snprintf(msg, sizeof msg, "flip-method %d on %dx%d source", method, W, H);
    CHECK(ok, msg);
    frame_free(&in);
    frame_free(&out);
}

static void test_flip_methods(void)
{
    for (int m = 0; m <= 7; m++) {
        check_flip(m, 3, 3); /* square: orientation only */
        check_flip(m, 4, 2); /* landscape: quarter turns swap the output size */
        check_flip(m, 2, 6); /* portrait */
    }
}

/* Flips also apply when the converter scales: NV12 output of a 180-degree
 * turn has its bright quadrant in the opposite corner. */
static void test_flip_with_yuv_output(void)
{
    Frame in, out;
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, 4, 4);
    frame_new(&out, GST_VIDEO_FORMAT_I420, 8, 8);
    fill_rgb(&in, 0, 0, 0, 255);
    for (int y = 0; y < 2; y++)
        for (int x = 0; x < 2; x++)
            put_rgb(&in, x, y, 255, 255, 255, 255);
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 0, 2, TRUE), "flip i420");
    guint8 Y, U, V;
    get_yuv(&out, 7, 7, &Y, &U, &V);
    CHECK(near(Y, 235, 1), "white quadrant rotated to bottom-right");
    get_yuv(&out, 0, 0, &Y, &U, &V);
    CHECK(near(Y, 16, 1), "black quadrant rotated to top-left");
    frame_free(&in);
    frame_free(&out);
}

static void test_nearest_upscale_replicates(void)
{
    const gint methods[] = {0, 6};
    for (guint m = 0; m < G_N_ELEMENTS(methods); m++) {
        Frame in, out;
        frame_new(&in, GST_VIDEO_FORMAT_RGBA, 2, 2);
        frame_new(&out, GST_VIDEO_FORMAT_RGBA, 4, 4);
        fill_coords(&in);
        CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, methods[m], 0, TRUE),
              "nearest 2x");
        gboolean ok = TRUE;
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                ok = ok && pixel_from(&out, x, y, x / 2, y / 2);
        CHECK(ok, "nearest/default 2x upscale replicates each source pixel 2x2");
        frame_free(&in);
        frame_free(&out);
    }
}

/* Bilinear with pixel-centre alignment: a 2-pixel row a,b upscaled to 4
 * pixels samples at source x = -0.25, 0.25, 0.75, 1.25, clamped to the edge:
 * a, a+(b-a)/4, a+3(b-a)/4, b. No output leaves [min(a,b), max(a,b)]. */
static void check_bilinear_row(guint8 a, guint8 b)
{
    Frame in, out;
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, 2, 1);
    frame_new(&out, GST_VIDEO_FORMAT_RGBA, 4, 1);
    put_rgb(&in, 0, 0, a, a, a, 255);
    put_rgb(&in, 1, 0, b, b, b, 255);
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 1, 0, TRUE), "bilinear");
    const double expect[4] = {a, a + (b - a) / 4.0, a + 3 * (b - a) / 4.0, b};
    gboolean ok = TRUE;
    for (int x = 0; x < 4; x++) {
        guint8 r, g, bb, al;
        get_rgb(&out, x, 0, &r, &g, &bb, &al);
        ok = ok && near(r, (int)expect[x], 1) && r >= MIN(a, b) && r <= MAX(a, b);
    }
    char msg[64];
    snprintf(msg, sizeof msg, "bilinear 2->4 row %u,%u", a, b);
    CHECK(ok, msg);
    frame_free(&in);
    frame_free(&out);
}

static void test_bilinear(void)
{
    check_bilinear_row(0, 200);
    check_bilinear_row(200, 0);
    /* Vertical axis behaves the same: top edge is not extrapolated. */
    Frame in, out;
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, 1, 2);
    frame_new(&out, GST_VIDEO_FORMAT_RGBA, 1, 4);
    put_rgb(&in, 0, 0, 200, 200, 200, 255);
    put_rgb(&in, 0, 1, 0, 0, 0, 255);
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 1, 0, TRUE), "bilinear column");
    guint8 r, g, b, a;
    get_rgb(&out, 0, 0, &r, &g, &b, &a);
    CHECK(near(r, 200, 1), "bilinear top edge equals the top sample");
    get_rgb(&out, 0, 3, &r, &g, &b, &a);
    CHECK(near(r, 0, 1), "bilinear bottom edge equals the bottom sample");
    frame_free(&in);
    frame_free(&out);
    /* Bilinear YUV output of a flat field stays flat. */
    frame_new(&in, GST_VIDEO_FORMAT_NV12, 4, 4);
    frame_new(&out, GST_VIDEO_FORMAT_NV12, 6, 6);
    fill_yuv(&in, 81, 90, 240);
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &NOCROP, 1, 0, TRUE), "bilinear nv12");
    guint8 Y, U, V;
    get_yuv(&out, 5, 5, &Y, &U, &V);
    CHECK(near(Y, 81, 2) && near(U, 90, 2) && near(V, 240, 2), "flat field stays flat");
    frame_free(&in);
    frame_free(&out);
}

static void test_src_crop(void)
{
    Frame in, out;
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, 4, 4);
    frame_new(&out, GST_VIDEO_FORMAT_RGBA, 2, 2);
    fill_coords(&in);
    GstNvCrop sc;
    CHECK(gst_nv_parse_crop("1:1:2:2", &sc), "parse src-crop");
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &sc, &NOCROP, 0, 0, TRUE), "src-crop");
    CHECK(pixel_from(&out, 0, 0, 1, 1) && pixel_from(&out, 1, 0, 2, 1) &&
              pixel_from(&out, 0, 1, 1, 2) && pixel_from(&out, 1, 1, 2, 2),
          "src-crop 1:1:2:2 selects the 2x2 block at (1,1)");
    /* Flip applies to the cropped region, not the whole frame. */
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &sc, &NOCROP, 0, 2, TRUE), "src-crop + flip");
    CHECK(pixel_from(&out, 0, 0, 2, 2) && pixel_from(&out, 1, 1, 1, 1), "crop then rotate-180");
    frame_free(&in);
    frame_free(&out);
}

static void test_dest_crop(void)
{
    Frame in, out;
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, 2, 2);
    frame_new(&out, GST_VIDEO_FORMAT_RGBA, 4, 4);
    fill_coords(&in);
    fill_rgb(&out, 99, 99, 99, 99); /* stale content */
    GstNvCrop dc;
    CHECK(gst_nv_parse_crop("1:1:2:2", &dc), "parse dest-crop");
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &dc, 0, 0, TRUE), "dest-crop");
    gboolean inside = pixel_from(&out, 1, 1, 0, 0) && pixel_from(&out, 2, 1, 1, 0) &&
                      pixel_from(&out, 1, 2, 0, 1) && pixel_from(&out, 2, 2, 1, 1);
    CHECK(inside, "dest-crop 1:1:2:2 places the frame at (1,1)");
    guint8 r, g, b, a;
    get_rgb(&out, 0, 0, &r, &g, &b, &a);
    CHECK(r == 0 && g == 0 && b == 0 && a == 255, "outside dest-crop is opaque black");
    get_rgb(&out, 3, 3, &r, &g, &b, &a);
    CHECK(r == 0 && g == 0 && b == 0, "outside dest-crop (bottom-right) is black");
    frame_free(&in);
    frame_free(&out);

    /* YUV output: black outside is limited-range black (Y=16, neutral chroma). */
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, 2, 2);
    frame_new(&out, GST_VIDEO_FORMAT_I420, 4, 4);
    fill_rgb(&in, 255, 255, 255, 255);
    fill_yuv(&out, 200, 10, 10);
    CHECK(gst_nv_parse_crop("2:2:2:2", &dc), "parse dest-crop 2");
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &NOCROP, &dc, 0, 0, TRUE), "dest-crop i420");
    guint8 Y, U, V;
    get_yuv(&out, 0, 0, &Y, &U, &V);
    CHECK(near(Y, 16, 1) && near(U, 128, 1) && near(V, 128, 1), "I420 outside is black");
    get_yuv(&out, 3, 3, &Y, &U, &V);
    CHECK(near(Y, 235, 1), "I420 inside is white");
    frame_free(&in);
    frame_free(&out);
}

/* allow-odd-crop=false: the crop rectangle used is even-aligned and stays
 * inside the image; allow-odd-crop=true keeps an odd rectangle as given. */
static void test_crop_clamp_and_alignment(void)
{
    GstNvCrop c;
    CHECK(gst_nv_parse_crop("3:1:5:3", &c), "parse odd crop");
    GstNvCrop odd = c;
    gst_nv_clamp_crop(&odd, 16, 16, TRUE);
    CHECK(odd.left == 3 && odd.top == 1 && odd.width == 5 && odd.height == 3,
          "allow-odd-crop keeps the odd rectangle");
    GstNvCrop even = c;
    gst_nv_clamp_crop(&even, 16, 16, FALSE);
    CHECK(even.left % 2 == 0 && even.top % 2 == 0 && even.width % 2 == 0 && even.height % 2 == 0,
          "allow-odd-crop=false yields an even rectangle");
    CHECK(even.width >= 2 && even.height >= 2 && even.left + even.width <= 16 &&
              even.top + even.height <= 16,
          "even rectangle is non-empty and inside the image");

    /* A 1-pixel crop with odd alignment still yields a 2x2 region. */
    GstNvCrop tiny = {.left = 5, .top = 5, .width = 1, .height = 1, .set = TRUE};
    gst_nv_clamp_crop(&tiny, 8, 8, FALSE);
    CHECK(tiny.width == 2 && tiny.height == 2 && tiny.left % 2 == 0 && tiny.top % 2 == 0,
          "1x1 even-aligned crop widens to 2x2");

    /* Rectangles reaching outside the image are clamped to it. */
    GstNvCrop far = {.left = 50, .top = 50, .width = 10, .height = 10, .set = TRUE};
    gst_nv_clamp_crop(&far, 8, 6, TRUE);
    CHECK(far.left < 8 && far.top < 6 && far.width >= 1 && far.height >= 1 &&
              far.left + far.width <= 8 && far.top + far.height <= 6,
          "crop past the frame is clamped inside it");
    GstNvCrop neg = {.left = -4, .top = -4, .width = -1, .height = 0, .set = TRUE};
    gst_nv_clamp_crop(&neg, 8, 6, TRUE);
    CHECK(neg.left == 0 && neg.top == 0 && neg.width >= 1 && neg.height >= 1,
          "negative origin and empty size clamp to a valid rectangle");
    GstNvCrop unset = {0};
    gst_nv_clamp_crop(&unset, 8, 6, FALSE);
    CHECK(unset.left == 0 && unset.top == 0 && unset.width == 8 && unset.height == 6,
          "unset crop is the whole frame");

    /* Converting with allow-odd-crop=false reads only even-aligned origins. */
    Frame in, out;
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, 6, 6);
    frame_new(&out, GST_VIDEO_FORMAT_RGBA, 2, 2);
    fill_coords(&in);
    CHECK(gst_nv_parse_crop("1:1:2:2", &c), "parse 1:1:2:2");
    CHECK(gst_nv_convert_frame(&in.f, &out.f, &c, &NOCROP, 0, 0, FALSE), "even crop convert");
    guint8 r, g, b, a;
    get_rgb(&out, 0, 0, &r, &g, &b, &a);
    CHECK((r - 1) / 20 % 2 == 0 && (g - 1) / 20 % 2 == 0,
          "first output pixel comes from an even source coordinate");
    frame_free(&in);
    frame_free(&out);
}

/* ---- surface helpers (NVMM convention) ---------------------------------- */

static void test_surface_qdata_helpers(void)
{
    NvBufSurfaceCreateParams p = {0};
    p.width = 8;
    p.height = 4;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0 && s, "create system surface");
    if (!s)
        return;

    CHECK(gst_nv_convert_peek_surface(NULL) == NULL, "no buffer, no surface");

    /* An NVMM buffer's single memory holds the NvBufSurface descriptor. */
    GstBuffer *nvmm = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, s, sizeof(*s), 0,
                                                  sizeof(*s), NULL, NULL);
    CHECK(gst_nv_convert_peek_surface(nvmm) == s, "NVMM buffer memory is the NvBufSurface");
    gst_buffer_unref(nvmm);

    /* Ordinary frames and multi-memory buffers carry no surface. */
    GstBuffer *raw = gst_buffer_new_allocate(NULL, 8 * 4 * 4, NULL);
    CHECK(gst_nv_convert_peek_surface(raw) == NULL, "raw frame has no surface");
    gst_buffer_append_memory(raw, gst_allocator_alloc(NULL, sizeof(*s), NULL));
    CHECK(gst_nv_convert_peek_surface(raw) == NULL, "two memories: not an NVMM descriptor");

    /* Attached surfaces are found and released with the buffer. */
    gst_nv_convert_attach_surface(raw, s);
    CHECK(gst_nv_convert_peek_surface(raw) == s, "attached surface found");
    gst_nv_convert_attach_surface(raw, s); /* same surface again: no double release */
    CHECK(gst_nv_convert_peek_surface(raw) == s, "re-attach keeps the surface");
    gst_nv_convert_attach_surface(NULL, s);
    gst_nv_convert_attach_surface_memory(NULL, s);
    gst_nv_convert_attach_surface_memory(gst_buffer_peek_memory(raw, 0), NULL);
    gst_buffer_unref(raw); /* drops the only reference to s */
}

/* ---- VPP entry points without a VA device ------------------------------ */

static void test_vpp_declines_unsupported(void)
{
    Frame rgba, nv12, gray, i420, bgrx;
    frame_new(&rgba, GST_VIDEO_FORMAT_RGBA, 4, 4);
    frame_new(&nv12, GST_VIDEO_FORMAT_NV12, 4, 4);
    frame_new(&gray, GST_VIDEO_FORMAT_GRAY8, 4, 4);
    frame_new(&i420, GST_VIDEO_FORMAT_I420, 4, 4);
    frame_new(&bgrx, GST_VIDEO_FORMAT_BGRx, 4, 4);
    /* Missing frames, quarter turns and formats VA has no fourcc for are
     * declined so the host path handles them. */
    CHECK(!gst_nv_convert_frame_vpp(NULL, &rgba.f, NULL, NULL, 0, 0, TRUE), "vpp NULL input");
    CHECK(!gst_nv_convert_frame_vpp(&nv12.f, &rgba.f, NULL, NULL, 0, 1, TRUE), "vpp turn");
    CHECK(!gst_nv_convert_frame_vpp(&gray.f, &rgba.f, NULL, NULL, 0, 0, TRUE), "vpp GRAY8");
    /* A configured render node that is not a VA device is skipped. */
    g_setenv("MAINSTREAM_VA_RENDER", "/dev/null", TRUE);
    gboolean vpp = gst_nv_vpp_available();
    g_unsetenv("MAINSTREAM_VA_RENDER");
    if (!vpp) {
        CHECK(!gst_nv_convert_frame_vpp(&i420.f, &bgrx.f, NULL, NULL, 0, 4, TRUE),
              "no VA device: vpp declines");
        CHECK(!gst_nv_convert_frame_vpp(&rgba.f, &nv12.f, NULL, NULL, 0, 6, TRUE),
              "no VA device: vpp declines rgba");
        GstVideoInfo info;
        gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 4, 4);
        CHECK(gst_nv_convert_import_va_buffer(NULL, nv12.buf, &info, 0) == NULL,
              "system memory is not a VA surface");
        GstNvConvertVaCache *cache = gst_nv_convert_va_cache_new();
        CHECK(gst_nv_convert_import_va_buffer(cache, nv12.buf, &info, 0) == NULL,
              "system memory is not a VA surface (cached importer)");
        gst_nv_convert_va_cache_free(cache);
        gst_nv_convert_va_cache_free(NULL); /* freeing no cache is a no-op */
    }
    frame_free(&rgba);
    frame_free(&nv12);
    frame_free(&gray);
    frame_free(&i420);
    frame_free(&bgrx);
}

/* ---- element: properties and caps ---------------------------------------- */

static GstElement *make_conv(void)
{
    GstElement *e = gst_element_factory_make("nvvideoconvert", NULL);
    CHECK(e != NULL, "factory nvvideoconvert");
    return e;
}

static void test_invalid_crop_property_rejected(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "src-crop", "1:2:3:4", "dest-crop", "5:6:7:8", NULL);
    /* GObject reports the invalid value; the previous crop stays in effect. */
    g_object_set(e, "src-crop", "1:2:x:4", "dest-crop", "5:6:0:8", NULL);
    gchar *s = NULL, *d = NULL;
    g_object_get(e, "src-crop", &s, "dest-crop", &d, NULL);
    CHECK(g_strcmp0(s, "1:2:3:4") == 0, "invalid src-crop leaves the previous value");
    CHECK(g_strcmp0(d, "5:6:7:8") == 0, "invalid dest-crop leaves the previous value");
    g_free(s);
    g_free(d);
    g_object_set(e, "src-crop", NULL, NULL);
    g_object_get(e, "src-crop", &s, NULL);
    CHECK(s && s[0] == '\0', "NULL src-crop clears it");
    g_free(s);
    gst_object_unref(e);
}

static void test_boolean_properties_roundtrip(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    g_object_set(e, "bl-output", TRUE, "allow-odd-crop", FALSE, "contiguous-buffers", TRUE,
                 "disable-passthrough", TRUE, NULL);
    gboolean bl = FALSE, odd = TRUE, contig = FALSE, nopass = FALSE;
    g_object_get(e, "bl-output", &bl, "allow-odd-crop", &odd, "contiguous-buffers", &contig,
                 "disable-passthrough", &nopass, NULL);
    CHECK(bl && !odd && contig && nopass, "boolean properties round-trip");
    gst_object_unref(e);
}

static void test_caps_rejection_and_sizes(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    GstBaseTransform *base = GST_BASE_TRANSFORM(e);
    GstBaseTransformClass *k = GST_BASE_TRANSFORM_GET_CLASS(e);
    GstCaps *rgba = gst_caps_from_string("video/x-raw,format=RGBA,width=32,height=24");
    GstCaps *nv12 = gst_caps_from_string("video/x-raw,format=NV12,width=64,height=48");
    GstCaps *nofmt = gst_caps_from_string("video/x-raw,width=64,height=48");
    /* A DMA_DRM fourcc outside the element's format list. */
    GstCaps *drm_yuyv = gst_caps_from_string(
        "video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format=YUYV,width=64,height=48");
    GstCaps *drm_bad = gst_caps_from_string(
        "video/x-raw(memory:DMABuf),format=DMA_DRM,drm-format=NOPE,width=64,height=48");
    GstCaps *drm_nofourcc =
        gst_caps_from_string("video/x-raw(memory:DMABuf),format=DMA_DRM,width=64,height=48");
    GstCaps *drm_tiled = gst_caps_from_string("video/x-raw(memory:DMABuf),format=DMA_DRM,"
                                              "drm-format=NV12:0x0100000000000001,"
                                              "width=64,height=48");
    gsize size = 0;
    CHECK(k->get_unit_size(base, nv12, &size) && size == 64 * 48 * 3 / 2, "NV12 unit size");
    CHECK(!k->get_unit_size(base, nofmt, &size), "caps without format have no unit size");
    CHECK(!k->get_unit_size(base, NULL, &size), "NULL caps have no unit size");
    CHECK(!k->get_unit_size(base, drm_yuyv, &size), "unsupported DMA_DRM fourcc rejected");
    CHECK(!k->get_unit_size(base, drm_bad, &size), "unparseable DMA_DRM format rejected");
    CHECK(!k->get_unit_size(base, drm_nofourcc, &size), "DMA_DRM without drm-format rejected");
    gsize other = 0;
    CHECK(k->transform_size(base, GST_PAD_SINK, nv12, size, rgba, &other) && other == 32 * 24 * 4,
          "output size is one RGBA frame of the output caps");
    CHECK(!k->transform_size(base, GST_PAD_SINK, nv12, size, nofmt, &other),
          "no output size without a format");
    CHECK(!k->set_caps(base, nofmt, rgba), "set_caps rejects input without format");
    CHECK(!k->set_caps(base, nv12, nofmt), "set_caps rejects output without format");
    CHECK(!k->set_caps(base, drm_yuyv, rgba), "set_caps rejects unsupported DMA_DRM input");
    CHECK(k->set_caps(base, drm_tiled, rgba), "tiled DMA_DRM NV12 input still negotiates");
    gst_caps_unref(rgba);
    gst_caps_unref(nv12);
    gst_caps_unref(nofmt);
    gst_caps_unref(drm_yuyv);
    gst_caps_unref(drm_bad);
    gst_caps_unref(drm_nofourcc);
    gst_caps_unref(drm_tiled);
    gst_object_unref(e);
}

static gboolean first_dims(GstCaps *caps, gint *w, gint *h)
{
    *w = *h = 0;
    if (!caps || gst_caps_is_empty(caps))
        return FALSE;
    const GstStructure *s = gst_caps_get_structure(caps, 0);
    return gst_structure_get_int(s, "width", w) && gst_structure_get_int(s, "height", h);
}

static gboolean first_is_nvmm(GstCaps *caps)
{
    return caps && !gst_caps_is_empty(caps) &&
           gst_caps_features_contains(gst_caps_get_features(caps, 0), "memory:NVMM");
}

static void test_transform_caps_rules(void)
{
    GstElement *e = make_conv();
    if (!e)
        return;
    GstBaseTransform *base = GST_BASE_TRANSFORM(e);
    GstBaseTransformClass *k = GST_BASE_TRANSFORM_GET_CLASS(e);
    GstCaps *in = gst_caps_from_string("video/x-raw,format=NV12,width=64,height=48");
    const int methods[] = {1, 3, 7};
    for (guint i = 0; i < G_N_ELEMENTS(methods); i++) {
        g_object_set(e, "flip-method", methods[i], NULL);
        GstCaps *c = k->transform_caps(base, GST_PAD_SINK, in, NULL);
        gint w, h;
        CHECK(first_dims(c, &w, &h) && w == 48 && h == 64, "quarter turn prefers swapped size");
        gst_caps_unref(c);
    }
    g_object_set(e, "flip-method", 2, NULL);
    GstCaps *c = k->transform_caps(base, GST_PAD_SINK, in, NULL);
    gint w, h;
    CHECK(first_dims(c, &w, &h) && w == 64 && h == 48, "half turn keeps size");
    CHECK(!first_is_nvmm(c), "default output memory prefers system memory first");
    gst_caps_unref(c);

    /* nvbuf-memory-type=cuda-device prefers NVMM output. */
    g_object_set(e, "flip-method", 0, "nvbuf-memory-type", 2, NULL);
    c = k->transform_caps(base, GST_PAD_SINK, in, NULL);
    CHECK(first_is_nvmm(c), "cuda-device memory type lists NVMM first");
    gst_caps_unref(c);
    GstCaps *filter = gst_caps_from_string("video/x-raw,format=RGBA;"
                                           "video/x-raw(memory:NVMM),format=RGBA");
    c = k->transform_caps(base, GST_PAD_SINK, in, filter);
    CHECK(first_is_nvmm(c), "filtered cuda-device caps keep NVMM first");
    CHECK(c && gst_caps_is_subset(c, filter), "result is within the filter");
    gst_caps_unref(c);

    /* The upstream (src->sink) direction is not reordered. */
    c = k->transform_caps(base, GST_PAD_SRC, in, filter);
    CHECK(c && !gst_caps_is_empty(c), "upstream query with filter");
    gst_caps_unref(c);
    GstCaps *any = gst_caps_new_any();
    c = k->transform_caps(base, GST_PAD_SINK, any, NULL);
    CHECK(c && gst_caps_get_size(c) == 3, "ANY input offers the three output memory types");
    gst_caps_unref(c);
    gst_caps_unref(any);
    gst_caps_unref(filter);
    gst_caps_unref(in);
    gst_object_unref(e);
}

/* ---- element: buffers through GstHarness --------------------------------- */

static GstBuffer *rgba_solid(int w, int h, guint8 r, guint8 g, guint8 b)
{
    Frame fr;
    frame_new(&fr, GST_VIDEO_FORMAT_RGBA, w, h);
    fill_rgb(&fr, r, g, b, 255);
    GstBuffer *buf = gst_buffer_ref(fr.buf);
    frame_free(&fr);
    return buf;
}

static void test_element_host_flip_and_crop(void)
{
    GstHarness *h = gst_harness_new("nvvideoconvert");
    g_object_set(h->element, "flip-method", 3, "src-crop", "0:0:4:2", NULL);
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=4,height=4,framerate=30/1",
                             "video/x-raw,format=RGBA,width=2,height=4,framerate=30/1");
    Frame in;
    frame_new(&in, GST_VIDEO_FORMAT_RGBA, 4, 4);
    fill_coords(&in);
    GstBuffer *inbuf = gst_buffer_ref(in.buf);
    frame_free(&in);
    CHECK(gst_harness_push(h, inbuf) == GST_FLOW_OK, "push crop+flip frame");
    GstBuffer *out = gst_harness_pull(h);
    CHECK(out != NULL, "crop+flip output");
    if (out) {
        Frame of;
        gst_video_info_set_format(&of.info, GST_VIDEO_FORMAT_RGBA, 2, 4);
        CHECK(gst_video_frame_map(&of.f, &of.info, out, GST_MAP_READ), "map output");
        gboolean ok = TRUE;
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 2; x++) {
                int sx, sy;
                flip_source(3, 4, 2, x, y, &sx, &sy); /* clockwise of the 4x2 crop */
                ok = ok && pixel_from(&of, x, y, sx, sy);
            }
        CHECK(ok, "element: src-crop then clockwise turn");
        gst_video_frame_unmap(&of.f);
        gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
}

static void test_element_rejects_short_input(void)
{
    GstHarness *h = gst_harness_new("nvvideoconvert");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=8,framerate=30/1",
                             "video/x-raw,format=NV12,width=8,height=8,framerate=30/1");
    /* Half a frame cannot be mapped as the negotiated video frame. */
    GstBuffer *half = gst_buffer_new_allocate(NULL, 8 * 4 * 4, NULL);
    CHECK(gst_harness_push(h, half) == GST_FLOW_ERROR, "undersized input is a flow error");
    gst_harness_teardown(h);
}

/* Under plain video/x-raw caps a buffer is pixel data, whatever its size.
 * An RGB 4x6 frame is exactly sizeof(NvBufSurface) bytes; its pixels must be
 * converted, not read as an NVMM surface descriptor. */
static void test_element_raw_frame_sized_like_descriptor(void)
{
    CHECK(4 * 6 * 3 == sizeof(NvBufSurface), "RGB 4x6 frame has the descriptor's size");
    guint8 pix[4 * 6 * 3] = {0};
    /* Pixel bytes that would read as batchSize=1, numFilled=1 and
     * memType=NVBUF_MEM_CUDA_DEVICE at the descriptor's field offsets. */
    NvBufSurface overlay = {0};
    overlay.batchSize = 1;
    overlay.numFilled = 1;
    overlay.memType = NVBUF_MEM_CUDA_DEVICE;
    memcpy(pix, &overlay, sizeof overlay);
    GstHarness *h = gst_harness_new("nvvideoconvert");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGB,width=4,height=6,framerate=30/1",
                             "video/x-raw,format=BGR,width=4,height=6,framerate=30/1");
    CHECK(gst_harness_push(h, gst_buffer_new_memdup(pix, sizeof pix)) == GST_FLOW_OK,
          "72-byte raw RGB frame converts");
    GstBuffer *out = gst_harness_try_pull(h);
    if (out) {
        guint8 o[sizeof pix];
        gst_buffer_extract(out, 0, o, sizeof o);
        gboolean ok = TRUE;
        for (int i = 0; i < 4 * 6; i++)
            ok = ok && o[i * 3] == pix[i * 3 + 2] && o[i * 3 + 1] == pix[i * 3 + 1] &&
                 o[i * 3 + 2] == pix[i * 3];
        CHECK(ok, "RGB->BGR swaps the channels of every pixel");
        gst_buffer_unref(out);
    }
    else {
        CHECK(0, "72-byte raw RGB frame output");
    }
    gst_harness_teardown(h);
}

/* The descriptor-shaped DMABuf push runs in a fresh process (this binary
 * re-executed): the HIP runtime is not fork-safe, and earlier cases in this
 * process may already have initialised it. A crash in the element is a
 * failed check, not a test abort. */
static const char *g_self;
#define DESCRIPTOR_CHILD_ARG "--dmabuf-descriptor-push"

/* Only memory:NVMM caps make a buffer's memory an NvBufSurface descriptor
 * (Gst-nvvideoconvert: "provides NVMM or RAW memory at the output"). Under
 * memory:DMABuf output caps the output buffer holds pixels, even when it has
 * the descriptor's size, so the converter must not read them as a surface to
 * reuse. The pixels here would read as a one-frame CUDA-device surface whose
 * surfaceList points at an unmapped address. Without device memory the
 * DMABuf output is then a flow error (the CPU alias does not apply).
 * Returns the child's exit status: 0 when the push returned what it should. */
static int dmabuf_descriptor_push(void)
{
    NvBufSurfaceCreateParams p = {0};
    p.width = 4;
    p.height = 6;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGB;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *probe = NULL;
    GstFlowReturn want = GST_FLOW_ERROR;
    if (NvBufSurfaceCreate(&probe, 1, &p) == 0) {
        NvBufSurfaceDestroy(probe);
        want = GST_FLOW_OK;
    }
    guint8 pix[4 * 6 * 3] = {0};
    if (sizeof pix != sizeof(NvBufSurface))
        return 2;
    NvBufSurface overlay = {0};
    overlay.gpuId = 0;
    overlay.batchSize = 1;
    overlay.numFilled = 1;
    overlay.memType = NVBUF_MEM_CUDA_DEVICE;
    overlay.surfaceList = (NvBufSurfaceParams *)(guintptr)0x10;
    memcpy(pix, &overlay, sizeof overlay);
    GstHarness *h = gst_harness_new("nvvideoconvert");
    gst_harness_set_caps_str(
        h, "video/x-raw,format=RGB,width=4,height=6,framerate=30/1",
        "video/x-raw(memory:DMABuf),format=RGB,width=4,height=6,framerate=30/1");
    GstFlowReturn fr = gst_harness_push(h, gst_buffer_new_memdup(pix, sizeof pix));
    gst_harness_teardown(h);
    return fr == want ? 0 : 1;
}

static void test_element_dmabuf_output_pixels_not_descriptor(void)
{
    CHECK(sizeof(guint8[4 * 6 * 3]) == sizeof(NvBufSurface),
          "RGB 4x6 frame has the descriptor's size");
    gchar *argv[] = {(gchar *)g_self, (gchar *)DESCRIPTOR_CHILD_ARG, NULL};
    gint status = -1;
    GError *err = NULL;
    gboolean spawned =
        g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, &err);
    CHECK(spawned, "re-execute the test for the DMABuf push");
    g_clear_error(&err);
    CHECK(spawned && g_spawn_check_wait_status(status, NULL),
          "DMABuf output pixels shaped like a descriptor are not read as a surface");
}

static void test_element_format_conversion(void)
{
    GstHarness *h = gst_harness_new("nvvideoconvert");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=8,framerate=30/1",
                             "video/x-raw,format=NV12,width=4,height=4,framerate=30/1");
    CHECK(gst_harness_push(h, rgba_solid(8, 8, 255, 0, 0)) == GST_FLOW_OK, "push red");
    GstBuffer *out = gst_harness_pull(h);
    CHECK(out && gst_buffer_get_size(out) == 4 * 4 * 3 / 2, "one NV12 4x4 frame out");
    if (out) {
        guint8 y = 0;
        gst_buffer_extract(out, 0, &y, 1);
        int eY, eU, eV;
        ref_rgb_to_yuv(255, 0, 0, &eY, &eU, &eV);
        CHECK(near(y, eY, 1), "red scaled down to NV12 keeps its luma");
        gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
}

/* NVMM output on a host without device memory: MAINSTREAM_CPU_NVMM_ALIAS=1
 * opts into a system-memory NvBufSurface attached to the buffer. */
static void test_element_nvmm_output_alias(void)
{
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    GstHarness *h = gst_harness_new("nvvideoconvert");
    gst_harness_set_caps_str(
        h, "video/x-raw,format=RGBA,width=8,height=4,framerate=30/1",
        "video/x-raw(memory:NVMM),format=I420,width=8,height=4,framerate=30/1");
    for (int i = 0; i < 2; i++) {
        CHECK(gst_harness_push(h, rgba_solid(8, 4, 0, 0, 255)) == GST_FLOW_OK, "push blue");
        GstBuffer *out = gst_harness_pull(h);
        CHECK(out != NULL, "NVMM output buffer");
        if (!out)
            continue;
        NvBufSurface *s = gst_nv_convert_peek_surface(out);
        CHECK(s != NULL, "NVMM output carries an NvBufSurface");
        if (s) {
            CHECK(s->numFilled == 1 && s->surfaceList[0].width == 8 &&
                      s->surfaceList[0].height == 4 &&
                      s->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_YUV420,
                  "surface describes one 8x4 I420 frame");
            if (NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) == 0) {
                NvBufSurfaceSyncForCpu(s, 0, -1);
                int eY, eU, eV;
                ref_rgb_to_yuv(0, 0, 255, &eY, &eU, &eV);
                const guint8 *Y = s->surfaceList[0].mappedAddr.addr[0];
                const guint8 *U = s->surfaceList[0].mappedAddr.addr[1];
                const guint8 *V = s->surfaceList[0].mappedAddr.addr[2];
                guint ypitch = s->surfaceList[0].planeParams.pitch[0];
                CHECK(Y && U && V && near(Y[3 * ypitch + 7], eY, 1) && near(U[0], eU, 1) &&
                          near(V[0], eV, 1),
                      "surface holds the converted blue frame");
                NvBufSurfaceUnMap(s, 0, -1);
            }
            else {
                CHECK(0, "map NVMM surface");
            }
        }
        gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
}

static void destroy_surface(gpointer data)
{
    NvBufSurfaceDestroy(data);
}

/* A device batch, as nvstreammux emits, converts frame by frame to a device
 * batch. On a host without a GPU both are host memory under the alias opt-in. */
static void test_element_nvmm_batch_alias(void)
{
    static const guint8 rgb[2][3] = {{0, 0, 255}, {255, 0, 0}};
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    NvBufSurfaceCreateParams p = {0};
    p.width = 8;
    p.height = 4;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *in = NULL;
    CHECK(NvBufSurfaceCreate(&in, 2, &p) == 0, "create a two-frame device batch");
    if (!in) {
        g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
        return;
    }
    in->numFilled = 2;
    CHECK(NvBufSurfaceMap(in, -1, -1, NVBUF_MAP_WRITE) == 0, "map the batch");
    for (guint i = 0; i < 2; i++)
        for (guint y = 0; y < 4; y++)
            for (guint x = 0; x < 8; x++) {
                guint8 *px = (guint8 *)in->surfaceList[i].mappedAddr.addr[0] +
                             y * in->surfaceList[i].planeParams.pitch[0] + x * 4;
                memcpy(px, rgb[i], 3);
                px[3] = 255;
            }
    NvBufSurfaceSyncForDevice(in, -1, -1);
    NvBufSurfaceUnMap(in, -1, -1);

    GstHarness *h = gst_harness_new("nvvideoconvert");
    gst_harness_set_caps_str(
        h, "video/x-raw(memory:NVMM),format=RGBA,width=8,height=4,framerate=30/1",
        "video/x-raw(memory:NVMM),format=I420,width=8,height=4,framerate=30/1");
    GstBuffer *buf =
        gst_buffer_new_wrapped_full(0, in, sizeof(*in), 0, sizeof(*in), in, destroy_surface);
    CHECK(gst_harness_push(h, buf) == GST_FLOW_OK, "push the batch");
    GstBuffer *out = gst_harness_try_pull(h);
    NvBufSurface *s = out ? gst_nv_convert_peek_surface(out) : NULL;
    CHECK(s && s->numFilled == 2, "both frames are converted");
    if (s && s->numFilled == 2 && NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_READ) == 0) {
        NvBufSurfaceSyncForCpu(s, -1, -1);
        for (guint i = 0; i < 2; i++) {
            int eY, eU, eV;
            ref_rgb_to_yuv(rgb[i][0], rgb[i][1], rgb[i][2], &eY, &eU, &eV);
            const NvBufSurfaceParams *sp = &s->surfaceList[i];
            const guint8 *Y = sp->mappedAddr.addr[0];
            const guint8 *U = sp->mappedAddr.addr[1];
            const guint8 *V = sp->mappedAddr.addr[2];
            CHECK(near(Y[3 * sp->planeParams.pitch[0] + 7], eY, 1) && near(U[0], eU, 1) &&
                      near(V[0], eV, 1),
                  "each slot holds its own converted colour");
        }
        NvBufSurfaceUnMap(s, -1, -1);
    }
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
}

/* Each output format is described by the matching NvBufSurfaceColorFormat
 * (nvbufsurface.h) on the NVMM surface. */
static void test_element_nvmm_output_formats(void)
{
    static const struct {
        const char *fmt;
        NvBufSurfaceColorFormat nv;
    } map[] = {
        {"NV12", NVBUF_COLOR_FORMAT_NV12},   {"I420", NVBUF_COLOR_FORMAT_YUV420},
        {"RGBA", NVBUF_COLOR_FORMAT_RGBA},   {"BGRx", NVBUF_COLOR_FORMAT_BGRx},
        {"RGB", NVBUF_COLOR_FORMAT_RGB},     {"BGR", NVBUF_COLOR_FORMAT_BGR},
        {"GRAY8", NVBUF_COLOR_FORMAT_GRAY8}, {"UYVY", NVBUF_COLOR_FORMAT_UYVY},
    };
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    for (guint i = 0; i < G_N_ELEMENTS(map); i++) {
        GstHarness *h = gst_harness_new("nvvideoconvert");
        gchar *out_caps = g_strdup_printf(
            "video/x-raw(memory:NVMM),format=%s,width=8,height=4,framerate=30/1", map[i].fmt);
        gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=4,framerate=30/1",
                                 out_caps);
        CHECK(gst_harness_push(h, rgba_solid(8, 4, 128, 128, 128)) == GST_FLOW_OK,
              "push for NVMM format");
        GstBuffer *out = gst_harness_try_pull(h);
        NvBufSurface *s = out ? gst_nv_convert_peek_surface(out) : NULL;
        char msg[64];
        snprintf(msg, sizeof msg, "NVMM %s surface colour format", map[i].fmt);
        CHECK(s && s->surfaceList[0].colorFormat == map[i].nv, msg);
        if (out)
            gst_buffer_unref(out);
        g_free(out_caps);
        gst_harness_teardown(h);
    }
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
}

/* Without device memory, and without the explicit CPU alias opt-in, device
 * output caps are a flow error rather than host memory labelled NVMM/DMABuf. */
static void test_element_device_output_needs_device(void)
{
    NvBufSurfaceCreateParams p = {0};
    p.width = 8;
    p.height = 4;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *probe = NULL;
    if (NvBufSurfaceCreate(&probe, 1, &p) == 0) {
        NvBufSurfaceDestroy(probe);
        printf("SKIP device output refusal: this host has device memory\n");
        return;
    }
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
    const char *outs[] = {"video/x-raw(memory:NVMM),format=RGBA,width=8,height=4,framerate=30/1",
                          "video/x-raw(memory:DMABuf),format=RGBA,width=8,height=4,"
                          "framerate=30/1"};
    for (guint i = 0; i < G_N_ELEMENTS(outs); i++) {
        /* The alias opt-in does not apply to DMABuf: it needs a real fd. */
        if (i == 1)
            g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
        GstHarness *h = gst_harness_new("nvvideoconvert");
        gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=4,framerate=30/1",
                                 outs[i]);
        CHECK(gst_harness_push(h, rgba_solid(8, 4, 1, 2, 3)) == GST_FLOW_ERROR,
              "device output without device memory is a flow error");
        gst_harness_teardown(h);
    }
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
}

static GstMemory *memfd_dmabuf(gsize size, const void *data, gsize data_size)
{
    int fd = memfd_create("vconv-test", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) {
        if (fd >= 0)
            close(fd);
        return NULL;
    }
    if (data && data_size) {
        void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED) {
            close(fd);
            return NULL;
        }
        memcpy(p, data, MIN(size, data_size));
        munmap(p, size);
    }
    GstAllocator *alloc = gst_dmabuf_allocator_new();
    GstMemory *mem = gst_dmabuf_allocator_alloc(alloc, fd, size);
    gst_object_unref(alloc);
    return mem;
}

/* A linear DMABuf the device importer cannot take (no device here) is read
 * through its mapping instead; padded video meta is honoured. */
static void test_element_dmabuf_input(void)
{
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    const char *in_caps = "video/x-raw(memory:DMABuf),format=RGBA,width=4,height=2,"
                          "framerate=30/1";
    const char *out_caps = "video/x-raw(memory:NVMM),format=RGBA,width=4,height=2,"
                           "framerate=30/1";
    guint8 pix[4 * 2 * 4];
    for (int i = 0; i < 8; i++) {
        pix[i * 4 + 0] = (guint8)(10 * i);
        pix[i * 4 + 1] = 50;
        pix[i * 4 + 2] = 60;
        pix[i * 4 + 3] = 255;
    }

    /* 1. Tightly packed, no meta. */
    GstHarness *h = gst_harness_new("nvvideoconvert");
    g_object_set(h->element, "disable-passthrough", TRUE, NULL);
    gst_harness_set_caps_str(h, in_caps, out_caps);
    GstMemory *mem = memfd_dmabuf(sizeof pix, pix, sizeof pix);
    CHECK(mem != NULL, "memfd dmabuf");
    if (mem) {
        GstBuffer *b = gst_buffer_new();
        gst_buffer_append_memory(b, mem);
        CHECK(gst_harness_push(h, b) == GST_FLOW_OK, "push dmabuf");
        GstBuffer *out = gst_harness_pull(h);
        NvBufSurface *s = out ? gst_nv_convert_peek_surface(out) : NULL;
        CHECK(s != NULL, "dmabuf -> NVMM output surface");
        if (s && NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) == 0) {
            const guint8 *p = s->surfaceList[0].mappedAddr.addr[0];
            guint pitch = s->surfaceList[0].planeParams.pitch[0];
            CHECK(p[0] == 0 && p[3 * 4] == 30 && p[pitch + 4] == 50 && p[pitch + 1] == 50,
                  "dmabuf pixels carried to the output");
            NvBufSurfaceUnMap(s, 0, -1);
        }
        if (out)
            gst_buffer_unref(out);
    }

    /* 2. Padded rows described by GstVideoMeta (stride 32, frame width 4). */
    guint8 padded[32 * 2];
    memset(padded, 0xAB, sizeof padded);
    memcpy(padded, pix, 16);
    memcpy(padded + 32, pix + 16, 16);
    mem = memfd_dmabuf(sizeof padded, padded, sizeof padded);
    if (mem) {
        GstBuffer *b = gst_buffer_new();
        gst_buffer_append_memory(b, mem);
        gsize offsets[GST_VIDEO_MAX_PLANES] = {0};
        gint strides[GST_VIDEO_MAX_PLANES] = {32};
        gst_buffer_add_video_meta_full(b, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, 4, 2, 1,
                                       offsets, strides);
        CHECK(gst_harness_push(h, b) == GST_FLOW_OK, "push padded dmabuf");
        GstBuffer *out = gst_harness_pull(h);
        NvBufSurface *s = out ? gst_nv_convert_peek_surface(out) : NULL;
        if (s && NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) == 0) {
            const guint8 *p = s->surfaceList[0].mappedAddr.addr[0];
            guint pitch = s->surfaceList[0].planeParams.pitch[0];
            CHECK(p[pitch + 3 * 4] == 70, "padded dmabuf second row read at its stride");
            NvBufSurfaceUnMap(s, 0, -1);
        }
        else {
            CHECK(0, "padded dmabuf output surface");
        }
        if (out)
            gst_buffer_unref(out);
    }

    /* 3. Meta that disagrees with the caps geometry (wider frame). */
    mem = memfd_dmabuf(sizeof padded, padded, sizeof padded);
    if (mem) {
        GstBuffer *b = gst_buffer_new();
        gst_buffer_append_memory(b, mem);
        gsize offsets[GST_VIDEO_MAX_PLANES] = {0};
        gint strides[GST_VIDEO_MAX_PLANES] = {32};
        gst_buffer_add_video_meta_full(b, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, 8, 2, 1,
                                       offsets, strides);
        CHECK(gst_harness_push(h, b) == GST_FLOW_OK, "push dmabuf with wider meta");
        GstBuffer *out = gst_harness_pull(h);
        CHECK(out != NULL, "wider-meta dmabuf still converts");
        if (out)
            gst_buffer_unref(out);
    }

    /* 4. Two memories: not a single-fd import candidate, still converts. */
    GstMemory *m1 = memfd_dmabuf(16, pix, 16);
    GstMemory *m2 = memfd_dmabuf(16, pix + 16, 16);
    if (m1 && m2) {
        GstBuffer *b = gst_buffer_new();
        gst_buffer_append_memory(b, m1);
        gst_buffer_append_memory(b, m2);
        CHECK(gst_harness_push(h, b) == GST_FLOW_OK, "push two-memory dmabuf");
        GstBuffer *out = gst_harness_pull(h);
        CHECK(out != NULL, "two-memory dmabuf converts");
        if (out)
            gst_buffer_unref(out);
    }

    /* 5. System memory under DMABuf caps is read like any mapped buffer. */
    GstBuffer *sys = gst_buffer_new_memdup(pix, sizeof pix);
    CHECK(gst_harness_push(h, sys) == GST_FLOW_OK, "push system memory under DMABuf caps");
    GstBuffer *out = gst_harness_pull(h);
    CHECK(out != NULL, "system memory under DMABuf caps converts");
    if (out)
        gst_buffer_unref(out);

    /* 6. A DMABuf shorter than one frame is an error, not an over-read. */
    mem = memfd_dmabuf(8, pix, 8);
    if (mem) {
        GstBuffer *b = gst_buffer_new();
        gst_buffer_append_memory(b, mem);
        CHECK(gst_harness_push(h, b) == GST_FLOW_ERROR, "truncated dmabuf is a flow error");
    }
    gst_harness_teardown(h);
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
}

/* A buffer negotiated as VAMemory that is not a VA surface goes through the
 * host bridge; MAINSTREAM_545_HARDWARE=1 makes that bridge an error. */
static void test_element_va_caps_host_bridge(void)
{
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    const char *in_caps = "video/x-raw(memory:VAMemory),format=NV12,width=4,height=4,"
                          "framerate=30/1";
    const char *out_caps = "video/x-raw(memory:NVMM),format=RGBA,width=4,height=4,"
                           "framerate=30/1";
    Frame in;
    frame_new(&in, GST_VIDEO_FORMAT_NV12, 4, 4);
    fill_yuv(&in, 235, 128, 128);
    GstBuffer *white = gst_buffer_ref(in.buf);
    frame_free(&in);

    guint64 bridges = gst_nv_convert_va_host_bridge_count();
    guint64 direct = gst_nv_convert_va_direct_import_count();
    GstHarness *h = gst_harness_new("nvvideoconvert");
    gst_harness_set_caps_str(h, in_caps, out_caps);
    CHECK(gst_harness_push(h, gst_buffer_ref(white)) == GST_FLOW_OK, "VA caps host bridge");
    GstBuffer *out = gst_harness_pull(h);
    NvBufSurface *s = out ? gst_nv_convert_peek_surface(out) : NULL;
    if (s && NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) == 0) {
        const guint8 *p = s->surfaceList[0].mappedAddr.addr[0];
        CHECK(p[0] >= 253 && p[1] >= 253 && p[2] >= 253, "bridged white frame");
        NvBufSurfaceUnMap(s, 0, -1);
    }
    else {
        CHECK(0, "bridged output surface");
    }
    if (out)
        gst_buffer_unref(out);
    CHECK(gst_nv_convert_va_host_bridge_count() == bridges + 1, "host bridge counted");
    CHECK(gst_nv_convert_va_direct_import_count() == direct, "no direct import counted");
    gst_harness_teardown(h);

    g_setenv("MAINSTREAM_545_HARDWARE", "1", TRUE);
    h = gst_harness_new("nvvideoconvert");
    gst_harness_set_caps_str(h, in_caps, out_caps);
    CHECK(gst_harness_push(h, gst_buffer_ref(white)) == GST_FLOW_ERROR,
          "hardware mode refuses the host bridge");
    gst_harness_teardown(h);
    g_unsetenv("MAINSTREAM_545_HARDWARE");
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
    gst_buffer_unref(white);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvvideoconvert_register(NULL), "register");
    g_self = argv[0];
    if (argc == 2 && strcmp(argv[1], DESCRIPTOR_CHILD_ARG) == 0)
        return dmabuf_descriptor_push();
    test_yuv_inputs_to_rgb_outputs();
    test_rgb_inputs_to_yuv_outputs();
    test_packed_rgb_byte_orders();
    test_gray8();
    test_gray8_luma_from_colour();
    test_flip_methods();
    test_flip_with_yuv_output();
    test_nearest_upscale_replicates();
    test_bilinear();
    test_src_crop();
    test_dest_crop();
    test_crop_clamp_and_alignment();
    test_surface_qdata_helpers();
    test_vpp_declines_unsupported();
    test_invalid_crop_property_rejected();
    test_boolean_properties_roundtrip();
    test_caps_rejection_and_sizes();
    test_transform_caps_rules();
    test_element_host_flip_and_crop();
    test_element_rejects_short_input();
    test_element_format_conversion();
    test_element_raw_frame_sized_like_descriptor();
    test_element_dmabuf_output_pixels_not_descriptor();
    test_element_nvmm_output_alias();
    test_element_nvmm_batch_alias();
    test_element_nvmm_output_formats();
    test_element_device_output_needs_device();
    test_element_dmabuf_input();
    test_element_va_caps_host_bridge();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvvideoconvert host: all checks passed\n");
    return 0;
}
