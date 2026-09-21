/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * CPU operators + HIP dispatch for the CV-CUDA job surface. HIP kernels live
 * in cvcuda_hip.cu; this file never includes NVIDIA CUDA CV-CUDA.
 */
#include "cvcuda.h"
#include "cvcuda_hip.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int g_backend = CVCUDA_BACKEND_AUTO;

int cvcuda_elem_size(int dtype)
{
    if (dtype == CVCUDA_DTYPE_F32)
        return 4;
    if (dtype == CVCUDA_DTYPE_U8)
        return 1;
    return 0;
}

static int use_hip(void)
{
    if (g_backend == CVCUDA_BACKEND_CPU)
        return 0;
    return cvcuda_hip_available() ? 1 : 0;
}

int cvcuda_set_backend(int backend)
{
    if (backend != CVCUDA_BACKEND_AUTO && backend != CVCUDA_BACKEND_CPU &&
        backend != CVCUDA_BACKEND_HIP)
        return CVCUDA_ERR_INVALID;
    if (backend == CVCUDA_BACKEND_HIP && !cvcuda_hip_available())
        return CVCUDA_ERR_DEVICE;
    g_backend = backend;
    return CVCUDA_OK;
}

int cvcuda_backend_id(void)
{
    if (g_backend == CVCUDA_BACKEND_HIP)
        return CVCUDA_BACKEND_HIP;
    if (g_backend == CVCUDA_BACKEND_CPU)
        return CVCUDA_BACKEND_CPU;
    return cvcuda_hip_available() ? CVCUDA_BACKEND_HIP : CVCUDA_BACKEND_CPU;
}

const char *cvcuda_backend(void)
{
    return cvcuda_backend_id() == CVCUDA_BACKEND_HIP ? "hip" : "cpu";
}

void cvcuda_tensor_reset(CvcudaTensor *t)
{
    if (!t)
        return;
    if (t->own && t->data) {
        if (t->device == CVCUDA_DEVICE_HIP)
            cvcuda_hip_free(t->data);
        else
            free(t->data);
    }
    memset(t, 0, sizeof *t);
}

void cvcuda_tensor_free(CvcudaTensor *t)
{
    cvcuda_tensor_reset(t);
}

static void fill_meta(CvcudaTensor *t, int h, int w, int c, int dtype, int device)
{
    int es = cvcuda_elem_size(dtype);
    t->ndim = 3;
    t->shape[0] = h;
    t->shape[1] = w;
    t->shape[2] = c;
    t->shape[3] = 0;
    t->dtype = dtype;
    t->layout = CVCUDA_LAYOUT_HWC;
    t->height = h;
    t->width = w;
    t->channels = c;
    t->batch = 1;
    t->row_stride = w * c * es;
    t->device = device;
    t->nbytes = (size_t)h * (size_t)t->row_stride;
}

int cvcuda_tensor_alloc(CvcudaTensor *t, int height, int width, int channels, int dtype, int device)
{
    int es;
    if (!t || height <= 0 || width <= 0 || channels <= 0)
        return CVCUDA_ERR_INVALID;
    es = cvcuda_elem_size(dtype);
    if (!es)
        return CVCUDA_ERR_INVALID;
    if (device == CVCUDA_DEVICE_HIP && !cvcuda_hip_available())
        return CVCUDA_ERR_DEVICE;
    memset(t, 0, sizeof *t);
    fill_meta(t, height, width, channels, dtype, device);
    if (device == CVCUDA_DEVICE_HIP) {
        if (cvcuda_hip_alloc(&t->data, t->nbytes) != CVCUDA_OK)
            return CVCUDA_ERR_NOMEM;
    }
    else {
        t->data = calloc(1, t->nbytes);
        if (!t->data)
            return CVCUDA_ERR_NOMEM;
    }
    t->own = 1;
    return CVCUDA_OK;
}

static int memcpy_kind(int src_dev, int dst_dev)
{
    if (src_dev == CVCUDA_DEVICE_HIP && dst_dev == CVCUDA_DEVICE_HIP)
        return CVCUDA_MEMCPY_D2D;
    if (src_dev == CVCUDA_DEVICE_HIP)
        return CVCUDA_MEMCPY_D2H;
    if (dst_dev == CVCUDA_DEVICE_HIP)
        return CVCUDA_MEMCPY_H2D;
    return CVCUDA_MEMCPY_H2H;
}

