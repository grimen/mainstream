/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP kernels for CV-CUDA operators. Clean-room; not NVIDIA CUDA CV-CUDA.
 */
#include "cvcuda_hip.h"

#include <hip/hip_runtime.h>
#include <math.h>
#include <string.h>

static int hip_ok(hipError_t e)
{
    return e == hipSuccess ? CVCUDA_OK : CVCUDA_ERR_DEVICE;
}

extern "C" int cvcuda_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return 0;
    return 1;
}

extern "C" int cvcuda_hip_alloc(void **p, size_t n)
{
    if (!p || !n)
        return CVCUDA_ERR_INVALID;
    *p = NULL;
    return hip_ok(hipMalloc(p, n));
}

extern "C" void cvcuda_hip_free(void *p)
{
    if (p)
        (void)hipFree(p);
}

extern "C" int cvcuda_hip_memcpy(void *dst, const void *src, size_t n, int kind)
{
    hipMemcpyKind k;
    if (!dst || !src || !n)
        return CVCUDA_ERR_INVALID;
    switch (kind) {
        case CVCUDA_MEMCPY_H2D:
            k = hipMemcpyHostToDevice;
            break;
        case CVCUDA_MEMCPY_D2H:
            k = hipMemcpyDeviceToHost;
            break;
        case CVCUDA_MEMCPY_D2D:
            k = hipMemcpyDeviceToDevice;
            break;
        default:
            k = hipMemcpyHostToHost;
            break;
    }
    return hip_ok(hipMemcpy(dst, src, n, k));
}

static int stage_in(const CvcudaTensor *t, void **ptr, int *tmp)
{
    *tmp = 0;
    if (!t || !t->data)
        return CVCUDA_ERR_INVALID;
    if (t->device == CVCUDA_DEVICE_HIP) {
        *ptr = t->data;
        return CVCUDA_OK;
    }
    if (cvcuda_hip_alloc(ptr, t->nbytes) != CVCUDA_OK)
        return CVCUDA_ERR_NOMEM;
    *tmp = 1;
    if (cvcuda_hip_memcpy(*ptr, t->data, t->nbytes, CVCUDA_MEMCPY_H2D) != CVCUDA_OK) {
        cvcuda_hip_free(*ptr);
        *ptr = NULL;
        return CVCUDA_ERR_DEVICE;
    }
    return CVCUDA_OK;
}

static int stage_out(CvcudaTensor *t, void **ptr, int *tmp)
{
    *tmp = 0;
    if (!t || !t->data)
        return CVCUDA_ERR_INVALID;
    if (t->device == CVCUDA_DEVICE_HIP) {
        *ptr = t->data;
        return CVCUDA_OK;
    }
    if (cvcuda_hip_alloc(ptr, t->nbytes) != CVCUDA_OK)
        return CVCUDA_ERR_NOMEM;
    *tmp = 1;
    return CVCUDA_OK;
}

static int unstage_out(CvcudaTensor *t, void *ptr, int tmp)
{
    int st = CVCUDA_OK;
    if (tmp) {
        st = cvcuda_hip_memcpy(t->data, ptr, t->nbytes, CVCUDA_MEMCPY_D2H);
        cvcuda_hip_free(ptr);
    }
    return st;
}

static dim3 grid_for(int w, int h)
{
    return dim3((unsigned)((w + 15) / 16), (unsigned)((h + 15) / 16), 1);
}

__device__ static int dclampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

__device__ static unsigned char dclampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (unsigned char)v;
}

__device__ static const unsigned char *at(const unsigned char *p, int y, int x, int stride, int ch)
{
    return p + y * stride + x * ch;
}

__device__ static unsigned char *atw(unsigned char *p, int y, int x, int stride, int ch)
{
    return p + y * stride + x * ch;
}

