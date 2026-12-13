/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "convert.h"

#include <hip/hip_runtime.h>
#include <stdlib.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_VA
#ifdef __cplusplus
extern "C" {
#endif
#include "nvbufsurface_priv.h"
#ifdef __cplusplus
}
#endif
#endif

static __device__ inline uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

/* Same geometry as host convert.c map_flip (DS 9.1 table). Dest size swaps for 90°.
 * Results lie in the source region before scaling: dw x dh, or dh x dw when
 * flip_swaps_axes(flip). */
static __device__ void map_flip(int dx, int dy, int dw, int dh, int flip, int *sx, int *sy)
{
    switch (flip) {
        case 1: /* CCW 90 */
            *sx = dh - 1 - dy;
            *sy = dx;
            return;
        case 2: /* 180 */
            *sx = dw - 1 - dx;
            *sy = dh - 1 - dy;
            return;
        case 3: /* CW 90 */
            *sx = dy;
            *sy = dw - 1 - dx;
            return;
        case 4: /* horizontal */
            *sx = dw - 1 - dx;
            *sy = dy;
            return;
        case 5: /* upper-right / lower-left diagonal */
            *sx = dh - 1 - dy;
            *sy = dw - 1 - dx;
            return;
        case 6: /* vertical */
            *sx = dx;
            *sy = dh - 1 - dy;
            return;
        case 7: /* upper-left / lower-right diagonal (transpose) */
            *sx = dy;
            *sy = dx;
            return;
        default:
            *sx = dx;
            *sy = dy;
            return;
    }
}

static __device__ inline bool flip_swaps_axes(int flip)
{
    return flip == 1 || flip == 3 || flip == 5 || flip == 7;
}

__global__ void conv_rgba_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                 int crop_l, int crop_t, int crop_w, int crop_h, uint8_t *dst,
                                 int dst_pitch, int dst_w, int dst_h, int dst_l, int dst_t,
                                 int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    uint8_t *px = dst + (dst_t + y) * dst_pitch + (dst_l + x) * 4;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        if (sx < 0)
            sx = 0;
        if (sy < 0)
            sy = 0;
        if (sx >= src_w)
            sx = src_w - 1;
        if (sy >= src_h)
            sy = src_h - 1;
        const uint8_t *s = src + sy * src_pitch + sx * 4;
        px[0] = s[0];
        px[1] = s[1];
        px[2] = s[2];
        px[3] = s[3];
        return;
    }
    float fx = (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
    float fy = (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float tx = fx - (float)x0, ty = fy - (float)y0;
    int x1 = x0 + 1, y1 = y0 + 1;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 < 0)
        x1 = 0;
    if (y1 < 0)
        y1 = 0;
    if (x0 >= src_w)
        x0 = src_w - 1;
    if (x1 >= src_w)
        x1 = src_w - 1;
    if (y0 >= src_h)
        y0 = src_h - 1;
    if (y1 >= src_h)
        y1 = src_h - 1;
    const uint8_t *s00 = src + y0 * src_pitch + x0 * 4;
    const uint8_t *s10 = src + y0 * src_pitch + x1 * 4;
    const uint8_t *s01 = src + y1 * src_pitch + x0 * 4;
    const uint8_t *s11 = src + y1 * src_pitch + x1 * 4;
    for (int c = 0; c < 4; c++)
        px[c] = clampu8((int)((1 - tx) * (1 - ty) * s00[c] + tx * (1 - ty) * s10[c] +
                              (1 - tx) * ty * s01[c] + tx * ty * s11[c]));
}

gboolean gst_nv_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return FALSE;
    return n > 0;
}

/* Grow-only size-keyed device scratch. Consecutive same-size converts reuse. */
#define GST_NV_HIP_SCRATCH_SLOTS 8

struct GstNvHipScratch {
    void *ptr[GST_NV_HIP_SCRATCH_SLOTS];
    size_t cap[GST_NV_HIP_SCRATCH_SLOTS];
    int next;
    hipStream_t stream;
    int stream_device;
    /* Set only on the process-wide default scratch, which any thread may use. */
    gboolean process_shared;
    /* Diagnostic modes, read from the environment once at creation:
     * MAINSTREAM_CONVERT_STREAM_WAIT=0 waits device-wide for completion, and
     * MAINSTREAM_CONVERT_PRIVATE_STREAM=0 queues on the legacy default stream. */
    gboolean device_wide_wait;
    gboolean legacy_default_stream;
};

static guint64 g_hip_malloc_count;
static guint64 g_hip_h2d_count;
static guint64 g_hip_d2h_count;

static gboolean retire_convert_stream(GstNvHipScratch *scratch)
{
    if (!scratch->stream)
        return TRUE;
    int previous;
    if (hipGetDevice(&previous) != hipSuccess ||
        (previous != scratch->stream_device && hipSetDevice(scratch->stream_device) != hipSuccess))
        return FALSE;
    gboolean retired = hipStreamSynchronize(scratch->stream) == hipSuccess &&
                       hipStreamDestroy(scratch->stream) == hipSuccess;
    if (retired)
        scratch->stream = NULL;
    if (previous != scratch->stream_device && hipSetDevice(previous) != hipSuccess)
        return FALSE;
    return retired;
}

GstNvHipScratch *gst_nv_hip_scratch_new(void)
{
    GstNvHipScratch *scratch = (GstNvHipScratch *)calloc(1, sizeof(GstNvHipScratch));
    if (scratch) {
        scratch->device_wide_wait = g_strcmp0(g_getenv("MAINSTREAM_CONVERT_STREAM_WAIT"), "0") == 0;
        scratch->legacy_default_stream =
            g_strcmp0(g_getenv("MAINSTREAM_CONVERT_PRIVATE_STREAM"), "0") == 0;
    }
    return scratch;
}

void gst_nv_hip_scratch_free(GstNvHipScratch *scratch)
{
    if (!scratch)
        return;
    if (!retire_convert_stream(scratch)) {
        /* A kernel may still be queued on a stream that could not be drained
         * and destroyed. Keep its buffers alive instead of freeing memory it
         * can touch, and say so: this leaks the scratch. */
        g_warning("nvvideoconvert: HIP conversion stream could not be retired; "
                  "leaking its scratch buffers instead of freeing memory in use");
        return;
    }
    for (int i = 0; i < GST_NV_HIP_SCRATCH_SLOTS; i++) {
        if (scratch->ptr[i])
            (void)hipFree(scratch->ptr[i]);
    }
    free(scratch);
}

guint64 gst_nv_hip_malloc_count(void)
{
    return g_hip_malloc_count;
}

guint64 gst_nv_hip_h2d_count(void)
{
    return g_hip_h2d_count;
}

guint64 gst_nv_hip_d2h_count(void)
{
    return g_hip_d2h_count;
}

static hipError_t counted_hip_memcpy(void *dst, const void *src, size_t n, hipMemcpyKind k)
{
    if (k == hipMemcpyHostToDevice)
        g_hip_h2d_count++;
    else if (k == hipMemcpyDeviceToHost)
        g_hip_d2h_count++;
    return hipMemcpy(dst, src, n, k);
}

static gboolean scratch_buf(GstNvHipScratch *s, size_t bytes, void **out)
{
    if (!s || !out)
        return FALSE;
    if (bytes == 0)
        bytes = 1;
    if (s->next >= GST_NV_HIP_SCRATCH_SLOTS)
        return FALSE;
    int i = s->next++;
    if (s->ptr[i] && s->cap[i] >= bytes) {
        *out = s->ptr[i];
        return TRUE;
    }
    if (s->ptr[i]) {
        (void)hipFree(s->ptr[i]);
        s->ptr[i] = NULL;
        s->cap[i] = 0;
    }
    if (hipMalloc(&s->ptr[i], bytes) != hipSuccess) {
        s->ptr[i] = NULL;
        s->cap[i] = 0;
        return FALSE;
    }
    g_hip_malloc_count++;
    s->cap[i] = bytes;
    *out = s->ptr[i];
    return TRUE;
}