int cvcuda_tensor_copy(const CvcudaTensor *src, CvcudaTensor *dst)
{
    int kind;
    if (!src || !dst || !src->data || !dst->data)
        return CVCUDA_ERR_INVALID;
    if (src->nbytes != dst->nbytes || src->dtype != dst->dtype || src->height != dst->height ||
        src->width != dst->width || src->channels != dst->channels)
        return CVCUDA_ERR_INVALID;
    kind = memcpy_kind(src->device, dst->device);
    if (kind == CVCUDA_MEMCPY_H2H) {
        memcpy(dst->data, src->data, src->nbytes);
        return CVCUDA_OK;
    }
    return cvcuda_hip_memcpy(dst->data, src->data, src->nbytes, kind);
}

int cvcuda_tensor_to_device(const CvcudaTensor *src, CvcudaTensor *dst)
{
    int st;
    if (!src || !dst || !src->data)
        return CVCUDA_ERR_INVALID;
    if (src->device == CVCUDA_DEVICE_HIP) {
        if (dst == src)
            return CVCUDA_OK;
        st = cvcuda_tensor_alloc(dst, src->height, src->width, src->channels, src->dtype,
                                 CVCUDA_DEVICE_HIP);
        if (st != CVCUDA_OK)
            return st;
        return cvcuda_tensor_copy(src, dst);
    }
    st = cvcuda_tensor_alloc(dst, src->height, src->width, src->channels, src->dtype,
                             CVCUDA_DEVICE_HIP);
    if (st != CVCUDA_OK)
        return st;
    return cvcuda_tensor_copy(src, dst);
}

int cvcuda_tensor_to_host(const CvcudaTensor *src, CvcudaTensor *dst)
{
    int st;
    if (!src || !dst || !src->data)
        return CVCUDA_ERR_INVALID;
    if (src->device == CVCUDA_DEVICE_HOST) {
        if (dst == src)
            return CVCUDA_OK;
        st = cvcuda_tensor_alloc(dst, src->height, src->width, src->channels, src->dtype,
                                 CVCUDA_DEVICE_HOST);
        if (st != CVCUDA_OK)
            return st;
        return cvcuda_tensor_copy(src, dst);
    }
    st = cvcuda_tensor_alloc(dst, src->height, src->width, src->channels, src->dtype,
                             CVCUDA_DEVICE_HOST);
    if (st != CVCUDA_OK)
        return st;
    return cvcuda_tensor_copy(src, dst);
}

static int ensure_dst(CvcudaTensor *dst, int h, int w, int c, int dtype, int device)
{
    if (!dst)
        return CVCUDA_ERR_INVALID;
    if (dst->data) {
        if (dst->height != h || dst->width != w || dst->channels != c || dst->dtype != dtype)
            return CVCUDA_ERR_INVALID;
        return CVCUDA_OK;
    }
    return cvcuda_tensor_alloc(dst, h, w, c, dtype, device);
}

static uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

static int clampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static uint8_t *u8at(const CvcudaTensor *t, int y, int x)
{
    return (uint8_t *)t->data + (size_t)y * (size_t)t->row_stride +
           (size_t)x * (size_t)t->channels * (size_t)cvcuda_elem_size(t->dtype);
}

static const uint8_t *u8atc(const CvcudaTensor *t, int y, int x)
{
    return u8at((CvcudaTensor *)t, y, x);
}

static float *f32at(const CvcudaTensor *t, int y, int x)
{
    return (float *)((uint8_t *)t->data + (size_t)y * (size_t)t->row_stride) +
           (size_t)x * (size_t)t->channels;
}

static const float *f32atc(const CvcudaTensor *t, int y, int x)
{
    return f32at((CvcudaTensor *)t, y, x);
}