__device__ static void sample_u8(const unsigned char *src, int sw, int sh, int stride, int ch,
                                 float fx, float fy, int linear, unsigned char *out)
{
    int c, x0, y0, x1, y1;
    float tx, ty;
    const unsigned char *s00, *s10, *s01, *s11;
    if (!linear) {
        int x = dclampi((int)floorf(fx + 0.5f), 0, sw - 1);
        int y = dclampi((int)floorf(fy + 0.5f), 0, sh - 1);
        const unsigned char *s = at(src, y, x, stride, ch);
        for (c = 0; c < ch; c++)
            out[c] = s[c];
        return;
    }
    x0 = (int)floorf(fx);
    y0 = (int)floorf(fy);
    tx = fx - (float)x0;
    ty = fy - (float)y0;
    x1 = x0 + 1;
    y1 = y0 + 1;
    x0 = dclampi(x0, 0, sw - 1);
    x1 = dclampi(x1, 0, sw - 1);
    y0 = dclampi(y0, 0, sh - 1);
    y1 = dclampi(y1, 0, sh - 1);
    s00 = at(src, y0, x0, stride, ch);
    s10 = at(src, y0, x1, stride, ch);
    s01 = at(src, y1, x0, stride, ch);
    s11 = at(src, y1, x1, stride, ch);
    for (c = 0; c < ch; c++) {
        float v = (1.f - tx) * (1.f - ty) * s00[c] + tx * (1.f - ty) * s10[c] +
                  (1.f - tx) * ty * s01[c] + tx * ty * s11[c];
        out[c] = dclampu8((int)(v + 0.5f));
    }
}

__global__ void k_resize_u8(const unsigned char *src, int sw, int sh, int ss, unsigned char *dst,
                            int dw, int dh, int ds, int ch, int linear)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    float fx, fy;
    unsigned char tmp[8];
    if (x >= dw || y >= dh)
        return;
    if (!linear) {
        fx = (float)(x * sw) / (float)(dw > 0 ? dw : 1);
        fy = (float)(y * sh) / (float)(dh > 0 ? dh : 1);
    }
    else {
        fx = ((float)x + 0.5f) * (float)sw / (float)(dw > 0 ? dw : 1) - 0.5f;
        fy = ((float)y + 0.5f) * (float)sh / (float)(dh > 0 ? dh : 1) - 0.5f;
    }
    sample_u8(src, sw, sh, ss, ch, fx, fy, linear, tmp);
    {
        int c;
        unsigned char *o = atw(dst, y, x, ds, ch);
        for (c = 0; c < ch; c++)
            o[c] = tmp[c];
    }
}

__device__ static unsigned char gray_of(const unsigned char *p, int bgr)
{
    float r = bgr ? p[2] : p[0];
    float g = p[1];
    float b = bgr ? p[0] : p[2];
    return dclampu8((int)(0.299f * r + 0.587f * g + 0.114f * b + 0.5f));
}

__global__ void k_cvt_u8(const unsigned char *src, unsigned char *dst, int w, int h, int ss, int ds,
                         int sc, int dc, int code)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    const unsigned char *s;
    unsigned char *d;
    if (x >= w || y >= h)
        return;
    s = at(src, y, x, ss, sc);
    d = atw(dst, y, x, ds, dc);
    switch (code) {
        case CVCUDA_RGB2GRAY:
            d[0] = gray_of(s, 0);
            break;
        case CVCUDA_BGR2GRAY:
            d[0] = gray_of(s, 1);
            break;
        case CVCUDA_RGBA2GRAY:
            d[0] = gray_of(s, 0);
            break;
        case CVCUDA_BGRA2GRAY:
            d[0] = gray_of(s, 1);
            break;
        case CVCUDA_GRAY2RGB:
            d[0] = d[1] = d[2] = s[0];
            break;
        case CVCUDA_RGB2RGBA:
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            d[3] = 255;
            break;
        case CVCUDA_RGBA2RGB:
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            break;
        case CVCUDA_RGB2BGR:
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
            break;
        default:
            break;
    }
}

__global__ void k_crop(const unsigned char *src, unsigned char *dst, int sw, int sh, int ss, int dw,
                       int dh, int ds, int n, int ox, int oy)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int sx, sy, i;
    if (x >= dw || y >= dh)
        return;
    sx = ox + x;
    sy = oy + y;
    if (sx < 0 || sy < 0 || sx >= sw || sy >= sh) {
        for (i = 0; i < n; i++)
            dst[y * ds + x * n + i] = 0;
        return;
    }
    for (i = 0; i < n; i++)
        dst[y * ds + x * n + i] = src[sy * ss + sx * n + i];
}