static GstNvHipScratch *default_hip_scratch(void)
{
    static GstNvHipScratch *s;
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        s = gst_nv_hip_scratch_new();
        if (s)
            s->process_shared = TRUE;
        g_once_init_leave(&once, 1);
    }
    return s;
}

__device__ void sample_nv12(const uint8_t *ypl, const uint8_t *uvpl, int ypitch, int uvpitch,
                            int src_w, int src_h, int sx, int sy, uint8_t *r, uint8_t *g,
                            uint8_t *b)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    int Y = ypl[sy * ypitch + sx];
    int uvx = sx & ~1;
    int U = uvpl[(sy / 2) * uvpitch + uvx];
    int V = uvpl[(sy / 2) * uvpitch + uvx + 1];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

__global__ void conv_nv12_to_rgb_kernel(const uint8_t *ypl, const uint8_t *uvpl, int ypitch,
                                        int uvpitch, int src_w, int src_h, int crop_l, int crop_t,
                                        int crop_w, int crop_h, uint8_t *dst, int dst_pitch,
                                        int dst_l, int dst_t, int dst_cw, int dst_ch, int nearest,
                                        int flip, int dst_bpp)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    uint8_t *px = dst + (dst_t + y) * dst_pitch + (dst_l + x) * dst_bpp;
    int mx, my, sx, sy;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    if (nearest) {
        sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        sx = (int)(fx + 0.5f);
        sy = (int)(fy + 0.5f);
    }
    uint8_t r, g, b;
    sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, sx, sy, &r, &g, &b);
    px[0] = r;
    px[1] = g;
    px[2] = b;
    if (dst_bpp == 4)
        px[3] = 255;
}

__device__ void sample_i420(const uint8_t *ypl, const uint8_t *upl, const uint8_t *vpl, int ypitch,
                            int upitch, int vpitch, int src_w, int src_h, int sx, int sy,
                            uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    int Y = ypl[sy * ypitch + sx];
    int U = upl[(sy / 2) * upitch + (sx / 2)];
    int V = vpl[(sy / 2) * vpitch + (sx / 2)];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

__global__ void conv_i420_to_rgba_kernel(const uint8_t *ypl, const uint8_t *upl, const uint8_t *vpl,
                                         int ypitch, int upitch, int vpitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dst, int dst_pitch, int dst_l, int dst_t,
                                         int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    uint8_t *px = dst + (dst_t + y) * dst_pitch + (dst_l + x) * 4;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, x0 + 1, y0, &r10, &g10,
                    &b10);
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, x0, y0 + 1, &r01, &g01,
                    &b01);
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11,
                    &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    px[0] = r;
    px[1] = g;
    px[2] = b;
    px[3] = 255;
}

__global__ void conv_nv12_scale_kernel(const uint8_t *sypl, const uint8_t *suv, int syp, int suvp,
                                       int src_w, int src_h, int crop_l, int crop_t, int crop_w,
                                       int crop_h, uint8_t *dypl, uint8_t *duv, int dyp, int duvp,
                                       int dst_w, int dst_h, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_w || y >= dst_h)
        return;
    int mx, my;
    map_flip(x, y, dst_w, dst_h, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_h : dst_w;
    const int vh = flip_swaps_axes(flip) ? dst_w : dst_h;
    int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
    int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
    if (!nearest) {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        sx = (int)(fx + 0.5f);
        sy = (int)(fy + 0.5f);
    }
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    dypl[y * dyp + x] = sypl[sy * syp + sx];
    if ((x & 1) == 0 && (y & 1) == 0) {
        int uvx = sx & ~1;
        duv[(y / 2) * duvp + x] = suv[(sy / 2) * suvp + uvx];
        duv[(y / 2) * duvp + x + 1] = suv[(sy / 2) * suvp + uvx + 1];
    }
}

__device__ void rgb_to_yuv(uint8_t r, uint8_t g, uint8_t b, uint8_t *y, uint8_t *u, uint8_t *v)
{
    *y = clampu8(((66 * (int)r + 129 * (int)g + 25 * (int)b + 128) >> 8) + 16);
    *u = clampu8(((-38 * (int)r - 74 * (int)g + 112 * (int)b + 128) >> 8) + 128);
    *v = clampu8(((112 * (int)r - 94 * (int)g - 18 * (int)b + 128) >> 8) + 128);
}

__device__ void sample_rgba(const uint8_t *src, int src_pitch, int src_w, int src_h, int sx, int sy,
                            uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    const uint8_t *s = src + sy * src_pitch + sx * 4;
    *r = s[0];
    *g = s[1];
    *b = s[2];
}

__global__ void conv_rgba_to_nv12_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dypl, uint8_t *duv, int dyp, int duvp, int dst_l,
                                         int dst_t, int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        sample_rgba(src, src_pitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10);
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11, &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    uint8_t Y, U, V;
    rgb_to_yuv(r, g, b, &Y, &U, &V);
    dypl[dy * dyp + dx] = Y;
    if (((dx | dy) & 1) == 0) {
        duv[(dy / 2) * duvp + dx] = U;
        duv[(dy / 2) * duvp + dx + 1] = V;
    }
}

__global__ void conv_rgba_to_i420_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dypl, uint8_t *dup, uint8_t *dvp, int dyp,
                                         int dupitch, int dvpitch, int dst_l, int dst_t, int dst_cw,
                                         int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        sample_rgba(src, src_pitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10);
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11, &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    uint8_t Y, U, V;
    rgb_to_yuv(r, g, b, &Y, &U, &V);
    dypl[dy * dyp + dx] = Y;
    if (((dx | dy) & 1) == 0) {
        dup[(dy / 2) * dupitch + (dx / 2)] = U;
        dvp[(dy / 2) * dvpitch + (dx / 2)] = V;
    }
}

static __device__ void map_src_xy(int x, int y, int dst_cw, int dst_ch, int crop_l, int crop_t,
                                  int crop_w, int crop_h, int src_w, int src_h, int nearest,
                                  int flip, int *sx, int *sy)
{
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    int ssx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
    int ssy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
    if (!nearest) {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        ssx = (int)(fx + 0.5f);
        ssy = (int)(fy + 0.5f);
    }
    if (ssx < 0)
        ssx = 0;
    if (ssy < 0)
        ssy = 0;
    if (ssx >= src_w)
        ssx = src_w - 1;
    if (ssy >= src_h)
        ssy = src_h - 1;
    *sx = ssx;
    *sy = ssy;
}

__global__ void conv_i420_to_nv12_kernel(const uint8_t *sypl, const uint8_t *sup,
                                         const uint8_t *svp, int syp, int supitch, int svpitch,
                                         int src_w, int src_h, int crop_l, int crop_t, int crop_w,
                                         int crop_h, uint8_t *dypl, uint8_t *duv, int dyp, int duvp,
                                         int dst_l, int dst_t, int dst_cw, int dst_ch, int nearest,
                                         int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int sx, sy;
    map_src_xy(x, y, dst_cw, dst_ch, crop_l, crop_t, crop_w, crop_h, src_w, src_h, nearest, flip,
               &sx, &sy);
    dypl[dy * dyp + dx] = sypl[sy * syp + sx];
    if (((dx | dy) & 1) == 0) {
        duv[(dy / 2) * duvp + dx] = sup[(sy / 2) * supitch + (sx / 2)];
        duv[(dy / 2) * duvp + dx + 1] = svp[(sy / 2) * svpitch + (sx / 2)];
    }
}