static void sample_u8(const CvcudaTensor *src, float fx, float fy, int interp, uint8_t *out)
{
    int ch = src->channels, c, x0, y0, x1, y1;
    float tx, ty;
    const uint8_t *s00, *s10, *s01, *s11;

    if (interp == CVCUDA_INTERP_NEAREST) {
        int x = clampi((int)floorf(fx + 0.5f), 0, src->width - 1);
        int y = clampi((int)floorf(fy + 0.5f), 0, src->height - 1);
        memcpy(out, u8atc(src, y, x), (size_t)ch);
        return;
    }
    x0 = (int)floorf(fx);
    y0 = (int)floorf(fy);
    tx = fx - (float)x0;
    ty = fy - (float)y0;
    x1 = x0 + 1;
    y1 = y0 + 1;
    x0 = clampi(x0, 0, src->width - 1);
    x1 = clampi(x1, 0, src->width - 1);
    y0 = clampi(y0, 0, src->height - 1);
    y1 = clampi(y1, 0, src->height - 1);
    s00 = u8atc(src, y0, x0);
    s10 = u8atc(src, y0, x1);
    s01 = u8atc(src, y1, x0);
    s11 = u8atc(src, y1, x1);
    for (c = 0; c < ch; c++) {
        float v = (1.f - tx) * (1.f - ty) * s00[c] + tx * (1.f - ty) * s10[c] +
                  (1.f - tx) * ty * s01[c] + tx * ty * s11[c];
        out[c] = clampu8((int)(v + 0.5f));
    }
}

static void map_src(int x, int y, int sw, int sh, int dw, int dh, int interp, float *fx, float *fy)
{
    if (interp == CVCUDA_INTERP_NEAREST) {
        *fx = (float)(x * sw) / (float)(dw > 0 ? dw : 1);
        *fy = (float)(y * sh) / (float)(dh > 0 ? dh : 1);
        return;
    }
    *fx = ((float)x + 0.5f) * (float)sw / (float)(dw > 0 ? dw : 1) - 0.5f;
    *fy = ((float)y + 0.5f) * (float)sh / (float)(dh > 0 ? dh : 1) - 0.5f;
}

static int cpu_resize(const CvcudaTensor *src, CvcudaTensor *dst, int interp)
{
    int x, y;
    uint8_t tmp[8];
    if (src->dtype != CVCUDA_DTYPE_U8 || src->device != CVCUDA_DEVICE_HOST ||
        dst->device != CVCUDA_DEVICE_HOST)
        return CVCUDA_ERR_UNSUPPORTED;
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            float fx, fy;
            map_src(x, y, src->width, src->height, dst->width, dst->height, interp, &fx, &fy);
            sample_u8(src, fx, fy, interp, tmp);
            memcpy(u8at(dst, y, x), tmp, (size_t)dst->channels);
        }
    }
    return CVCUDA_OK;
}

static int gray_of(const uint8_t *p, int bgr)
{
    float r = bgr ? p[2] : p[0];
    float g = p[1];
    float b = bgr ? p[0] : p[2];
    return clampu8((int)(0.299f * r + 0.587f * g + 0.114f * b + 0.5f));
}

static int out_ch(int code, int in_c)
{
    switch (code) {
        case CVCUDA_RGB2GRAY:
        case CVCUDA_BGR2GRAY:
        case CVCUDA_RGBA2GRAY:
        case CVCUDA_BGRA2GRAY:
            return 1;
        case CVCUDA_GRAY2RGB:
            return 3;
        case CVCUDA_RGB2RGBA:
            return 4;
        case CVCUDA_RGBA2RGB:
            return 3;
        case CVCUDA_RGB2BGR:
            return in_c >= 3 ? 3 : -1;
        default:
            return -1;
    }
}

static int cpu_cvtcolor(const CvcudaTensor *src, CvcudaTensor *dst, int code)
{
    int x, y;
    if (src->dtype != CVCUDA_DTYPE_U8 || src->device != CVCUDA_DEVICE_HOST ||
        dst->device != CVCUDA_DEVICE_HOST)
        return CVCUDA_ERR_UNSUPPORTED;
    for (y = 0; y < src->height; y++) {
        for (x = 0; x < src->width; x++) {
            const uint8_t *s = u8atc(src, y, x);
            uint8_t *d = u8at(dst, y, x);
            switch (code) {
                case CVCUDA_RGB2GRAY:
                    d[0] = (uint8_t)gray_of(s, 0);
                    break;
                case CVCUDA_BGR2GRAY:
                    d[0] = (uint8_t)gray_of(s, 1);
                    break;
                case CVCUDA_RGBA2GRAY:
                case CVCUDA_BGRA2GRAY:
                    d[0] = (uint8_t)gray_of(s, code == CVCUDA_BGRA2GRAY);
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
                    return CVCUDA_ERR_UNSUPPORTED;
            }
        }
    }
    return CVCUDA_OK;
}