__global__ void k_norm_f32(const float *src, float *dst, int w, int h, int ch, int ss, int ds,
                           float b0, float b1, float b2, float s0, float s1, float s2, int nbase,
                           int nscale, int flags, float gscale, float gshift, float eps)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int c;
    const float *s;
    float *d;
    float base[4], sc[4];
    if (x >= w || y >= h)
        return;
    base[0] = b0;
    base[1] = b1;
    base[2] = b2;
    sc[0] = s0;
    sc[1] = s1;
    sc[2] = s2;
    s = (const float *)((const unsigned char *)src + y * ss) + x * ch;
    d = (float *)((unsigned char *)dst + y * ds) + x * ch;
    for (c = 0; c < ch; c++) {
        float b = nbase > 0 ? base[c % (nbase > 3 ? 3 : nbase)] : 0.f;
        float sv = nscale > 0 ? sc[c % (nscale > 3 ? 3 : nscale)] : 1.f;
        if (flags & CVCUDA_NORMALIZE_SCALE_IS_STDDEV)
            sv = 1.f / (sv + eps);
        d[c] = (s[c] - b) * sv * gscale + gshift;
    }
}

__global__ void k_norm_u8(const unsigned char *src, unsigned char *dst, int w, int h, int ch,
                          int ss, int ds, float b0, float b1, float b2, float s0, float s1,
                          float s2, int nbase, int nscale, int flags, float gscale, float gshift,
                          float eps)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int c;
    const unsigned char *s;
    unsigned char *d;
    float base[3], sc[3];
    if (x >= w || y >= h)
        return;
    base[0] = b0;
    base[1] = b1;
    base[2] = b2;
    sc[0] = s0;
    sc[1] = s1;
    sc[2] = s2;
    s = at(src, y, x, ss, ch);
    d = atw(dst, y, x, ds, ch);
    for (c = 0; c < ch; c++) {
        float b = nbase > 0 ? base[c % (nbase > 3 ? 3 : nbase)] : 0.f;
        float sv = nscale > 0 ? sc[c % (nscale > 3 ? 3 : nscale)] : 1.f;
        if (flags & CVCUDA_NORMALIZE_SCALE_IS_STDDEV)
            sv = 1.f / (sv + eps);
        d[c] = dclampu8((int)(((float)s[c] - b) * sv * gscale + gshift + 0.5f));
    }
}

__global__ void k_convert(const unsigned char *src, unsigned char *dst, int w, int h, int ch,
                          int sd, int dd, int ss, int ds, float scale, float offset)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int c;
    if (x >= w || y >= h)
        return;
    for (c = 0; c < ch; c++) {
        float v;
        if (sd == CVCUDA_DTYPE_F32)
            v = ((const float *)(src + y * ss))[x * ch + c];
        else
            v = (float)src[y * ss + x * ch + c];
        v = v * scale + offset;
        if (dd == CVCUDA_DTYPE_F32)
            ((float *)(dst + y * ds))[x * ch + c] = v;
        else
            dst[y * ds + x * ch + c] = dclampu8((int)(v + 0.5f));
    }
}

__global__ void k_gauss_u8(const unsigned char *src, unsigned char *dst, int w, int h, int ch,
                           int ss, int ds, int r, float sigma)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int c, ky, kx;
    if (x >= w || y >= h)
        return;
    for (c = 0; c < ch; c++) {
        float acc = 0.f, wt = 0.f;
        for (ky = -r; ky <= r; ky++) {
            for (kx = -r; kx <= r; kx++) {
                int sx = dclampi(x + kx, 0, w - 1);
                int sy = dclampi(y + ky, 0, h - 1);
                float d2 = (float)(kx * kx + ky * ky);
                float k = expf(-d2 / (2.f * sigma * sigma));
                acc += k * (float)at(src, sy, sx, ss, ch)[c];
                wt += k;
            }
        }
        atw(dst, y, x, ds, ch)[c] = dclampu8((int)(acc / (wt > 0.f ? wt : 1.f) + 0.5f));
    }
}

__global__ void k_composite_u8(const unsigned char *fg, const unsigned char *bg,
                               const unsigned char *mask, unsigned char *dst, int w, int h, int ch,
                               int fs, int bs, int ms, int ds)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int c;
    float a;
    if (x >= w || y >= h)
        return;
    a = (float)mask[y * ms + x] / 255.f;
    for (c = 0; c < ch; c++) {
        unsigned char f = at(fg, y, x, fs, ch)[c];
        unsigned char b = at(bg, y, x, bs, ch)[c];
        atw(dst, y, x, ds, ch)[c] = dclampu8((int)(f * a + b * (1.f - a) + 0.5f));
    }
}

