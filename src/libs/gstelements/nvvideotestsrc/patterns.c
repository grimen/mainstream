/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host SMPTE / snow / black (plus DS mandelbrot/gradient) for videotestsrc-like
 * fallback. BT.601 limited YUV matches convert.c.
 */
#include "patterns.h"

#include <string.h>

static guint8 clampu8(gint v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (guint8)v;
}

static void rgb_to_yuv(guint8 r, guint8 g, guint8 b, guint8 *y, guint8 *u, guint8 *v)
{
    *y = clampu8(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
    *u = clampu8(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
    *v = clampu8(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
}

static guint8 snow_u8(gint x, gint y, guint frame)
{
    guint s = (guint)x * 374761393u + (guint)y * 668265263u + frame * 362437u;
    s ^= s >> 13;
    s *= 1274126177u;
    return (guint8)(s >> 24);
}

static void smpte_rgb(gint x, gint w, guint frame, gint speed, guint8 *r, guint8 *g,
                      guint8 *b)
{
    static const guint8 bars[7][3] = {{192, 192, 192}, {192, 192, 0}, {0, 192, 192}, {0, 192, 0},
                                      {192, 0, 192},   {192, 0, 0},   {0, 0, 192}};
    gint64 xx;
    gint bar;

    if (w <= 0) {
        *r = *g = *b = 0;
        return;
    }
    xx = ((gint64)x + ((gint64)frame * speed) % w) % w;
    if (xx < 0)
        xx += w;
    bar = (gint)(xx * 7 / w);
    if (bar > 6)
        bar = 6;
    *r = bars[bar][0];
    *g = bars[bar][1];
    *b = bars[bar][2];
}

static void mandel_rgb(gint x, gint y, gint w, gint h, guint frame, guint8 *r, guint8 *g, guint8 *b)
{
    float cx, cy, zx, zy, tmp;
    int i, maxit = 32;
    float zoom = 1.0f + 0.02f * (float)(frame % 50);

    cx = ((float)x / (float)(w > 0 ? w : 1) - 0.5f) * 3.0f / zoom - 0.7f;
    cy = ((float)y / (float)(h > 0 ? h : 1) - 0.5f) * 3.0f / zoom;
    zx = 0.0f;
    zy = 0.0f;
    for (i = 0; i < maxit; i++) {
        tmp = zx * zx - zy * zy + cx;
        zy = 2.0f * zx * zy + cy;
        zx = tmp;
        if (zx * zx + zy * zy > 4.0f)
            break;
    }
    *r = (guint8)(i * 7);
    *g = (guint8)(i * 13);
    *b = (guint8)(i * 21);
}

static void pixel_rgb(gint pattern, gint x, gint y, gint w, gint h, guint frame, gint hspeed,
                      guint8 *r, guint8 *g, guint8 *b)
{
    guint8 s;

    switch (pattern) {
        case GST_NV_VIDEO_TEST_SRC_SMPTE:
            smpte_rgb(x, w, frame, hspeed, r, g, b);
            return;
        case GST_NV_VIDEO_TEST_SRC_SNOW:
            s = snow_u8(x, y, frame);
            *r = *g = *b = s;
            return;
        case GST_NV_VIDEO_TEST_SRC_BLACK:
            *r = *g = *b = 0;
            return;
        case GST_NV_VIDEO_TEST_SRC_GRADIENT:
            *r = (guint8)(w > 1 ? x * 255 / (w - 1) : 0);
            *g = (guint8)(h > 1 ? y * 255 / (h - 1) : 0);
            *b = (guint8)((frame * 8) & 255);
            return;
        case GST_NV_VIDEO_TEST_SRC_MANDELBROT:
            mandel_rgb(x, y, w, h, frame, r, g, b);
            return;
        default:
            *r = *g = *b = 0;
            return;
    }
}

void gst_nv_videotestsrc_host_fill(GstVideoFrame *f, gint pattern, guint frame, gint hspeed)
{
    gint w, h, x, y;
    GstVideoFormat fmt;

    if (!f)
        return;
    w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    fmt = GST_VIDEO_FRAME_FORMAT(f);
    if (fmt == GST_VIDEO_FORMAT_RGBA) {
        guint8 *base = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        gint pitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        for (y = 0; y < h; y++) {
            guint8 *row = base + y * pitch;
            for (x = 0; x < w; x++) {
                guint8 r, g, b;
                pixel_rgb(pattern, x, y, w, h, frame, hspeed, &r, &g, &b);
                row[x * 4 + 0] = r;
                row[x * 4 + 1] = g;
                row[x * 4 + 2] = b;
                row[x * 4 + 3] = 255;
            }
        }
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        gint ypitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        gint uvpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
        for (y = 0; y < h; y++) {
            for (x = 0; x < w; x++) {
                guint8 r, g, b, Y, U, V;
                pixel_rgb(pattern, x, y, w, h, frame, hspeed, &r, &g, &b);
                rgb_to_yuv(r, g, b, &Y, &U, &V);
                yp[y * ypitch + x] = Y;
                if ((x & 1) == 0 && (y & 1) == 0) {
                    gint uvx = x & ~1;
                    uv[(y / 2) * uvpitch + uvx] = U;
                    uv[(y / 2) * uvpitch + uvx + 1] = V;
                }
            }
        }
    }
}