static int cpu_crop(const CvcudaTensor *src, CvcudaTensor *dst, int ox, int oy)
{
    int x, y, es, n;
    if (src->device != CVCUDA_DEVICE_HOST || dst->device != CVCUDA_DEVICE_HOST)
        return CVCUDA_ERR_UNSUPPORTED;
    es = cvcuda_elem_size(src->dtype);
    n = dst->channels * es;
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            int sx = ox + x, sy = oy + y;
            if (sx < 0 || sy < 0 || sx >= src->width || sy >= src->height)
                memset(u8at(dst, y, x), 0, (size_t)n);
            else
                memcpy(u8at(dst, y, x), u8atc(src, sy, sx), (size_t)n);
        }
    }
    return CVCUDA_OK;
}

static float chan_param(const float *v, int n, int c)
{
    if (!v || n <= 0)
        return c == 0 ? 0.f : chan_param(v, n, 0);
    return v[c % n];
}

static int cpu_normalize(const CvcudaTensor *src, CvcudaTensor *dst, const float *base, int nbase,
                         const float *scale, int nscale, int flags, float globalscale,
                         float globalshift, float epsilon)
{
    int x, y, c;
    if (src->device != CVCUDA_DEVICE_HOST || dst->device != CVCUDA_DEVICE_HOST)
        return CVCUDA_ERR_UNSUPPORTED;
    for (y = 0; y < src->height; y++) {
        for (x = 0; x < src->width; x++) {
            for (c = 0; c < src->channels; c++) {
                float v, b, s, o;
                if (src->dtype == CVCUDA_DTYPE_F32)
                    v = f32atc(src, y, x)[c];
                else
                    v = (float)u8atc(src, y, x)[c];
                b = chan_param(base, nbase, c);
                s = chan_param(scale, nscale, c);
                if (flags & CVCUDA_NORMALIZE_SCALE_IS_STDDEV)
                    s = 1.f / (s + epsilon);
                o = (v - b) * s * globalscale + globalshift;
                if (dst->dtype == CVCUDA_DTYPE_F32)
                    f32at(dst, y, x)[c] = o;
                else
                    u8at(dst, y, x)[c] = clampu8((int)(o + (o >= 0.f ? 0.5f : -0.5f)));
            }
        }
    }
    return CVCUDA_OK;
}

static int cpu_convertto(const CvcudaTensor *src, CvcudaTensor *dst, float scale, float offset)
{
    int x, y, c;
    if (src->device != CVCUDA_DEVICE_HOST || dst->device != CVCUDA_DEVICE_HOST)
        return CVCUDA_ERR_UNSUPPORTED;
    for (y = 0; y < src->height; y++) {
        for (x = 0; x < src->width; x++) {
            for (c = 0; c < src->channels; c++) {
                float v = src->dtype == CVCUDA_DTYPE_F32 ? f32atc(src, y, x)[c]
                                                         : (float)u8atc(src, y, x)[c];
                v = v * scale + offset;
                if (dst->dtype == CVCUDA_DTYPE_F32)
                    f32at(dst, y, x)[c] = v;
                else
                    u8at(dst, y, x)[c] = clampu8((int)(v + 0.5f));
            }
        }
    }
    return CVCUDA_OK;
}