__global__ void k_warp_u8(const unsigned char *src, unsigned char *dst, int sw, int sh, int ss,
                          int dw, int dh, int ds, int ch, float a, float b, float tx, float c,
                          float d, float ty, int linear)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    float fx, fy;
    unsigned char tmp[8];
    if (x >= dw || y >= dh)
        return;
    fx = a * (float)x + b * (float)y + tx;
    fy = c * (float)x + d * (float)y + ty;
    sample_u8(src, sw, sh, ss, ch, fx, fy, linear, tmp);
    {
        int c;
        unsigned char *o = atw(dst, y, x, ds, ch);
        for (c = 0; c < ch; c++)
            o[c] = tmp[c];
    }
}

extern "C" int cvcuda_hip_resize(const CvcudaTensor *src, CvcudaTensor *dst, int interp)
{
    void *s = NULL, *d = NULL;
    int stmp = 0, dtmp = 0, st, linear;
    dim3 block(16, 16);
    if (!src || !dst || src->dtype != CVCUDA_DTYPE_U8)
        return CVCUDA_ERR_UNSUPPORTED;
    st = stage_in(src, &s, &stmp);
    if (st != CVCUDA_OK)
        return st;
    st = stage_out(dst, &d, &dtmp);
    if (st != CVCUDA_OK) {
        if (stmp)
            cvcuda_hip_free(s);
        return st;
    }
    linear = interp == CVCUDA_INTERP_LINEAR || interp == CVCUDA_INTERP_CUBIC ||
             interp == CVCUDA_INTERP_AREA || interp == CVCUDA_INTERP_LANCZOS;
    hipLaunchKernelGGL(k_resize_u8, grid_for(dst->width, dst->height), block, 0, 0,
                       (const unsigned char *)s, src->width, src->height, src->row_stride,
                       (unsigned char *)d, dst->width, dst->height, dst->row_stride, src->channels,
                       linear);
    st = hip_ok(hipDeviceSynchronize());
    if (stmp)
        cvcuda_hip_free(s);
    if (st != CVCUDA_OK) {
        if (dtmp)
            cvcuda_hip_free(d);
        return st;
    }
    return unstage_out(dst, d, dtmp);
}

extern "C" int cvcuda_hip_cvtcolor(const CvcudaTensor *src, CvcudaTensor *dst, int code)
{
    void *s = NULL, *d = NULL;
    int stmp = 0, dtmp = 0, st;
    dim3 block(16, 16);
    if (!src || !dst || src->dtype != CVCUDA_DTYPE_U8)
        return CVCUDA_ERR_UNSUPPORTED;
    st = stage_in(src, &s, &stmp);
    if (st != CVCUDA_OK)
        return st;
    st = stage_out(dst, &d, &dtmp);
    if (st != CVCUDA_OK) {
        if (stmp)
            cvcuda_hip_free(s);
        return st;
    }
    hipLaunchKernelGGL(k_cvt_u8, grid_for(src->width, src->height), block, 0, 0,
                       (const unsigned char *)s, (unsigned char *)d, src->width, src->height,
                       src->row_stride, dst->row_stride, src->channels, dst->channels, code);
    st = hip_ok(hipDeviceSynchronize());
    if (stmp)
        cvcuda_hip_free(s);
    if (st != CVCUDA_OK) {
        if (dtmp)
            cvcuda_hip_free(d);
        return st;
    }
    return unstage_out(dst, d, dtmp);
}

extern "C" int cvcuda_hip_customcrop(const CvcudaTensor *src, CvcudaTensor *dst, int x, int y,
                                     int w, int h)
{
    void *s = NULL, *d = NULL;
    int stmp = 0, dtmp = 0, st, n;
    dim3 block(16, 16);
    (void)w;
    (void)h;
    if (!src || !dst)
        return CVCUDA_ERR_INVALID;
    n = dst->channels * cvcuda_elem_size(dst->dtype);
    st = stage_in(src, &s, &stmp);
    if (st != CVCUDA_OK)
        return st;
    st = stage_out(dst, &d, &dtmp);
    if (st != CVCUDA_OK) {
        if (stmp)
            cvcuda_hip_free(s);
        return st;
    }
    hipLaunchKernelGGL(k_crop, grid_for(dst->width, dst->height), block, 0, 0,
                       (const unsigned char *)s, (unsigned char *)d, src->width, src->height,
                       src->row_stride, dst->width, dst->height, dst->row_stride, n, x, y);
    st = hip_ok(hipDeviceSynchronize());
    if (stmp)
        cvcuda_hip_free(s);
    if (st != CVCUDA_OK) {
        if (dtmp)
            cvcuda_hip_free(d);
        return st;
    }
    return unstage_out(dst, d, dtmp);
}