__global__ void conv_nv12_to_i420_kernel(const uint8_t *sypl, const uint8_t *suv, int syp, int suvp,
                                         int src_w, int src_h, int crop_l, int crop_t, int crop_w,
                                         int crop_h, uint8_t *dypl, uint8_t *dup, uint8_t *dvp,
                                         int dyp, int dupitch, int dvpitch, int dst_l, int dst_t,
                                         int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int sx, sy;
    map_src_xy(x, y, dst_cw, dst_ch, crop_l, crop_t, crop_w, crop_h, src_w, src_h, nearest, flip,
               &sx, &sy);
    dypl[dy * dyp + dx] = sypl[sy * syp + sx];
    if (((dx | dy) & 1) == 0) {
        int uvx = sx & ~1;
        dup[(dy / 2) * dupitch + (dx / 2)] = suv[(sy / 2) * suvp + uvx];
        dvp[(dy / 2) * dvpitch + (dx / 2)] = suv[(sy / 2) * suvp + uvx + 1];
    }
}

__global__ void conv_i420_scale_kernel(const uint8_t *sypl, const uint8_t *sup, const uint8_t *svp,
                                       int syp, int supitch, int svpitch, int src_w, int src_h,
                                       int crop_l, int crop_t, int crop_w, int crop_h,
                                       uint8_t *dypl, uint8_t *dup, uint8_t *dvp, int dyp,
                                       int dupitch, int dvpitch, int dst_l, int dst_t, int dst_cw,
                                       int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int sx, sy;
    map_src_xy(x, y, dst_cw, dst_ch, crop_l, crop_t, crop_w, crop_h, src_w, src_h, nearest, flip,
               &sx, &sy);
    dypl[dy * dyp + dx] = sypl[sy * syp + sx];
    if (((dx | dy) & 1) == 0) {
        dup[(dy / 2) * dupitch + (dx / 2)] = sup[(sy / 2) * supitch + (sx / 2)];
        dvp[(dy / 2) * dvpitch + (dx / 2)] = svp[(sy / 2) * svpitch + (sx / 2)];
    }
}

/* UYVY: one plane, macropixel U Y0 V Y1. Chroma shared by the pair (x & ~1). */
__device__ void sample_uyvy(const uint8_t *src, int pitch, int src_w, int src_h, int sx, int sy,
                            uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    int pair = sx & ~1;
    const uint8_t *px = src + sy * pitch + pair * 2;
    int U = px[0];
    int Y = (sx & 1) ? px[3] : px[1];
    int V = px[2];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

__device__ void store_uyvy(uint8_t *dst, int pitch, int x, int y, uint8_t Y, uint8_t U, uint8_t V)
{
    int pair = x & ~1;
    uint8_t *px = dst + y * pitch + pair * 2;
    if (x & 1)
        px[3] = Y;
    else
        px[1] = Y;
    if ((x & 1) == 0) {
        px[0] = U;
        px[2] = V;
    }
}

__global__ void conv_uyvy_to_rgba_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dst, int dst_pitch, int dst_l, int dst_t,
                                         int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    uint8_t *px = dst + (dst_t + y) * dst_pitch + (dst_l + x) * 4;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        sample_uyvy(src, src_pitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_uyvy(src, src_pitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_uyvy(src, src_pitch, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10);
        sample_uyvy(src, src_pitch, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01);
        sample_uyvy(src, src_pitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11, &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    px[0] = r;
    px[1] = g;
    px[2] = b;
    px[3] = 255;
}

__global__ void conv_uyvy_to_nv12_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dypl, uint8_t *duv, int dyp, int duvp, int dst_l,
                                         int dst_t, int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        sample_uyvy(src, src_pitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_uyvy(src, src_pitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_uyvy(src, src_pitch, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10);
        sample_uyvy(src, src_pitch, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01);
        sample_uyvy(src, src_pitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11, &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    uint8_t Y, U, V;
    rgb_to_yuv(r, g, b, &Y, &U, &V);
    dypl[dy * dyp + dx] = Y;
    if (((dx | dy) & 1) == 0) {
        duv[(dy / 2) * duvp + dx] = U;
        duv[(dy / 2) * duvp + dx + 1] = V;
    }
}

__global__ void conv_rgba_to_uyvy_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dst, int dst_pitch, int dst_l, int dst_t,
                                         int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        sample_rgba(src, src_pitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10);
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11, &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    uint8_t Y, U, V;
    rgb_to_yuv(r, g, b, &Y, &U, &V);
    store_uyvy(dst, dst_pitch, dx, dy, Y, U, V);
}

__global__ void conv_nv12_to_uyvy_kernel(const uint8_t *ypl, const uint8_t *uvpl, int ypitch,
                                         int uvpitch, int src_w, int src_h, int crop_l, int crop_t,
                                         int crop_w, int crop_h, uint8_t *dst, int dst_pitch,
                                         int dst_l, int dst_t, int dst_cw, int dst_ch, int nearest,
                                         int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10);
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01);
        sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11, &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    uint8_t Y, U, V;
    rgb_to_yuv(r, g, b, &Y, &U, &V);
    store_uyvy(dst, dst_pitch, dx, dy, Y, U, V);
}

/* Host convert.c packed layouts: RGBA, BGRx (B,G,R,x=255), RGB, BGR, GRAY8 (Y replicated in,
 * BT.601 luma out). */
#define HIP_PK_RGBA 0
#define HIP_PK_BGRX 1
#define HIP_PK_RGB 2
#define HIP_PK_BGR 3
#define HIP_PK_GRAY 4

static int hip_pack_kind(GstVideoFormat f)
{
    switch (f) {
        case GST_VIDEO_FORMAT_RGBA:
            return HIP_PK_RGBA;
        case GST_VIDEO_FORMAT_BGRx:
            return HIP_PK_BGRX;
        case GST_VIDEO_FORMAT_RGB:
            return HIP_PK_RGB;
        case GST_VIDEO_FORMAT_BGR:
            return HIP_PK_BGR;
        case GST_VIDEO_FORMAT_GRAY8:
            return HIP_PK_GRAY;
        default:
            return -1;
    }
}

static __device__ void sample_packed(const uint8_t *src, int src_pitch, int src_bpp, int kind,
                                     int src_w, int src_h, int sx, int sy, uint8_t *r, uint8_t *g,
                                     uint8_t *b, uint8_t *a)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    const uint8_t *px = src + sy * src_pitch + sx * src_bpp;
    *a = 255;
    if (kind == HIP_PK_GRAY) {
        *r = *g = *b = px[0];
        return;
    }
    if (kind == HIP_PK_RGBA) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
        *a = px[3];
        return;
    }
    if (kind == HIP_PK_BGRX) {
        *b = px[0];
        *g = px[1];
        *r = px[2];
        return;
    }
    if (kind == HIP_PK_RGB) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
        return;
    }
    /* BGR */
    *b = px[0];
    *g = px[1];
    *r = px[2];
}

static __device__ void store_packed(uint8_t *dst, int dst_pitch, int dst_bpp, int kind, int x,
                                    int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    uint8_t *px = dst + y * dst_pitch + x * dst_bpp;
    if (kind == HIP_PK_GRAY) {
        /* Full-range BT.601 luma, the same fixed point as convert.c gray8_luma. */
        px[0] = (uint8_t)((19595u * r + 38470u * g + 7471u * b + 32768u) >> 16);
        return;
    }
    if (kind == HIP_PK_RGBA) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
        px[3] = a;
        return;
    }
    if (kind == HIP_PK_BGRX) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
        px[3] = 255;
        return;
    }
    if (kind == HIP_PK_RGB) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
        return;
    }
    px[0] = b;
    px[1] = g;
    px[2] = r;
}