static int cpu_gaussian(const CvcudaTensor *src, CvcudaTensor *dst, int ksize, float sigma)
{
    int r, i, x, y, c, k;
    float *kern, sum = 0.f;
    CvcudaTensor tmp;
    if (src->dtype != CVCUDA_DTYPE_U8 || src->device != CVCUDA_DEVICE_HOST)
        return CVCUDA_ERR_UNSUPPORTED;
    if (ksize < 1)
        ksize = 3;
    if ((ksize & 1) == 0)
        ksize++;
    r = ksize / 2;
    if (sigma <= 0.f)
        sigma = 0.3f * ((float)(ksize - 1) * 0.5f - 1.f) + 0.8f;
    kern = (float *)malloc((size_t)ksize * sizeof(float));
    if (!kern)
        return CVCUDA_ERR_NOMEM;
    for (i = 0; i < ksize; i++) {
        float d = (float)(i - r);
        kern[i] = expf(-(d * d) / (2.f * sigma * sigma));
        sum += kern[i];
    }
    for (i = 0; i < ksize; i++)
        kern[i] /= sum;
    if (cvcuda_tensor_alloc(&tmp, src->height, src->width, src->channels, src->dtype,
                            CVCUDA_DEVICE_HOST) != CVCUDA_OK) {
        free(kern);
        return CVCUDA_ERR_NOMEM;
    }
    for (y = 0; y < src->height; y++) {
        for (x = 0; x < src->width; x++) {
            for (c = 0; c < src->channels; c++) {
                float acc = 0.f;
                for (k = 0; k < ksize; k++) {
                    int sx = clampi(x + k - r, 0, src->width - 1);
                    acc += kern[k] * (float)u8atc(src, y, sx)[c];
                }
                u8at(&tmp, y, x)[c] = clampu8((int)(acc + 0.5f));
            }
        }
    }
    for (y = 0; y < src->height; y++) {
        for (x = 0; x < src->width; x++) {
            for (c = 0; c < src->channels; c++) {
                float acc = 0.f;
                for (k = 0; k < ksize; k++) {
                    int sy = clampi(y + k - r, 0, src->height - 1);
                    acc += kern[k] * (float)u8atc(&tmp, sy, x)[c];
                }
                u8at(dst, y, x)[c] = clampu8((int)(acc + 0.5f));
            }
        }
    }
    cvcuda_tensor_free(&tmp);
    free(kern);
    return CVCUDA_OK;
}

static int cpu_composite(const CvcudaTensor *fg, const CvcudaTensor *bg, const CvcudaTensor *mask,
                         CvcudaTensor *dst)
{
    int x, y, c;
    if (fg->dtype != CVCUDA_DTYPE_U8 || bg->dtype != CVCUDA_DTYPE_U8 ||
        mask->dtype != CVCUDA_DTYPE_U8)
        return CVCUDA_ERR_UNSUPPORTED;
    if (fg->device != CVCUDA_DEVICE_HOST)
        return CVCUDA_ERR_UNSUPPORTED;
    for (y = 0; y < fg->height; y++) {
        for (x = 0; x < fg->width; x++) {
            float a = (float)u8atc(mask, y, x)[0] / 255.f;
            const uint8_t *f = u8atc(fg, y, x);
            const uint8_t *b = u8atc(bg, y, x);
            uint8_t *d = u8at(dst, y, x);
            for (c = 0; c < fg->channels; c++)
                d[c] = clampu8((int)(f[c] * a + b[c] * (1.f - a) + 0.5f));
        }
    }
    return CVCUDA_OK;
}

static int invert_affine(const float *m, float *inv)
{
    float a = m[0], b = m[1], tx = m[2], c = m[3], d = m[4], ty = m[5];
    float det = a * d - b * c;
    if (fabsf(det) < 1e-12f)
        return CVCUDA_ERR_INVALID;
    inv[0] = d / det;
    inv[1] = -b / det;
    inv[3] = -c / det;
    inv[4] = a / det;
    inv[2] = -(inv[0] * tx + inv[1] * ty);
    inv[5] = -(inv[3] * tx + inv[4] * ty);
    return CVCUDA_OK;
}

static int cpu_warp(const CvcudaTensor *src, CvcudaTensor *dst, const float *inv, int interp)
{
    int x, y;
    uint8_t tmp[8];
    if (src->dtype != CVCUDA_DTYPE_U8 || src->device != CVCUDA_DEVICE_HOST)
        return CVCUDA_ERR_UNSUPPORTED;
    for (y = 0; y < dst->height; y++) {
        for (x = 0; x < dst->width; x++) {
            float fx = inv[0] * (float)x + inv[1] * (float)y + inv[2];
            float fy = inv[3] * (float)x + inv[4] * (float)y + inv[5];
            sample_u8(src, fx, fy, interp, tmp);
            memcpy(u8at(dst, y, x), tmp, (size_t)dst->channels);
        }
    }
    return CVCUDA_OK;
}