static void pack3(const float *v, int n, float *a, float *b, float *c)
{
    *a = n > 0 && v ? v[0] : 0.f;
    *b = n > 1 && v ? v[1] : *a;
    *c = n > 2 && v ? v[2] : *a;
}

extern "C" int cvcuda_hip_normalize(const CvcudaTensor *src, CvcudaTensor *dst, const float *base,
                                    int nbase, const float *scale, int nscale, int flags,
                                    float globalscale, float globalshift, float epsilon)
{
    void *s = NULL, *d = NULL;
    int stmp = 0, dtmp = 0, st;
    float b0, b1, b2, s0, s1, s2;
    dim3 block(16, 16);
    if (!src || !dst)
        return CVCUDA_ERR_INVALID;
    pack3(base, nbase, &b0, &b1, &b2);
    pack3(scale, nscale, &s0, &s1, &s2);
    st = stage_in(src, &s, &stmp);
    if (st != CVCUDA_OK)
        return st;
    st = stage_out(dst, &d, &dtmp);
    if (st != CVCUDA_OK) {
        if (stmp)
            cvcuda_hip_free(s);
        return st;
    }
    if (src->dtype == CVCUDA_DTYPE_F32)
        hipLaunchKernelGGL(k_norm_f32, grid_for(src->width, src->height), block, 0, 0,
                           (const float *)s, (float *)d, src->width, src->height, src->channels,
                           src->row_stride, dst->row_stride, b0, b1, b2, s0, s1, s2, nbase, nscale,
                           flags, globalscale, globalshift, epsilon);
    else
        hipLaunchKernelGGL(k_norm_u8, grid_for(src->width, src->height), block, 0, 0,
                           (const unsigned char *)s, (unsigned char *)d, src->width, src->height,
                           src->channels, src->row_stride, dst->row_stride, b0, b1, b2, s0, s1, s2,
                           nbase, nscale, flags, globalscale, globalshift, epsilon);
    st = hip_ok(hipDeviceSynchronize());
    if (stmp)
        cvcuda_hip_free(s);
    if (st != CVCUDA_OK) {
        if (dtmp)
            cvcuda_hip_free(d);
        return st;
    }
    return unstage_out(dst, d, dtmp);
}

extern "C" int cvcuda_hip_convertto(const CvcudaTensor *src, CvcudaTensor *dst, float scale,
                                    float offset)
{
    void *s = NULL, *d = NULL;
    int stmp = 0, dtmp = 0, st;
    dim3 block(16, 16);
    st = stage_in(src, &s, &stmp);
    if (st != CVCUDA_OK)
        return st;
    st = stage_out(dst, &d, &dtmp);
    if (st != CVCUDA_OK) {
        if (stmp)
            cvcuda_hip_free(s);
        return st;
    }
    hipLaunchKernelGGL(k_convert, grid_for(src->width, src->height), block, 0, 0,
                       (const unsigned char *)s, (unsigned char *)d, src->width, src->height,
                       src->channels, src->dtype, dst->dtype, src->row_stride, dst->row_stride,
                       scale, offset);
    st = hip_ok(hipDeviceSynchronize());
    if (stmp)
        cvcuda_hip_free(s);
    if (st != CVCUDA_OK) {
        if (dtmp)
            cvcuda_hip_free(d);
        return st;
    }
    return unstage_out(dst, d, dtmp);
}

extern "C" int cvcuda_hip_gaussian(const CvcudaTensor *src, CvcudaTensor *dst, int ksize,
                                   float sigma)
{
    void *s = NULL, *d = NULL;
    int stmp = 0, dtmp = 0, st, r;
    dim3 block(16, 16);
    if (!src || !dst || src->dtype != CVCUDA_DTYPE_U8)
        return CVCUDA_ERR_UNSUPPORTED;
    if (ksize < 1)
        ksize = 3;
    if ((ksize & 1) == 0)
        ksize++;
    r = ksize / 2;
    if (sigma <= 0.f)
        sigma = 0.3f * ((float)(ksize - 1) * 0.5f - 1.f) + 0.8f;
    st = stage_in(src, &s, &stmp);
    if (st != CVCUDA_OK)
        return st;
    st = stage_out(dst, &d, &dtmp);
    if (st != CVCUDA_OK) {
        if (stmp)
            cvcuda_hip_free(s);
        return st;
    }
    hipLaunchKernelGGL(k_gauss_u8, grid_for(src->width, src->height), block, 0, 0,
                       (const unsigned char *)s, (unsigned char *)d, src->width, src->height,
                       src->channels, src->row_stride, dst->row_stride, r, sigma);
    st = hip_ok(hipDeviceSynchronize());
    if (stmp)
        cvcuda_hip_free(s);
    if (st != CVCUDA_OK) {
        if (dtmp)
            cvcuda_hip_free(d);
        return st;
    }
    return unstage_out(dst, d, dtmp);
}

