/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Output lock for the host batch blit (gst_nv_mux_blit_frame). The host path
 * is a fallback with no DS reference output, so this is a characterization
 * test: digests of every written plane byte, recorded from the per-pixel
 * implementation, across scale direction, odd sizes, padding, source and
 * destination formats and interpolation methods. A faster blit must keep
 * every digest. Run with --print to list the digests.
 */
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include "mux_blit.h"
#include "nvbufsurface.h"

static int g_fail;
static gboolean g_print_mode;

static void fill_pattern(GstVideoFrame *f)
{
    guint n = GST_VIDEO_FRAME_N_PLANES(f);
    for (guint p = 0; p < n; p++) {
        guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(f, p);
        gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(f, p);
        gint w = GST_VIDEO_FRAME_COMP_WIDTH(f, p) * GST_VIDEO_FRAME_COMP_PSTRIDE(f, p);
        gint h = GST_VIDEO_FRAME_COMP_HEIGHT(f, p);
        for (gint y = 0; y < h; y++)
            for (gint x = 0; x < w; x++)
                d[y * stride + x] = (guint8)((x * 7 + y * 13 + p * 61 + ((x * y) >> 3)) & 0xff);
    }
}

static guint64 digest_surface(NvBufSurface *s)
{
    guint64 h = 1469598103934665603ull;
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    for (guint p = 0; p < sp->planeParams.num_planes; p++) {
        const guint8 *d = sp->mappedAddr.addr[p];
        guint bytes = sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
        for (guint y = 0; y < sp->planeParams.height[p]; y++)
            for (guint x = 0; x < bytes; x++) {
                h ^= d[y * sp->planeParams.pitch[p] + x];
                h *= 1099511628211ull;
            }
    }
    return h;
}

typedef struct {
    GstVideoFormat src_fmt;
    guint sw, sh;
    NvBufSurfaceColorFormat dst_fmt;
    guint dw, dh;
    gboolean padding;
    guint method;
    guint64 expect;
} Case;

static guint64 run_case(const Case *c)
{
    GstVideoInfo info;
    GstVideoFrame frame;
    NvBufSurfaceCreateParams params = {0};
    NvBufSurface *out = NULL;
    guint64 digest = 0;
    gst_video_info_set_format(&info, c->src_fmt, c->sw, c->sh);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!gst_video_frame_map(&frame, &info, buf, GST_MAP_READWRITE)) {
        gst_buffer_unref(buf);
        return 0;
    }
    fill_pattern(&frame);
    params.width = c->dw;
    params.height = c->dh;
    params.colorFormat = c->dst_fmt;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&out, 1, &params) == 0) {
        out->numFilled = 1;
        /* Poison the destination so unwritten bytes change the digest. */
        if (NvBufSurfaceMap(out, 0, -1, NVBUF_MAP_READ_WRITE) == 0) {
            NvBufSurfaceParams *sp = &out->surfaceList[0];
            for (guint p = 0; p < sp->planeParams.num_planes; p++)
                memset(sp->mappedAddr.addr[p], 0xA5,
                       (size_t)sp->planeParams.pitch[p] * sp->planeParams.height[p]);
            NvBufSurfaceUnMap(out, 0, -1);
        }
        if (gst_nv_mux_blit_frame(&frame, out, 0, c->padding, c->method) &&
            NvBufSurfaceMap(out, 0, -1, NVBUF_MAP_READ) == 0) {
            digest = digest_surface(out);
            NvBufSurfaceUnMap(out, 0, -1);
        }
        NvBufSurfaceDestroy(out);
    }
    gst_video_frame_unmap(&frame);
    gst_buffer_unref(buf);
    return digest;
}

#define NV12 GST_VIDEO_FORMAT_NV12
#define I420 GST_VIDEO_FORMAT_I420
#define RGBA GST_VIDEO_FORMAT_RGBA
#define DNV12 NVBUF_COLOR_FORMAT_NV12
#define DI420 NVBUF_COLOR_FORMAT_YUV420
#define DRGBA NVBUF_COLOR_FORMAT_RGBA