static int host_view(const CvcudaTensor *src, CvcudaTensor *host)
{
    if (src->device == CVCUDA_DEVICE_HOST) {
        *host = *src;
        host->own = 0;
        return CVCUDA_OK;
    }
    return cvcuda_tensor_to_host(src, host);
}

static void drop_view(CvcudaTensor *host, const CvcudaTensor *src)
{
    if (host->data != src->data)
        cvcuda_tensor_free(host);
}

int cvcuda_resize(const CvcudaTensor *src, CvcudaTensor *dst, int dh, int dw, int interp)
{
    int st, interp_m;
    if (!src || !dst || !src->data || dh <= 0 || dw <= 0)
        return CVCUDA_ERR_INVALID;
    interp_m = interp & 15;
    if (interp_m > CVCUDA_INTERP_LANCZOS)
        return CVCUDA_ERR_INVALID;
    st = ensure_dst(dst, dh, dw, src->channels, src->dtype, src->device);
    if (st != CVCUDA_OK)
        return st;
    if (use_hip())
        return cvcuda_hip_resize(src, dst, interp_m);
    {
        CvcudaTensor sh, dhst;
        memset(&dhst, 0, sizeof dhst);
        st = host_view(src, &sh);
        if (st != CVCUDA_OK)
            return st;
        if (dst->device == CVCUDA_DEVICE_HOST)
            st = cpu_resize(&sh, dst, interp_m);
        else {
            st = cvcuda_tensor_alloc(&dhst, dh, dw, src->channels, src->dtype, CVCUDA_DEVICE_HOST);
            if (st == CVCUDA_OK)
                st = cpu_resize(&sh, &dhst, interp_m);
            if (st == CVCUDA_OK)
                st = cvcuda_tensor_copy(&dhst, dst);
            cvcuda_tensor_free(&dhst);
        }
        drop_view(&sh, src);
        return st;
    }
}

int cvcuda_cvtcolor(const CvcudaTensor *src, CvcudaTensor *dst, int code)
{
    int oc, st;
    if (!src || !dst || !src->data)
        return CVCUDA_ERR_INVALID;
    oc = out_ch(code, src->channels);
    if (oc < 0)
        return CVCUDA_ERR_UNSUPPORTED;
    st = ensure_dst(dst, src->height, src->width, oc, src->dtype, src->device);
    if (st != CVCUDA_OK)
        return st;
    if (use_hip())
        return cvcuda_hip_cvtcolor(src, dst, code);
    {
        CvcudaTensor sh, dhst;
        memset(&dhst, 0, sizeof dhst);
        st = host_view(src, &sh);
        if (st != CVCUDA_OK)
            return st;
        if (dst->device == CVCUDA_DEVICE_HOST)
            st = cpu_cvtcolor(&sh, dst, code);
        else {
            st = cvcuda_tensor_alloc(&dhst, src->height, src->width, oc, src->dtype,
                                     CVCUDA_DEVICE_HOST);
            if (st == CVCUDA_OK)
                st = cpu_cvtcolor(&sh, &dhst, code);
            if (st == CVCUDA_OK)
                st = cvcuda_tensor_copy(&dhst, dst);
            cvcuda_tensor_free(&dhst);
        }
        drop_view(&sh, src);
        return st;
    }
}

int cvcuda_customcrop(const CvcudaTensor *src, CvcudaTensor *dst, int x, int y, int w, int h)
{
    int st;
    if (!src || !dst || !src->data || w <= 0 || h <= 0)
        return CVCUDA_ERR_INVALID;
    st = ensure_dst(dst, h, w, src->channels, src->dtype, src->device);
    if (st != CVCUDA_OK)
        return st;
    if (use_hip())
        return cvcuda_hip_customcrop(src, dst, x, y, w, h);
    {
        CvcudaTensor sh, dhst;
        memset(&dhst, 0, sizeof dhst);
        st = host_view(src, &sh);
        if (st != CVCUDA_OK)
            return st;
        if (dst->device == CVCUDA_DEVICE_HOST)
            st = cpu_crop(&sh, dst, x, y);
        else {
            st = cvcuda_tensor_alloc(&dhst, h, w, src->channels, src->dtype, CVCUDA_DEVICE_HOST);
            if (st == CVCUDA_OK)
                st = cpu_crop(&sh, &dhst, x, y);
            if (st == CVCUDA_OK)
                st = cvcuda_tensor_copy(&dhst, dst);
            cvcuda_tensor_free(&dhst);
        }
        drop_view(&sh, src);
        return st;
    }
}