extern "C" int cvcuda_hip_composite(const CvcudaTensor *fg, const CvcudaTensor *bg,
                                    const CvcudaTensor *mask, CvcudaTensor *dst)
{
    void *f = NULL, *b = NULL, *m = NULL, *d = NULL;
    int ft = 0, bt = 0, mt = 0, dt = 0, st;
    dim3 block(16, 16);
    st = stage_in(fg, &f, &ft);
    if (st != CVCUDA_OK)
        return st;
    st = stage_in(bg, &b, &bt);
    if (st != CVCUDA_OK)
        goto fail;
    st = stage_in(mask, &m, &mt);
    if (st != CVCUDA_OK)
        goto fail;
    st = stage_out(dst, &d, &dt);
    if (st != CVCUDA_OK)
        goto fail;
    hipLaunchKernelGGL(k_composite_u8, grid_for(fg->width, fg->height), block, 0, 0,
                       (const unsigned char *)f, (const unsigned char *)b, (const unsigned char *)m,
                       (unsigned char *)d, fg->width, fg->height, fg->channels, fg->row_stride,
                       bg->row_stride, mask->row_stride, dst->row_stride);
    st = hip_ok(hipDeviceSynchronize());
    if (st == CVCUDA_OK)
        st = unstage_out(dst, d, dt);
    else if (dt)
        cvcuda_hip_free(d);
    d = NULL;
    dt = 0;
fail:
    if (ft)
        cvcuda_hip_free(f);
    if (bt)
        cvcuda_hip_free(b);
    if (mt)
        cvcuda_hip_free(m);
    if (dt)
        cvcuda_hip_free(d);
    return st;
}

extern "C" int cvcuda_hip_warp_affine(const CvcudaTensor *src, CvcudaTensor *dst,
                                      const float *inv23, int interp)
{
    void *s = NULL, *d = NULL;
    int stmp = 0, dtmp = 0, st, linear;
    dim3 block(16, 16);
    if (!src || !dst || !inv23 || src->dtype != CVCUDA_DTYPE_U8)
        return CVCUDA_ERR_UNSUPPORTED;
    st = stage_in(src, &s, &stmp);
    if (st != CVCUDA_OK)
        return st;
    st = stage_out(dst, &d, &dtmp);
    if (st != CVCUDA_OK) {
        if (stmp)
            cvcuda_hip_free(s);
        return st;
    }
    linear = interp == CVCUDA_INTERP_LINEAR || interp == CVCUDA_INTERP_CUBIC;
    hipLaunchKernelGGL(k_warp_u8, grid_for(dst->width, dst->height), block, 0, 0,
                       (const unsigned char *)s, (unsigned char *)d, src->width, src->height,
                       src->row_stride, dst->width, dst->height, dst->row_stride, src->channels,
                       inv23[0], inv23[1], inv23[2], inv23[3], inv23[4], inv23[5], linear);
    st = hip_ok(hipDeviceSynchronize());
    if (stmp)
        cvcuda_hip_free(s);
    if (st != CVCUDA_OK) {
        if (dtmp)
            cvcuda_hip_free(d);
        return st;
    }
    return unstage_out(dst, d, dtmp);
}

struct Staged {
    void *s;
    void *d;
    int stmp;
    int dtmp;
};

static int stage_pair(const CvcudaTensor *src, CvcudaTensor *dst, Staged *g)
{
    int st;
    g->s = g->d = NULL;
    g->stmp = g->dtmp = 0;
    st = stage_in(src, &g->s, &g->stmp);
    if (st != CVCUDA_OK)
        return st;
    st = stage_out(dst, &g->d, &g->dtmp);
    if (st != CVCUDA_OK) {
        if (g->stmp)
            cvcuda_hip_free(g->s);
        g->s = NULL;
        g->stmp = 0;
        return st;
    }
    return CVCUDA_OK;
}