__global__ void conv_packed_kernel(const uint8_t *src, int src_pitch, int src_bpp, int src_kind,
                                   int src_w, int src_h, int crop_l, int crop_t, int crop_w,
                                   int crop_h, uint8_t *dst, int dst_pitch, int dst_bpp,
                                   int dst_kind, int dst_l, int dst_t, int dst_cw, int dst_ch,
                                   int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    const int vw = flip_swaps_axes(flip) ? dst_ch : dst_cw;
    const int vh = flip_swaps_axes(flip) ? dst_cw : dst_ch;
    uint8_t r, g, b, a;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (vw > 0 ? vw : 1);
        int sy = crop_t + (my * crop_h) / (vh > 0 ? vh : 1);
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, sx, sy, &r, &g, &b, &a);
    }
    else {
        float fx =
            (float)crop_l + ((float)mx + 0.5f) * (float)crop_w / (float)(vw > 0 ? vw : 1) - 0.5f;
        float fy =
            (float)crop_t + ((float)my + 0.5f) * (float)crop_h / (float)(vh > 0 ? vh : 1) - 0.5f;
        int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11, ign;
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, x0, y0, &r00, &g00, &b00,
                      &ign);
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10,
                      &ign);
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01,
                      &ign);
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11,
                      &b11, &ign);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
        a = 255;
    }
    store_packed(dst, dst_pitch, dst_bpp, dst_kind, dst_l + x, dst_t + y, r, g, b, a);
}

static GstVideoFormat gst_fmt_from_nv(NvBufSurfaceColorFormat f)
{
    switch (f) {
        case NVBUF_COLOR_FORMAT_RGBA:
            return GST_VIDEO_FORMAT_RGBA;
        case NVBUF_COLOR_FORMAT_NV12:
        case NVBUF_COLOR_FORMAT_NV12_ER:
        case NVBUF_COLOR_FORMAT_NV12_709:
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            return GST_VIDEO_FORMAT_NV12;
        case NVBUF_COLOR_FORMAT_YUV420:
        case NVBUF_COLOR_FORMAT_YUV420_ER:
            return GST_VIDEO_FORMAT_I420;
        case NVBUF_COLOR_FORMAT_BGRx:
        case NVBUF_COLOR_FORMAT_BGRA:
            return GST_VIDEO_FORMAT_BGRx;
        case NVBUF_COLOR_FORMAT_RGB:
            return GST_VIDEO_FORMAT_RGB;
        case NVBUF_COLOR_FORMAT_BGR:
            return GST_VIDEO_FORMAT_BGR;
        case NVBUF_COLOR_FORMAT_GRAY8:
            return GST_VIDEO_FORMAT_GRAY8;
        case NVBUF_COLOR_FORMAT_UYVY:
            return GST_VIDEO_FORMAT_UYVY;
        default:
            return GST_VIDEO_FORMAT_UNKNOWN;
    }
}

static gboolean hip_acquire_planes(NvBufSurface *surf, guint idx, void **p0, void **p1, void **p2)
{
    NvBufSurfaceParams *sp;
    uint8_t *base;
    if (p0)
        *p0 = NULL;
    if (p1)
        *p1 = NULL;
    if (p2)
        *p2 = NULL;
    if (!surf || !surf->surfaceList || idx >= surf->batchSize || !p0)
        return FALSE;
    sp = &surf->surfaceList[idx];
#ifdef MAINSTREAM_HAVE_VA
    {
        NvBufBatch *b = nvbuf_batch_from_pub(surf);
        if (b && idx < b->nitem && b->items[idx].va) {
            NvVaSurface *va = b->items[idx].va;
            if (nv_va_surface_hip_acquire(va, p0, 0) != NV_VA_OK || !*p0)
                return FALSE;
            if (sp->planeParams.num_planes > 1 && p1)
                (void)nv_va_surface_hip_acquire(va, p1, 1);
            if (sp->planeParams.num_planes > 2 && p2)
                (void)nv_va_surface_hip_acquire(va, p2, 2);
            return TRUE;
        }
    }
#endif
    base = NULL;
    if (NvBufSurfaceMapCudaBuffer(surf, (int)idx) == 0)
        base = (uint8_t *)sp->mappedAddr.cudaPtr;
    if (!base)
        base = (uint8_t *)sp->dataPtr;
    if (!base)
        return FALSE;
    *p0 = base + sp->planeParams.offset[0];
    if (sp->planeParams.num_planes > 1 && p1)
        *p1 = base + sp->planeParams.offset[1];
    if (sp->planeParams.num_planes > 2 && p2)
        *p2 = base + sp->planeParams.offset[2];
    return TRUE;
}

/* Finish only this owner's queued conversion. Diagnostic opt-outs preserve
 * legacy queue/completion modes for matched same-build comparisons. */
static gboolean complete_owned_conversion(hipStream_t stream, gboolean device_wide_wait)
{
    if (device_wide_wait)
        return hipDeviceSynchronize() == hipSuccess;
    hipError_t launch_status = hipGetLastError();
    hipError_t wait_status = hipStreamSynchronize(stream);
    if (wait_status != hipSuccess) {
        /* Do not publish a rejected operation. Drain a transient wait failure
         * before the caller can retry or release its owned surface/scratch. */
        (void)hipStreamSynchronize(stream);
        return FALSE;
    }
    return launch_status == hipSuccess;
}

/* The default scratch has no single owner: its lazily created stream is
 * created, used and retired under this lock. A scratch owned by one element
 * is used by one streaming thread at a time and takes no lock. */
static GMutex g_default_stream_lock;

/* The caller holds g_default_stream_lock when scratch is the default one. */
static gboolean conversion_stream(GstNvHipScratch *scratch, hipStream_t *stream)
{
    *stream = NULL;
    if (scratch->legacy_default_stream)
        return TRUE;
    int device;
    if (hipGetDevice(&device) != hipSuccess)
        return FALSE;
    if (scratch->stream && scratch->stream_device != device && !retire_convert_stream(scratch))
        return FALSE;
    if (!scratch->stream) {
        hipStream_t created = NULL;
        if (hipStreamCreateWithFlags(&created, hipStreamNonBlocking) != hipSuccess)
            return FALSE;
        scratch->stream = created;
        scratch->stream_device = device;
    }
    *stream = scratch->stream;
    return TRUE;
}