int cvcuda_normalize(const CvcudaTensor *src, CvcudaTensor *dst, const float *base, int nbase,
                     const float *scale, int nscale, int flags, float globalscale,
                     float globalshift, float epsilon)
{
    int st;
    if (!src || !dst || !src->data)
        return CVCUDA_ERR_INVALID;
    st = ensure_dst(dst, src->height, src->width, src->channels, src->dtype, src->device);
    if (st != CVCUDA_OK)
        return st;
    if (use_hip())
        return cvcuda_hip_normalize(src, dst, base, nbase, scale, nscale, flags, globalscale,
                                    globalshift, epsilon);
    {
        CvcudaTensor sh, dhst;
        memset(&dhst, 0, sizeof dhst);
        st = host_view(src, &sh);
        if (st != CVCUDA_OK)
            return st;
        if (dst->device == CVCUDA_DEVICE_HOST)
            st = cpu_normalize(&sh, dst, base, nbase, scale, nscale, flags, globalscale,
                               globalshift, epsilon);
        else {
            st = cvcuda_tensor_alloc(&dhst, src->height, src->width, src->channels, src->dtype,
                                     CVCUDA_DEVICE_HOST);
            if (st == CVCUDA_OK)
                st = cpu_normalize(&sh, &dhst, base, nbase, scale, nscale, flags, globalscale,
                                   globalshift, epsilon);
            if (st == CVCUDA_OK)
                st = cvcuda_tensor_copy(&dhst, dst);
            cvcuda_tensor_free(&dhst);
        }
        drop_view(&sh, src);
        return st;
    }
}

int cvcuda_convertto(const CvcudaTensor *src, CvcudaTensor *dst, int dtype, float scale,
                     float offset)
{
    int st;
    if (!src || !dst || !src->data || !cvcuda_elem_size(dtype))
        return CVCUDA_ERR_INVALID;
    st = ensure_dst(dst, src->height, src->width, src->channels, dtype, src->device);
    if (st != CVCUDA_OK)
        return st;
    if (use_hip())
        return cvcuda_hip_convertto(src, dst, scale, offset);
    {
        CvcudaTensor sh, dhst;
        memset(&dhst, 0, sizeof dhst);
        st = host_view(src, &sh);
        if (st != CVCUDA_OK)
            return st;
        if (dst->device == CVCUDA_DEVICE_HOST)
            st = cpu_convertto(&sh, dst, scale, offset);
        else {
            st = cvcuda_tensor_alloc(&dhst, src->height, src->width, src->channels, dtype,
                                     CVCUDA_DEVICE_HOST);
            if (st == CVCUDA_OK)
                st = cpu_convertto(&sh, &dhst, scale, offset);
            if (st == CVCUDA_OK)
                st = cvcuda_tensor_copy(&dhst, dst);
            cvcuda_tensor_free(&dhst);
        }
        drop_view(&sh, src);
        return st;
    }
}

int cvcuda_gaussian(const CvcudaTensor *src, CvcudaTensor *dst, int ksize, float sigma)
{
    int st;
    if (!src || !dst || !src->data)
        return CVCUDA_ERR_INVALID;
    st = ensure_dst(dst, src->height, src->width, src->channels, src->dtype, src->device);
    if (st != CVCUDA_OK)
        return st;
    if (use_hip())
        return cvcuda_hip_gaussian(src, dst, ksize, sigma);
    {
        CvcudaTensor sh, dhst;
        memset(&dhst, 0, sizeof dhst);
        st = host_view(src, &sh);
        if (st != CVCUDA_OK)
            return st;
        if (dst->device == CVCUDA_DEVICE_HOST)
            st = cpu_gaussian(&sh, dst, ksize, sigma);
        else {
            st = cvcuda_tensor_alloc(&dhst, src->height, src->width, src->channels, src->dtype,
                                     CVCUDA_DEVICE_HOST);
            if (st == CVCUDA_OK)
                st = cpu_gaussian(&sh, &dhst, ksize, sigma);
            if (st == CVCUDA_OK)
                st = cvcuda_tensor_copy(&dhst, dst);
            cvcuda_tensor_free(&dhst);
        }
        drop_view(&sh, src);
        return st;
    }
}