static int finish_pair(CvcudaTensor *dst, Staged *g, int st)
{
    if (g->stmp)
        cvcuda_hip_free(g->s);
    g->s = NULL;
    g->stmp = 0;
    if (st != CVCUDA_OK) {
        if (g->dtmp)
            cvcuda_hip_free(g->d);
        g->d = NULL;
        return st;
    }
    return unstage_out(dst, g->d, g->dtmp);
}

__device__ static void copy_ch(const unsigned char *s, unsigned char *d, int ch)
{
    int c;
    for (c = 0; c < ch; c++)
        d[c] = s[c];
}

__global__ void k_flip_u8(const unsigned char *src, unsigned char *dst, int w, int h, int ss,
                          int ds, int ch, int code)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int sx, sy;
    if (x >= w || y >= h)
        return;
    if (code == 0) {
        sx = x;
        sy = h - 1 - y;
    }
    else if (code > 0) {
        sx = w - 1 - x;
        sy = y;
    }
    else {
        sx = w - 1 - x;
        sy = h - 1 - y;
    }
    copy_ch(at(src, sy, sx, ss, ch), atw(dst, y, x, ds, ch), ch);
}

__global__ void k_rot90_u8(const unsigned char *src, unsigned char *dst, int sw, int sh, int ss,
                           int dw, int dh, int ds, int ch, int k)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int sx, sy;
    if (x >= dw || y >= dh)
        return;
    if (k == 1) {
        sy = x;
        sx = sw - 1 - y;
    }
    else if (k == 2) {
        sy = sh - 1 - y;
        sx = sw - 1 - x;
    }
    else {
        sy = sh - 1 - x;
        sx = y;
    }
    copy_ch(at(src, sy, sx, ss, ch), atw(dst, y, x, ds, ch), ch);
}

__global__ void k_thresh_u8(const unsigned char *src, unsigned char *dst, int w, int h, int ss,
                            int ds, int ch, int thresh, int maxval)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int c;
    if (x >= w || y >= h)
        return;
    {
        const unsigned char *s = at(src, y, x, ss, ch);
        unsigned char *d = atw(dst, y, x, ds, ch);
        for (c = 0; c < ch; c++)
            d[c] = s[c] > thresh ? (unsigned char)maxval : 0;
    }
}

__global__ void k_morph_u8(const unsigned char *src, unsigned char *dst, int w, int h, int ss,
                           int ds, int ch, int dilate)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int c, dx, dy;
    if (x >= w || y >= h)
        return;
    for (c = 0; c < ch; c++) {
        int acc = dilate ? 0 : 255;
        for (dy = -1; dy <= 1; dy++) {
            int sy = dclampi(y + dy, 0, h - 1);
            for (dx = -1; dx <= 1; dx++) {
                int sx = dclampi(x + dx, 0, w - 1);
                int v = at(src, sy, sx, ss, ch)[c];
                if (dilate) {
                    if (v > acc)
                        acc = v;
                }
                else if (v < acc) {
                    acc = v;
                }
            }
        }
        atw(dst, y, x, ds, ch)[c] = (unsigned char)acc;
    }
}

__global__ void k_pad_u8(const unsigned char *src, unsigned char *dst, int sw, int sh, int ss,
                         int dw, int dh, int ds, int ch, int top, int left, int value)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int sx, sy, c;
    if (x >= dw || y >= dh)
        return;
    sy = y - top;
    sx = x - left;
    if (sy < 0 || sx < 0 || sy >= sh || sx >= sw) {
        unsigned char *d = atw(dst, y, x, ds, ch);
        for (c = 0; c < ch; c++)
            d[c] = (unsigned char)value;
    }
    else {
        copy_ch(at(src, sy, sx, ss, ch), atw(dst, y, x, ds, ch), ch);
    }
}

static int hip_geom_ok(const CvcudaTensor *src, CvcudaTensor *dst, int morph)
{
    if (!src || !dst || !src->data || !dst->data || src->height <= 0 || src->width <= 0 ||
        dst->height <= 0 || dst->width <= 0)
        return CVCUDA_ERR_INVALID;
    if (src->dtype != CVCUDA_DTYPE_U8)
        return CVCUDA_ERR_UNSUPPORTED;
    if (morph) {
        if (src->channels != 1 && src->channels != 3)
            return CVCUDA_ERR_UNSUPPORTED;
    }
    else if (src->channels < 1 || src->channels > 4) {
        return CVCUDA_ERR_UNSUPPORTED;
    }
    return CVCUDA_OK;
}