static Case g_cases[] = {
    /* up-scale (the 160x120 decoder output into a larger batch) */
    {I420, 160, 120, DNV12, 320, 240, FALSE, 6, 0},
    {I420, 160, 120, DNV12, 320, 240, FALSE, 0, 0},
    {NV12, 160, 120, DNV12, 320, 240, TRUE, 6, 0},
    {NV12, 160, 120, DI420, 300, 300, TRUE, 0, 0},
    {RGBA, 40, 30, DNV12, 96, 54, FALSE, 6, 0},
    {RGBA, 40, 30, DRGBA, 96, 54, TRUE, 0, 0},
    {I420, 40, 30, DRGBA, 96, 54, FALSE, 4, 0},
    /* down-scale */
    {I420, 160, 120, DNV12, 64, 48, FALSE, 6, 0},
    {NV12, 160, 120, DI420, 50, 70, TRUE, 0, 0},
    {RGBA, 160, 120, DRGBA, 50, 70, TRUE, 6, 0},
    /* odd sizes */
    {I420, 14, 10, DNV12, 13, 9, FALSE, 0, 0},
    {NV12, 6, 4, DI420, 13, 9, TRUE, 6, 0},
    {NV12, 6, 4, DNV12, 9, 13, TRUE, 0, 0},
    /* bilinear and Algo4 (5, nearest-type) */
    {I420, 40, 30, DNV12, 96, 54, FALSE, 1, 0},
    {NV12, 160, 120, DNV12, 64, 48, TRUE, 5, 0},
};

static void test_wrap_surface_as_video_copy(void)
{
    if (gst_nv_wrap_surface_as_video_copy(NULL, GST_VIDEO_FORMAT_NV12, TRUE) != NULL) {
        fprintf(stderr, "FAIL wrap NULL surface\n");
        g_fail++;
    }
    NvBufSurfaceCreateParams cp;
    memset(&cp, 0, sizeof cp);
    cp.width = 32;
    cp.height = 16;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    cp.memType = NVBUF_MEM_SYSTEM;

    /* UNKNOWN format wraps the NvBufSurface struct directly. */
    NvBufSurface *s_unk = NULL;
    if (NvBufSurfaceCreate(&s_unk, 1, &cp) == 0 && s_unk) {
        s_unk->numFilled = 1;
        GstBuffer *b = gst_nv_wrap_surface_as_video_copy(s_unk, GST_VIDEO_FORMAT_UNKNOWN, FALSE);
        if (!b || gst_nv_buffer_peek_surface(b) != s_unk) {
            fprintf(stderr, "FAIL wrap UNKNOWN format\n");
            g_fail++;
        }
        if (b)
            gst_buffer_unref(b);
    }

    /* copy_host=TRUE packs aligned NvBufSurface planes into tight GstVideoInfo buffer. */
    NvBufSurface *s_nv12 = NULL;
    if (NvBufSurfaceCreate(&s_nv12, 1, &cp) == 0 && s_nv12) {
        s_nv12->numFilled = 1;
        if (NvBufSurfaceMap(s_nv12, 0, -1, NVBUF_MAP_WRITE) == 0) {
            memset(s_nv12->surfaceList[0].mappedAddr.addr[0], 0x55,
                   (size_t)s_nv12->surfaceList[0].planeParams.pitch[0] * 16);
            NvBufSurfaceUnMap(s_nv12, 0, -1);
        }
        GstBuffer *b = gst_nv_wrap_surface_as_video_copy(s_nv12, GST_VIDEO_FORMAT_NV12, TRUE);
        if (!b || gst_nv_buffer_peek_surface(b) != s_nv12) {
            fprintf(stderr, "FAIL wrap copy_host=TRUE NV12\n");
            g_fail++;
        }
        else {
            GstMapInfo mi;
            if (gst_buffer_map(b, &mi, GST_MAP_READ)) {
                if (mi.size < 32 * 16 || mi.data[0] != 0x55) {
                    fprintf(stderr, "FAIL copy_host=TRUE NV12 pixel mismatch\n");
                    g_fail++;
                }
                gst_buffer_unmap(b, &mi);
            }
            gst_buffer_unref(b);
        }
    }

    /* Area-filter (Algo2 = 3) RGBA -> RGBA downscale exercises box-filter sampling. */
    Case algo2 = {RGBA, 32, 32, DRGBA, 16, 16, FALSE, 3, 0};
    if (run_case(&algo2) == 0) {
        fprintf(stderr, "FAIL Algo2 RGBA downscale blit\n");
        g_fail++;
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_print_mode = argc > 1 && strcmp(argv[1], "--print") == 0;
    static const guint64 expect[] = {
#include "mux_blit_golden.inc"
    };
    for (guint i = 0; i < G_N_ELEMENTS(g_cases); i++) {
        guint64 d = run_case(&g_cases[i]);
        if (g_print_mode) {
            printf("    0x%016llxull,\n", (unsigned long long)d);
            continue;
        }
        if (i >= G_N_ELEMENTS(expect) || d == 0 || d != expect[i]) {
            fprintf(stderr, "FAIL case %u: digest 0x%016llx\n", i, (unsigned long long)d);
            g_fail++;
        }
    }
    if (g_print_mode)
        return 0;
    test_wrap_surface_as_video_copy();
    if (g_fail) {
        fprintf(stderr, "%d cases changed\n", g_fail);
        return 1;
    }
    printf("mux_blit_golden: all digests match\n");
    return 0;
}