int cvcuda_composite(const CvcudaTensor *fg, const CvcudaTensor *bg, const CvcudaTensor *mask,
                     CvcudaTensor *dst)
{
    int st;
    if (!fg || !bg || !mask || !dst || !fg->data || !bg->data || !mask->data)
        return CVCUDA_ERR_INVALID;
    if (fg->width != bg->width || fg->height != bg->height || fg->channels != bg->channels ||
        mask->width != fg->width || mask->height != fg->height)
        return CVCUDA_ERR_INVALID;
    st = ensure_dst(dst, fg->height, fg->width, fg->channels, fg->dtype, fg->device);
    if (st != CVCUDA_OK)
        return st;
    if (use_hip())
        return cvcuda_hip_composite(fg, bg, mask, dst);
    {
        CvcudaTensor fgh, bgh, mh, dhst;
        memset(&dhst, 0, sizeof dhst);
        st = host_view(fg, &fgh);
        if (st != CVCUDA_OK)
            return st;
        st = host_view(bg, &bgh);
        if (st != CVCUDA_OK) {
            drop_view(&fgh, fg);
            return st;
        }
        st = host_view(mask, &mh);
        if (st != CVCUDA_OK) {
            drop_view(&fgh, fg);
            drop_view(&bgh, bg);
            return st;
        }
        if (dst->device == CVCUDA_DEVICE_HOST)
            st = cpu_composite(&fgh, &bgh, &mh, dst);
        else {
            st = cvcuda_tensor_alloc(&dhst, fg->height, fg->width, fg->channels, fg->dtype,
                                     CVCUDA_DEVICE_HOST);
            if (st == CVCUDA_OK)
                st = cpu_composite(&fgh, &bgh, &mh, &dhst);
            if (st == CVCUDA_OK)
                st = cvcuda_tensor_copy(&dhst, dst);
            cvcuda_tensor_free(&dhst);
        }
        drop_view(&fgh, fg);
        drop_view(&bgh, bg);
        drop_view(&mh, mask);
        return st;
    }
}

int cvcuda_warp_affine(const CvcudaTensor *src, CvcudaTensor *dst, const float *m23, int flags)
{
    float inv[6];
    int st, interp;
    if (!src || !dst || !src->data || !m23)
        return CVCUDA_ERR_INVALID;
    interp = flags & 15;
    if (flags & CVCUDA_WARP_INVERSE_MAP)
        memcpy(inv, m23, sizeof inv);
    else if (invert_affine(m23, inv) != CVCUDA_OK)
        return CVCUDA_ERR_INVALID;
    st = ensure_dst(dst, src->height, src->width, src->channels, src->dtype, src->device);
    if (st != CVCUDA_OK)
        return st;
    if (use_hip())
        return cvcuda_hip_warp_affine(src, dst, inv, interp);
    {
        CvcudaTensor sh, dhst;
        memset(&dhst, 0, sizeof dhst);
        st = host_view(src, &sh);
        if (st != CVCUDA_OK)
            return st;
        if (dst->device == CVCUDA_DEVICE_HOST)
            st = cpu_warp(&sh, dst, inv, interp);
        else {
            st = cvcuda_tensor_alloc(&dhst, src->height, src->width, src->channels, src->dtype,
                                     CVCUDA_DEVICE_HOST);
            if (st == CVCUDA_OK)
                st = cpu_warp(&sh, &dhst, inv, interp);
            if (st == CVCUDA_OK)
                st = cvcuda_tensor_copy(&dhst, dst);
            cvcuda_tensor_free(&dhst);
        }
        drop_view(&sh, src);
        return st;
    }
}