static gboolean hip_launch_convert(GstVideoFormat inf, GstVideoFormat outf, int src_w, int src_h,
                                   int dst_w, int dst_h, int crop_l, int crop_t, int crop_w,
                                   int crop_h, int dst_l, int dst_t, int dst_cw, int dst_ch,
                                   int nearest, int flip, const uint8_t *s0, const uint8_t *s1,
                                   const uint8_t *s2, int sp0, int sp1, int sp2, uint8_t *d0,
                                   uint8_t *d1, uint8_t *d2, int dp0, int dp1, int dp2,
                                   hipStream_t stream, gboolean device_wide_wait)
{
    int rgba_rgba = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_RGBA);
    int rgba_nv12 = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_NV12);
    int rgba_i420 = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_I420);
    int nv12_rgba = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_RGBA);
    int nv12_rgb = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_RGB);
    int nv12_nv12 = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_NV12);
    int nv12_i420 = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_I420);
    int i420_rgba = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_RGBA);
    int i420_nv12 = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_NV12);
    int i420_i420 = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_I420);
    int uyvy_rgba = (inf == GST_VIDEO_FORMAT_UYVY && outf == GST_VIDEO_FORMAT_RGBA);
    int uyvy_nv12 = (inf == GST_VIDEO_FORMAT_UYVY && outf == GST_VIDEO_FORMAT_NV12);
    int rgba_uyvy = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_UYVY);
    int nv12_uyvy = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_UYVY);
    int in_pk = hip_pack_kind(inf);
    int out_pk = hip_pack_kind(outf);
    int packed = (in_pk >= 0 && out_pk >= 0);
    dim3 block(16, 16);
    dim3 grid((unsigned)((dst_cw + 15) / 16), (unsigned)((dst_ch + 15) / 16));
    if (!s0 || !d0)
        return FALSE;
    if (s0 == d0 && s1 == d1 && s2 == d2) {
        if (src_w == dst_w && src_h == dst_h && flip == 0 && crop_l == 0 && crop_t == 0 &&
            crop_w == src_w && crop_h == src_h && dst_l == 0 && dst_t == 0 && dst_cw == dst_w &&
            dst_ch == dst_h)
            return TRUE;
        return FALSE;
    }
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    /* A recoverable error from an earlier HIP API call on this thread must
     * not make this frame's kernel launch appear to fail. Exactly one launch
     * follows, and complete_owned_conversion reads its status. */
    (void)hipGetLastError();
    if (rgba_rgba) {
        hipLaunchKernelGGL(conv_rgba_kernel, grid, block, 0, stream, s0, sp0, src_w, src_h, crop_l,
                           crop_t, crop_w, crop_h, d0, dp0, dst_w, dst_h, dst_l, dst_t, dst_cw,
                           dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (packed) {
        int src_bpp = (in_pk == HIP_PK_GRAY)                         ? 1
                      : (in_pk == HIP_PK_RGB || in_pk == HIP_PK_BGR) ? 3
                                                                     : 4;
        int dst_bpp = (out_pk == HIP_PK_GRAY)                          ? 1
                      : (out_pk == HIP_PK_RGB || out_pk == HIP_PK_BGR) ? 3
                                                                       : 4;
        hipLaunchKernelGGL(conv_packed_kernel, grid, block, 0, stream, s0, sp0, src_bpp, in_pk,
                           src_w, src_h, crop_l, crop_t, crop_w, crop_h, d0, dp0, dst_bpp, out_pk,
                           dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (rgba_nv12) {
        if (!d1)
            return FALSE;
        hipLaunchKernelGGL(conv_rgba_to_nv12_kernel, grid, block, 0, stream, s0, sp0, src_w, src_h,
                           crop_l, crop_t, crop_w, crop_h, d0, d1, dp0, dp1, dst_l, dst_t, dst_cw,
                           dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (rgba_i420) {
        if (!d1 || !d2)
            return FALSE;
        hipLaunchKernelGGL(conv_rgba_to_i420_kernel, grid, block, 0, stream, s0, sp0, src_w, src_h,
                           crop_l, crop_t, crop_w, crop_h, d0, d1, d2, dp0, dp1, dp2, dst_l, dst_t,
                           dst_cw, dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (i420_rgba) {
        if (!s1 || !s2)
            return FALSE;
        hipLaunchKernelGGL(conv_i420_to_rgba_kernel, grid, block, 0, stream, s0, s1, s2, sp0, sp1,
                           sp2, src_w, src_h, crop_l, crop_t, crop_w, crop_h, d0, dp0, dst_l, dst_t,
                           dst_cw, dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (i420_nv12) {
        if (!s1 || !s2 || !d1)
            return FALSE;
        hipLaunchKernelGGL(conv_i420_to_nv12_kernel, grid, block, 0, stream, s0, s1, s2, sp0, sp1,
                           sp2, src_w, src_h, crop_l, crop_t, crop_w, crop_h, d0, d1, dp0, dp1,
                           dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (i420_i420) {
        if (!s1 || !s2 || !d1 || !d2)
            return FALSE;
        hipLaunchKernelGGL(conv_i420_scale_kernel, grid, block, 0, stream, s0, s1, s2, sp0, sp1,
                           sp2, src_w, src_h, crop_l, crop_t, crop_w, crop_h, d0, d1, d2, dp0, dp1,
                           dp2, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (nv12_i420) {
        if (!s1 || !d1 || !d2)
            return FALSE;
        hipLaunchKernelGGL(conv_nv12_to_i420_kernel, grid, block, 0, stream, s0, s1, sp0, sp1,
                           src_w, src_h, crop_l, crop_t, crop_w, crop_h, d0, d1, d2, dp0, dp1, dp2,
                           dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (nv12_rgba || nv12_rgb) {
        if (!s1)
            return FALSE;
        hipLaunchKernelGGL(conv_nv12_to_rgb_kernel, grid, block, 0, stream, s0, s1, sp0, sp1, src_w,
                           src_h, crop_l, crop_t, crop_w, crop_h, d0, dp0, dst_l, dst_t, dst_cw,
                           dst_ch, nearest, flip, nv12_rgb ? 3 : 4);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (nv12_nv12) {
        if (!s1 || !d1)
            return FALSE;
        /* Same geometry with no crop, placement or flip maps every pixel to
         * itself under both nearest and bilinear sampling: copy the planes
         * with the runtime's wide 2D copy instead of one byte per thread. */
        if (src_w == dst_w && src_h == dst_h && flip == 0 && crop_l == 0 && crop_t == 0 &&
            crop_w == src_w && crop_h == src_h && dst_l == 0 && dst_t == 0 && dst_cw == dst_w &&
            dst_ch == dst_h && sp0 > 0 && dp0 > 0 && sp1 > 0 && dp1 > 0) {
            size_t y_row = (size_t)src_w;
            size_t uv_row = (size_t)((src_w + 1) / 2) * 2;
            size_t uv_rows = (size_t)((src_h + 1) / 2);
            if ((size_t)sp0 >= y_row && (size_t)dp0 >= y_row && (size_t)sp1 >= uv_row &&
                (size_t)dp1 >= uv_row &&
                hipMemcpy2DAsync(d0, (size_t)dp0, s0, (size_t)sp0, y_row, (size_t)src_h,
                                 hipMemcpyDeviceToDevice, stream) == hipSuccess &&
                hipMemcpy2DAsync(d1, (size_t)dp1, s1, (size_t)sp1, uv_row, uv_rows,
                                 hipMemcpyDeviceToDevice, stream) == hipSuccess)
                return complete_owned_conversion(stream, device_wide_wait);
            /* The runtime refuses some ranges, for example a last padded row
             * that ends past an imported allocation. The kernel below writes
             * every pixel again, after anything already queued, on the same
             * stream. */
            (void)hipGetLastError();
        }
        hipLaunchKernelGGL(conv_nv12_scale_kernel, grid, block, 0, stream, s0, s1, sp0, sp1, src_w,
                           src_h, crop_l, crop_t, crop_w, crop_h, d0, d1, dp0, dp1, dst_cw, dst_ch,
                           nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (uyvy_rgba) {
        hipLaunchKernelGGL(conv_uyvy_to_rgba_kernel, grid, block, 0, stream, s0, sp0, src_w, src_h,
                           crop_l, crop_t, crop_w, crop_h, d0, dp0, dst_l, dst_t, dst_cw, dst_ch,
                           nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (uyvy_nv12) {
        if (!d1)
            return FALSE;
        hipLaunchKernelGGL(conv_uyvy_to_nv12_kernel, grid, block, 0, stream, s0, sp0, src_w, src_h,
                           crop_l, crop_t, crop_w, crop_h, d0, d1, dp0, dp1, dst_l, dst_t, dst_cw,
                           dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (rgba_uyvy) {
        hipLaunchKernelGGL(conv_rgba_to_uyvy_kernel, grid, block, 0, stream, s0, sp0, src_w, src_h,
                           crop_l, crop_t, crop_w, crop_h, d0, dp0, dst_l, dst_t, dst_cw, dst_ch,
                           nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    if (nv12_uyvy) {
        if (!s1)
            return FALSE;
        hipLaunchKernelGGL(conv_nv12_to_uyvy_kernel, grid, block, 0, stream, s0, s1, sp0, sp1,
                           src_w, src_h, crop_l, crop_t, crop_w, crop_h, d0, dp0, dst_l, dst_t,
                           dst_cw, dst_ch, nearest, flip);
        return complete_owned_conversion(stream, device_wide_wait);
    }
    return FALSE;
}

static gboolean hip_convert_surfaces(GstNvHipScratch *scratch, NvBufSurface *in, guint in_idx,
                                     NvBufSurface *out, guint out_idx, const GstNvCrop *src_crop,
                                     const GstNvCrop *dst_crop, gint interpolation, gint flip,
                                     gboolean allow_odd, gboolean input_ready)
{
    NvBufSurfaceParams *isp, *osp;
    GstVideoFormat inf, outf;
    void *s0 = NULL, *s1 = NULL, *s2 = NULL, *d0 = NULL, *d1 = NULL, *d2 = NULL;
    int src_w, src_h, dst_w, dst_h, crop_l, crop_t, crop_w, crop_h, dst_l, dst_t, dst_cw, dst_ch;
    int nearest;
    if (!in || !out || in_idx >= in->batchSize || out_idx >= out->batchSize)
        return FALSE;
    if (in->memType != NVBUF_MEM_CUDA_DEVICE || out->memType != NVBUF_MEM_CUDA_DEVICE)
        return FALSE;
    if (!gst_nv_hip_available())
        return FALSE;
    isp = &in->surfaceList[in_idx];
    osp = &out->surfaceList[out_idx];
    inf = gst_fmt_from_nv(isp->colorFormat);
    outf = gst_fmt_from_nv(osp->colorFormat);
    if (inf == GST_VIDEO_FORMAT_UNKNOWN || outf == GST_VIDEO_FORMAT_UNKNOWN)
        return FALSE;
    if (!hip_acquire_planes(in, in_idx, &s0, &s1, &s2) ||
        !hip_acquire_planes(out, out_idx, &d0, &d1, &d2))
        return FALSE;
    src_w = (int)isp->width;
    src_h = (int)isp->height;
    dst_w = (int)osp->width;
    dst_h = (int)osp->height;
    GstNvCrop sc = {0}, dc = {0};
    if (src_crop)
        sc = *src_crop;
    if (dst_crop)
        dc = *dst_crop;
    gst_nv_clamp_crop(&sc, src_w, src_h, allow_odd);
    gst_nv_clamp_crop(&dc, dst_w, dst_h, allow_odd);
    crop_l = sc.left;
    crop_t = sc.top;
    crop_w = sc.width;
    crop_h = sc.height;
    dst_l = dc.left;
    dst_t = dc.top;
    dst_cw = dc.width;
    dst_ch = dc.height;
    if (crop_w <= 0 || crop_h <= 0 || dst_cw <= 0 || dst_ch <= 0)
        return FALSE;
    nearest = (interpolation == 0 || interpolation == 6);
    if (!input_ready && NvBufSurfaceSyncForDevice(in, (int)in_idx, -1) != 0)
        return FALSE;
    /* Callers without a scratch of their own borrow the default one. Hold its
     * lock from stream selection until this conversion has completed, so a
     * concurrent caller can neither create a second stream nor retire the one
     * this kernel is queued on. */
    GstNvHipScratch *owner = scratch ? scratch : default_hip_scratch();
    if (!owner)
        return FALSE;
    gboolean shared = owner->process_shared;
    if (shared)
        g_mutex_lock(&g_default_stream_lock);
    hipStream_t stream = NULL;
    gboolean ok =
        conversion_stream(owner, &stream) &&
        hip_launch_convert(inf, outf, src_w, src_h, dst_w, dst_h, crop_l, crop_t, crop_w, crop_h,
                           dst_l, dst_t, dst_cw, dst_ch, nearest, flip, (const uint8_t *)s0,
                           (const uint8_t *)s1, (const uint8_t *)s2,
                           (int)isp->planeParams.pitch[0], (int)isp->planeParams.pitch[1],
                           (int)isp->planeParams.pitch[2], (uint8_t *)d0, (uint8_t *)d1,
                           (uint8_t *)d2, (int)osp->planeParams.pitch[0],
                           (int)osp->planeParams.pitch[1], (int)osp->planeParams.pitch[2], stream,
                           owner->device_wide_wait);
    if (shared)
        g_mutex_unlock(&g_default_stream_lock);
    return ok;
}

gboolean gst_nv_convert_frame_hip(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd)
{
    return gst_nv_convert_frame_hip_scratch(default_hip_scratch(), in, out, src_crop, dst_crop,
                                            interpolation, flip, allow_odd, FALSE, FALSE);
}

/* Only memory:NVMM caps make a buffer's memory an NvBufSurface descriptor;
 * under other caps a descriptor-sized memory holds pixels and only a surface
 * attached as qdata counts (the element's output_surface rule). */
static NvBufSurface *frame_surface(GstBuffer *buf, gboolean nvmm)
{
    if (!buf)
        return NULL;
    if (nvmm)
        return gst_nv_convert_peek_surface(buf);
    return (NvBufSurface *)gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                     g_quark_from_static_string("nvbufsurface"));
}

gboolean gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, const GstVideoFrame *in,
                                          GstVideoFrame *out, const GstNvCrop *src_crop,
                                          const GstNvCrop *dst_crop, gint interpolation, gint flip,
                                          gboolean allow_odd, gboolean in_nvmm, gboolean out_nvmm)
{
    (void)allow_odd;
    if (!scratch || !in || !out)
        return FALSE;
    scratch->next = 0;
    GstVideoFormat inf = GST_VIDEO_FRAME_FORMAT(in);
    GstVideoFormat outf = GST_VIDEO_FRAME_FORMAT(out);
    int rgba_rgba = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_RGBA);
    int rgba_nv12 = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_NV12);
    int rgba_i420 = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_I420);
    int nv12_rgba = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_RGBA);
    int nv12_rgb = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_RGB);
    int nv12_nv12 = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_NV12);
    int nv12_i420 = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_I420);
    int i420_rgba = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_RGBA);
    int i420_nv12 = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_NV12);
    int i420_i420 = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_I420);
    int uyvy_rgba = (inf == GST_VIDEO_FORMAT_UYVY && outf == GST_VIDEO_FORMAT_RGBA);
    int uyvy_nv12 = (inf == GST_VIDEO_FORMAT_UYVY && outf == GST_VIDEO_FORMAT_NV12);
    int rgba_uyvy = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_UYVY);
    int nv12_uyvy = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_UYVY);
    int in_pk = hip_pack_kind(inf);
    int out_pk = hip_pack_kind(outf);
    int packed = (in_pk >= 0 && out_pk >= 0);
    if (!rgba_rgba && !rgba_nv12 && !rgba_i420 && !nv12_rgba && !nv12_rgb && !nv12_nv12 &&
        !nv12_i420 && !i420_rgba && !i420_nv12 && !i420_i420 && !uyvy_rgba && !uyvy_nv12 &&
        !rgba_uyvy && !nv12_uyvy && !packed)
        return FALSE;
    if (!gst_nv_hip_available())
        return FALSE;
    int src_w = (int)GST_VIDEO_FRAME_WIDTH(in);
    int src_h = (int)GST_VIDEO_FRAME_HEIGHT(in);
    int dst_w = (int)GST_VIDEO_FRAME_WIDTH(out);
    int dst_h = (int)GST_VIDEO_FRAME_HEIGHT(out);
    GstNvCrop sc = {0}, dc = {0};
    if (src_crop)
        sc = *src_crop;
    if (dst_crop)
        dc = *dst_crop;
    gst_nv_clamp_crop(&sc, src_w, src_h, allow_odd);
    gst_nv_clamp_crop(&dc, dst_w, dst_h, allow_odd);
    int crop_l = sc.left, crop_t = sc.top, crop_w = sc.width, crop_h = sc.height;
    int dst_l = dc.left, dst_t = dc.top, dst_cw = dc.width, dst_ch = dc.height;
    if (crop_w <= 0 || crop_h <= 0 || dst_cw <= 0 || dst_ch <= 0)
        return FALSE;
    {
        NvBufSurface *is = frame_surface(in->buffer, in_nvmm);
        NvBufSurface *os = frame_surface(out->buffer, out_nvmm);
        if (is && os && is->memType == NVBUF_MEM_CUDA_DEVICE &&
            os->memType == NVBUF_MEM_CUDA_DEVICE)
            return hip_convert_surfaces(scratch, is, 0, os, 0, &sc, &dc, interpolation, flip,
                                        allow_odd, FALSE);
    }
    int nearest = (interpolation == 0 || interpolation == 6);
    dim3 block(16, 16);
    dim3 grid((unsigned)((dst_cw + 15) / 16), (unsigned)((dst_ch + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;

    if (rgba_rgba) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *ds = NULL, *dd = NULL;
        if (!scratch_buf(scratch, src_bytes, &ds) || !scratch_buf(scratch, dst_bytes, &dd))
            return FALSE;
        const uint8_t *hs = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(in, 0);
        uint8_t *hd = (uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(out, 0);
        if (counted_hip_memcpy(ds, hs, src_bytes, hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_rgba_kernel, grid, block, 0, 0, (const uint8_t *)ds, src_pitch,
                           src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dd, dst_pitch,
                           dst_w, dst_h, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(hd, dd, dst_bytes, hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (packed) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int src_bpp = (int)GST_VIDEO_FRAME_COMP_PSTRIDE(in, 0);
        int dst_bpp = (int)GST_VIDEO_FRAME_COMP_PSTRIDE(out, 0);
        if (src_bpp < 1)
            src_bpp = 1;
        if (dst_bpp < 1)
            dst_bpp = 1;
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *ds = NULL, *dd = NULL;
        if (!scratch_buf(scratch, src_bytes, &ds) || !scratch_buf(scratch, dst_bytes, &dd))
            return FALSE;
        if (counted_hip_memcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes,
                               hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_packed_kernel, grid, block, 0, 0, (const uint8_t *)ds, src_pitch,
                           src_bpp, in_pk, src_w, src_h, crop_l, crop_t, crop_w, crop_h,
                           (uint8_t *)dd, dst_pitch, dst_bpp, out_pk, dst_l, dst_t, dst_cw, dst_ch,
                           nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dd, dst_bytes,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (rgba_nv12) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int duvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t duvb = (size_t)duvp * (size_t)(dst_h / 2);
        void *ds = NULL, *dy = NULL, *duv = NULL;
        if (!scratch_buf(scratch, src_bytes, &ds) || !scratch_buf(scratch, dyb, &dy) ||
            !scratch_buf(scratch, duvb, &duv))
            return FALSE;
        if (counted_hip_memcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes,
                               hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_rgba_to_nv12_kernel, grid, block, 0, 0, (const uint8_t *)ds,
                           src_pitch, src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dy,
                           (uint8_t *)duv, dyp, duvp, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), duv, duvb,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (rgba_i420) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int dupitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        int dvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 2);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t dub = (size_t)dupitch * (size_t)(dst_h / 2);
        size_t dvb = (size_t)dvpitch * (size_t)(dst_h / 2);
        void *ds = NULL, *dy = NULL, *du = NULL, *dv = NULL;
        if (!scratch_buf(scratch, src_bytes, &ds) || !scratch_buf(scratch, dyb, &dy) ||
            !scratch_buf(scratch, dub, &du) || !scratch_buf(scratch, dvb, &dv))
            return FALSE;
        if (counted_hip_memcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes,
                               hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_rgba_to_i420_kernel, grid, block, 0, 0, (const uint8_t *)ds,
                           src_pitch, src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dy,
                           (uint8_t *)du, (uint8_t *)dv, dyp, dupitch, dvpitch, dst_l, dst_t,
                           dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), du, dub,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 2), dv, dvb,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (i420_rgba) {
        int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int sup = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int svp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 2);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t syb = (size_t)syp * (size_t)src_h;
        size_t sub = (size_t)sup * (size_t)(src_h / 2);
        size_t svb = (size_t)svp * (size_t)(src_h / 2);
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *sy = NULL, *su = NULL, *sv = NULL, *dd = NULL;
        if (!scratch_buf(scratch, syb, &sy) || !scratch_buf(scratch, sub, &su) ||
            !scratch_buf(scratch, svb, &sv) || !scratch_buf(scratch, dst_bytes, &dd))
            return FALSE;
        if (counted_hip_memcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
                hipSuccess ||
            counted_hip_memcpy(su, GST_VIDEO_FRAME_PLANE_DATA(in, 1), sub, hipMemcpyHostToDevice) !=
                hipSuccess ||
            counted_hip_memcpy(sv, GST_VIDEO_FRAME_PLANE_DATA(in, 2), svb, hipMemcpyHostToDevice) !=
                hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_i420_to_rgba_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)su, (const uint8_t *)sv, syp, sup, svp, src_w, src_h,
                           crop_l, crop_t, crop_w, crop_h, (uint8_t *)dd, dst_pitch, dst_l, dst_t,
                           dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dd, dst_bytes,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (i420_nv12) {
        int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int supitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int svpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 2);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int duvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        size_t syb = (size_t)syp * (size_t)src_h;
        size_t sub = (size_t)supitch * (size_t)(src_h / 2);
        size_t svb = (size_t)svpitch * (size_t)(src_h / 2);
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t duvb = (size_t)duvp * (size_t)(dst_h / 2);
        void *sy = NULL, *su = NULL, *sv = NULL, *dy = NULL, *duv = NULL;
        if (!scratch_buf(scratch, syb, &sy) || !scratch_buf(scratch, sub, &su) ||
            !scratch_buf(scratch, svb, &sv) || !scratch_buf(scratch, dyb, &dy) ||
            !scratch_buf(scratch, duvb, &duv))
            return FALSE;
        if (counted_hip_memcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
                hipSuccess ||
            counted_hip_memcpy(su, GST_VIDEO_FRAME_PLANE_DATA(in, 1), sub, hipMemcpyHostToDevice) !=
                hipSuccess ||
            counted_hip_memcpy(sv, GST_VIDEO_FRAME_PLANE_DATA(in, 2), svb, hipMemcpyHostToDevice) !=
                hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_i420_to_nv12_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)su, (const uint8_t *)sv, syp, supitch, svpitch, src_w,
                           src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dy, (uint8_t *)duv,
                           dyp, duvp, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), duv, duvb,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (i420_i420) {
        int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int supitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int svpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 2);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int dupitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        int dvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 2);
        size_t syb = (size_t)syp * (size_t)src_h;
        size_t sub = (size_t)supitch * (size_t)(src_h / 2);
        size_t svb = (size_t)svpitch * (size_t)(src_h / 2);
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t dub = (size_t)dupitch * (size_t)(dst_h / 2);
        size_t dvb = (size_t)dvpitch * (size_t)(dst_h / 2);
        void *sy = NULL, *su = NULL, *sv = NULL, *dy = NULL, *du = NULL, *dv = NULL;
        if (!scratch_buf(scratch, syb, &sy) || !scratch_buf(scratch, sub, &su) ||
            !scratch_buf(scratch, svb, &sv) || !scratch_buf(scratch, dyb, &dy) ||
            !scratch_buf(scratch, dub, &du) || !scratch_buf(scratch, dvb, &dv))
            return FALSE;
        if (counted_hip_memcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
                hipSuccess ||
            counted_hip_memcpy(su, GST_VIDEO_FRAME_PLANE_DATA(in, 1), sub, hipMemcpyHostToDevice) !=
                hipSuccess ||
            counted_hip_memcpy(sv, GST_VIDEO_FRAME_PLANE_DATA(in, 2), svb, hipMemcpyHostToDevice) !=
                hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_i420_scale_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)su, (const uint8_t *)sv, syp, supitch, svpitch, src_w,
                           src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dy, (uint8_t *)du,
                           (uint8_t *)dv, dyp, dupitch, dvpitch, dst_l, dst_t, dst_cw, dst_ch,
                           nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), du, dub,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 2), dv, dvb,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (nv12_i420) {
        int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int suvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int dupitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        int dvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 2);
        size_t syb = (size_t)syp * (size_t)src_h;
        size_t suvb = (size_t)suvp * (size_t)(src_h / 2);
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t dub = (size_t)dupitch * (size_t)(dst_h / 2);
        size_t dvb = (size_t)dvpitch * (size_t)(dst_h / 2);
        void *sy = NULL, *suv = NULL, *dy = NULL, *du = NULL, *dv = NULL;
        if (!scratch_buf(scratch, syb, &sy) || !scratch_buf(scratch, suvb, &suv) ||
            !scratch_buf(scratch, dyb, &dy) || !scratch_buf(scratch, dub, &du) ||
            !scratch_buf(scratch, dvb, &dv))
            return FALSE;
        if (counted_hip_memcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
                hipSuccess ||
            counted_hip_memcpy(suv, GST_VIDEO_FRAME_PLANE_DATA(in, 1), suvb,
                               hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_nv12_to_i420_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)suv, syp, suvp, src_w, src_h, crop_l, crop_t, crop_w,
                           crop_h, (uint8_t *)dy, (uint8_t *)du, (uint8_t *)dv, dyp, dupitch,
                           dvpitch, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), du, dub,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 2), dv, dvb,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (uyvy_rgba) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *ds = NULL, *dd = NULL;
        if (!scratch_buf(scratch, src_bytes, &ds) || !scratch_buf(scratch, dst_bytes, &dd))
            return FALSE;
        if (counted_hip_memcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes,
                               hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_uyvy_to_rgba_kernel, grid, block, 0, 0, (const uint8_t *)ds,
                           src_pitch, src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dd,
                           dst_pitch, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dd, dst_bytes,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (uyvy_nv12) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int duvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t duvb = (size_t)duvp * (size_t)(dst_h / 2);
        void *ds = NULL, *dypl = NULL, *duv = NULL;
        if (!scratch_buf(scratch, src_bytes, &ds) || !scratch_buf(scratch, dyb, &dypl) ||
            !scratch_buf(scratch, duvb, &duv))
            return FALSE;
        if (counted_hip_memcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes,
                               hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_uyvy_to_nv12_kernel, grid, block, 0, 0, (const uint8_t *)ds,
                           src_pitch, src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dypl,
                           (uint8_t *)duv, dyp, duvp, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dypl, dyb,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), duv, duvb,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (rgba_uyvy) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *ds = NULL, *dd = NULL;
        if (!scratch_buf(scratch, src_bytes, &ds) || !scratch_buf(scratch, dst_bytes, &dd))
            return FALSE;
        if (counted_hip_memcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes,
                               hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_rgba_to_uyvy_kernel, grid, block, 0, 0, (const uint8_t *)ds,
                           src_pitch, src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dd,
                           dst_pitch, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dd, dst_bytes,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    if (nv12_uyvy) {
        int sypitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int suvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t syb = (size_t)sypitch * (size_t)src_h;
        size_t suvb = (size_t)suvp * (size_t)(src_h / 2);
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *sypl = NULL, *suv = NULL, *dd = NULL;
        if (!scratch_buf(scratch, syb, &sypl) || !scratch_buf(scratch, suvb, &suv) ||
            !scratch_buf(scratch, dst_bytes, &dd))
            return FALSE;
        if (counted_hip_memcpy(sypl, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb,
                               hipMemcpyHostToDevice) != hipSuccess ||
            counted_hip_memcpy(suv, GST_VIDEO_FRAME_PLANE_DATA(in, 1), suvb,
                               hipMemcpyHostToDevice) != hipSuccess)
            return FALSE;
        hipLaunchKernelGGL(conv_nv12_to_uyvy_kernel, grid, block, 0, 0, (const uint8_t *)sypl,
                           (const uint8_t *)suv, sypitch, suvp, src_w, src_h, crop_l, crop_t,
                           crop_w, crop_h, (uint8_t *)dd, dst_pitch, dst_l, dst_t, dst_cw, dst_ch,
                           nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dd, dst_bytes,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
    int suvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
    size_t syb = (size_t)syp * (size_t)src_h;
    size_t suvb = (size_t)suvp * (size_t)(src_h / 2);
    void *dy = NULL, *duv = NULL, *sy = NULL, *suv = NULL;
    if (!scratch_buf(scratch, syb, &sy) || !scratch_buf(scratch, suvb, &suv))
        return FALSE;
    if (counted_hip_memcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
        hipSuccess)
        return FALSE;
    if (counted_hip_memcpy(suv, GST_VIDEO_FRAME_PLANE_DATA(in, 1), suvb, hipMemcpyHostToDevice) !=
        hipSuccess)
        return FALSE;

    if (nv12_rgba || nv12_rgb) {
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        if (!scratch_buf(scratch, dst_bytes, &dy))
            return FALSE;
        hipLaunchKernelGGL(conv_nv12_to_rgb_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)suv, syp, suvp, src_w, src_h, crop_l, crop_t, crop_w,
                           crop_h, (uint8_t *)dy, dst_pitch, dst_l, dst_t, dst_cw, dst_ch, nearest,
                           flip, nv12_rgb ? 3 : 4);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dst_bytes,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }

    /* NV12 → NV12 */
    {
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int duvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t duvb = (size_t)duvp * (size_t)(dst_h / 2);
        if (!scratch_buf(scratch, dyb, &dy) || !scratch_buf(scratch, duvb, &duv))
            return FALSE;
        hipLaunchKernelGGL(conv_nv12_scale_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)suv, syp, suvp, src_w, src_h, crop_l, crop_t, crop_w,
                           crop_h, (uint8_t *)dy, (uint8_t *)duv, dyp, duvp, dst_cw, dst_ch,
                           nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            return FALSE;
        if (counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb,
                               hipMemcpyDeviceToHost) != hipSuccess ||
            counted_hip_memcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), duv, duvb,
                               hipMemcpyDeviceToHost) != hipSuccess)
            return FALSE;
        return TRUE;
    }
}

gboolean gst_nv_convert_surface_hip(NvBufSurface *in, guint in_idx, NvBufSurface *out,
                                    guint out_idx, const GstNvCrop *src_crop,
                                    const GstNvCrop *dst_crop, gint interpolation, gint flip,
                                    gboolean allow_odd)
{
    return gst_nv_convert_surface_hip_scratch(default_hip_scratch(), in, in_idx, out, out_idx,
                                              src_crop, dst_crop, interpolation, flip, allow_odd);
}

gboolean gst_nv_convert_surface_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *in,
                                            guint in_idx, NvBufSurface *out, guint out_idx,
                                            const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                            gint interpolation, gint flip, gboolean allow_odd)
{
    if (scratch)
        scratch->next = 0;
    return hip_convert_surfaces(scratch, in, in_idx, out, out_idx, src_crop, dst_crop,
                                interpolation, flip, allow_odd, FALSE);
}

gboolean gst_nv_convert_va_ready_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *in,
                                             guint in_idx, NvBufSurface *out, guint out_idx,
                                             const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                             gint interpolation, gint flip, gboolean allow_odd)
{
    if (scratch)
        scratch->next = 0;
    return hip_convert_surfaces(scratch, in, in_idx, out, out_idx, src_crop, dst_crop,
                                interpolation, flip, allow_odd, TRUE);
}