extern "C" int cvcuda_hip_flip(const CvcudaTensor *src, CvcudaTensor *dst, int flip_code)
{
    Staged g;
    int st;
    dim3 block(16, 16);
    st = hip_geom_ok(src, dst, 0);
    if (st != CVCUDA_OK)
        return st;
    st = stage_pair(src, dst, &g);
    if (st != CVCUDA_OK)
        return st;
    hipLaunchKernelGGL(k_flip_u8, grid_for(dst->width, dst->height), block, 0, 0,
                       (const unsigned char *)g.s, (unsigned char *)g.d, src->width, src->height,
                       src->row_stride, dst->row_stride, src->channels, flip_code);
    return finish_pair(dst, &g, hip_ok(hipDeviceSynchronize()));
}

extern "C" int cvcuda_hip_rotate90(const CvcudaTensor *src, CvcudaTensor *dst, int k)
{
    Staged g;
    int st;
    dim3 block(16, 16);
    if (k != 1 && k != 2 && k != 3)
        return CVCUDA_ERR_INVALID;
    st = hip_geom_ok(src, dst, 0);
    if (st != CVCUDA_OK)
        return st;
    st = stage_pair(src, dst, &g);
    if (st != CVCUDA_OK)
        return st;
    hipLaunchKernelGGL(k_rot90_u8, grid_for(dst->width, dst->height), block, 0, 0,
                       (const unsigned char *)g.s, (unsigned char *)g.d, src->width, src->height,
                       src->row_stride, dst->width, dst->height, dst->row_stride, src->channels, k);
    return finish_pair(dst, &g, hip_ok(hipDeviceSynchronize()));
}

extern "C" int cvcuda_hip_threshold(const CvcudaTensor *src, CvcudaTensor *dst, int thresh,
                                    int maxval)
{
    Staged g;
    int st;
    dim3 block(16, 16);
    if (maxval < 0 || maxval > 255)
        return CVCUDA_ERR_INVALID;
    st = hip_geom_ok(src, dst, 0);
    if (st != CVCUDA_OK)
        return st;
    st = stage_pair(src, dst, &g);
    if (st != CVCUDA_OK)
        return st;
    hipLaunchKernelGGL(k_thresh_u8, grid_for(dst->width, dst->height), block, 0, 0,
                       (const unsigned char *)g.s, (unsigned char *)g.d, src->width, src->height,
                       src->row_stride, dst->row_stride, src->channels, thresh, maxval);
    return finish_pair(dst, &g, hip_ok(hipDeviceSynchronize()));
}

static int hip_morph(const CvcudaTensor *src, CvcudaTensor *dst, int dilate)
{
    Staged g;
    int st;
    dim3 block(16, 16);
    st = hip_geom_ok(src, dst, 1);
    if (st != CVCUDA_OK)
        return st;
    st = stage_pair(src, dst, &g);
    if (st != CVCUDA_OK)
        return st;
    hipLaunchKernelGGL(k_morph_u8, grid_for(dst->width, dst->height), block, 0, 0,
                       (const unsigned char *)g.s, (unsigned char *)g.d, src->width, src->height,
                       src->row_stride, dst->row_stride, src->channels, dilate);
    return finish_pair(dst, &g, hip_ok(hipDeviceSynchronize()));
}

extern "C" int cvcuda_hip_erode(const CvcudaTensor *src, CvcudaTensor *dst)
{
    return hip_morph(src, dst, 0);
}

extern "C" int cvcuda_hip_dilate(const CvcudaTensor *src, CvcudaTensor *dst)
{
    return hip_morph(src, dst, 1);
}

extern "C" int cvcuda_hip_pad(const CvcudaTensor *src, CvcudaTensor *dst, int top, int left,
                              int value)
{
    Staged g;
    int st;
    dim3 block(16, 16);
    if (top < 0 || left < 0 || value < 0 || value > 255)
        return CVCUDA_ERR_INVALID;
    st = hip_geom_ok(src, dst, 0);
    if (st != CVCUDA_OK)
        return st;
    st = stage_pair(src, dst, &g);
    if (st != CVCUDA_OK)
        return st;
    hipLaunchKernelGGL(k_pad_u8, grid_for(dst->width, dst->height), block, 0, 0,
                       (const unsigned char *)g.s, (unsigned char *)g.d, src->width, src->height,
                       src->row_stride, dst->width, dst->height, dst->row_stride, src->channels,
                       top, left, value);
    return finish_pair(dst, &g, hip_ok(hipDeviceSynchronize()));
}
