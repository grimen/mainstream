// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// MOSSE (Bolme CVPR 2010), NCC, 4³ RGB hist, 9-bin HOG. No NVIDIA tracker blob.
#include "dcf.h"

#include <sys/uio.h>
#include <unistd.h>

#include <cmath>
#include <complex>
#include <cstring>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979323846f;

const NvBufSurfaceParams *first_buf(const NvMOTFrame *frame)
{
    if (!frame || !frame->numBuffers || !frame->bufferList || !frame->bufferList[0])
        return nullptr;
    return frame->bufferList[0];
}

const uint8_t *base_ptr(const NvBufSurfaceParams *p)
{
    if (!p)
        return nullptr;
    if (p->mappedAddr.addr[0])
        return static_cast<const uint8_t *>(p->mappedAddr.addr[0]);
    return static_cast<const uint8_t *>(p->dataPtr);
}

bool clip_bb(const NvBufSurfaceParams *p, const NvMOTRect &bb, int *x0, int *y0, int *x1, int *y1)
{
    if (!p || p->width == 0 || p->height == 0)
        return false;
    int w = (int)p->width, h = (int)p->height;
    *x0 = (int)std::floor(bb.x);
    *y0 = (int)std::floor(bb.y);
    *x1 = (int)std::ceil(bb.x + bb.width);
    *y1 = (int)std::ceil(bb.y + bb.height);
    if (*x0 < 0)
        *x0 = 0;
    if (*y0 < 0)
        *y0 = 0;
    if (*x1 > w)
        *x1 = w;
    if (*y1 > h)
        *y1 = h;
    return *x1 > *x0 && *y1 > *y0;
}

bool span_readable(const void *ptr, size_t bytes)
{
    if (!ptr || bytes == 0)
        return false;
    unsigned char scratch = 0;
    struct iovec local;
    struct iovec remote;
    const auto *base = static_cast<const uint8_t *>(ptr);
    local.iov_base = &scratch;
    local.iov_len = 1;
    remote.iov_base = const_cast<uint8_t *>(base);
    remote.iov_len = 1;
    if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != 1)
        return false;
    remote.iov_base = const_cast<uint8_t *>(base + (bytes - 1));
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == 1;
}

bool sample_rgb(const NvBufSurfaceParams *p, int x, int y, float *r, float *g, float *b)
{
    const uint8_t *base = base_ptr(p);
    if (!base || x < 0 || y < 0 || x >= (int)p->width || y >= (int)p->height)
        return false;
    NvBufSurfaceColorFormat fmt = p->colorFormat;
    uint32_t pitch0 = p->planeParams.pitch[0] ? p->planeParams.pitch[0] : p->pitch;
    if (!pitch0)
        pitch0 = p->width * 4u;
    if (fmt == NVBUF_COLOR_FORMAT_RGBA || fmt == NVBUF_COLOR_FORMAT_RGBx) {
        const uint8_t *px = base + (size_t)y * pitch0 + (size_t)x * 4u;
        *r = px[0];
        *g = px[1];
        *b = px[2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_BGRA || fmt == NVBUF_COLOR_FORMAT_BGRx) {
        const uint8_t *px = base + (size_t)y * pitch0 + (size_t)x * 4u;
        *b = px[0];
        *g = px[1];
        *r = px[2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_RGB) {
        const uint8_t *px = base + (size_t)y * pitch0 + (size_t)x * 3u;
        *r = px[0];
        *g = px[1];
        *b = px[2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_BGR) {
        const uint8_t *px = base + (size_t)y * pitch0 + (size_t)x * 3u;
        *b = px[0];
        *g = px[1];
        *r = px[2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_GRAY8) {
        float yv = base[(size_t)y * pitch0 + (size_t)x];
        *r = *g = *b = yv;
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_NV12 || fmt == NVBUF_COLOR_FORMAT_NV12_ER) {
        const uint8_t *uv = static_cast<const uint8_t *>(p->mappedAddr.addr[1]);
        if (!uv) {
            uint32_t off = p->planeParams.offset[1] ? p->planeParams.offset[1] : pitch0 * p->height;
            uv = base + off;
        }
        uint32_t pitch1 = p->planeParams.pitch[1] ? p->planeParams.pitch[1] : pitch0;
        float Y = base[(size_t)y * pitch0 + (size_t)x];
        const uint8_t *c = uv + (size_t)(y / 2) * pitch1 + (size_t)(x / 2) * 2u;
        float U = (float)c[0] - 128.f, V = (float)c[1] - 128.f;
        *r = Y + 1.402f * V;
        *g = Y - 0.344f * U - 0.714f * V;
        *b = Y + 1.772f * U;
        auto cl = [](float v) { return v < 0.f ? 0.f : (v > 255.f ? 255.f : v); };
        *r = cl(*r);
        *g = cl(*g);
        *b = cl(*b);
        return true;
    }
    return false;
}

}  // namespace

int dcf_surface_host_readable(const NvBufSurfaceParams *surface)
{
    const uint8_t *base = base_ptr(surface);
    if (!surface || !base || surface->width == 0 || surface->height == 0 || surface->width > 16384 ||
        surface->height > 16384)
        return 0;
    uint32_t pitch0 = surface->planeParams.pitch[0] ? surface->planeParams.pitch[0] : surface->pitch;
    if (!pitch0)
        pitch0 = surface->width * 4u;
    if (pitch0 > 65536u)
        return 0;
    unsigned stride = 4u;
    if (surface->colorFormat == NVBUF_COLOR_FORMAT_RGB ||
        surface->colorFormat == NVBUF_COLOR_FORMAT_BGR)
        stride = 3u;
    else if (surface->colorFormat == NVBUF_COLOR_FORMAT_GRAY8 ||
             surface->colorFormat == NVBUF_COLOR_FORMAT_NV12 ||
             surface->colorFormat == NVBUF_COLOR_FORMAT_NV12_ER)
        stride = 1u;
    if (pitch0 < surface->width * stride)
        return 0;
    size_t bytes = static_cast<size_t>(pitch0) * static_cast<size_t>(surface->height);
    if (surface->colorFormat == NVBUF_COLOR_FORMAT_NV12 ||
        surface->colorFormat == NVBUF_COLOR_FORMAT_NV12_ER) {
        uint32_t pitch1 =
            surface->planeParams.pitch[1] ? surface->planeParams.pitch[1] : pitch0;
        bytes += static_cast<size_t>(pitch1) * static_cast<size_t>(surface->height / 2);
    }
    return span_readable(base, bytes) ? 1 : 0;
}

namespace {

void l2norm(float *v, int n)
{
    float s = 0.f;
    for (int i = 0; i < n; i++)
        s += v[i] * v[i];
    s = std::sqrt(s);
    if (s < 1e-12f)
        return;
    for (int i = 0; i < n; i++)
        v[i] /= s;
}

float hann_at(int i, int n)
{
    if (n <= 1)
        return 1.f;
    return 0.5f * (1.f - std::cos(2.f * kPi * (float)i / (float)(n - 1)));
}

void fft_radix2(std::complex<float> *a, int n, int inv)
{
    int j = 0;
    for (int i = 1; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (int len = 2; len <= n; len <<= 1) {
        float ang = (inv ? 2.f : -2.f) * kPi / (float)len;
        std::complex<float> wlen(std::cos(ang), std::sin(ang));
        for (int i = 0; i < n; i += len) {
            std::complex<float> w(1.f, 0.f);
            for (int k = 0; k < len / 2; k++) {
                auto u = a[i + k];
                auto v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
    if (inv) {
        float s = 1.f / (float)n;
        for (int i = 0; i < n; i++)
            a[i] *= s;
    }
}

void fft2(std::complex<float> *a, int n, int inv)
{
    std::vector<std::complex<float>> tmp(n);
    for (int y = 0; y < n; y++)
        fft_radix2(a + y * n, n, inv);
    for (int x = 0; x < n; x++) {
        for (int y = 0; y < n; y++)
            tmp[y] = a[y * n + x];
        fft_radix2(tmp.data(), n, inv);
        for (int y = 0; y < n; y++)
            a[y * n + x] = tmp[y];
    }
}

void windowed_fft(const float *gray, std::complex<float> *F)
{
    const int n = DCF_FEAT;
    for (int y = 0; y < n; y++) {
        float wy = hann_at(y, n);
        for (int x = 0; x < n; x++) {
            float w = wy * hann_at(x, n);
            F[y * n + x] = std::complex<float>(gray[y * n + x] * w, 0.f);
        }
    }
    fft2(F, n, 0);
}

void desired_G(std::complex<float> *G, float sigma)
{
    const int n = DCF_FEAT;
    float c = 0.5f * (float)(n - 1);
    float s = sigma > 0.1f ? sigma : 2.f;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            float dx = (float)x - c, dy = (float)y - c;
            G[y * n + x] = std::complex<float>(std::exp(-(dx * dx + dy * dy) / (2.f * s * s)), 0.f);
        }
    }
    fft2(G, n, 0);
}

void mosse_accum(const DcfAppearance &a, float sigma, float *A_re, float *A_im, float *B, float mix,
                 int accum)
{
    const int n = DCF_FEAT;
    std::vector<std::complex<float>> F(n * n), G(n * n);
    windowed_fft(a.gray, F.data());
    desired_G(G.data(), sigma);
    for (int i = 0; i < n * n; i++) {
        auto num = G[i] * std::conj(F[i]);
        float den = std::norm(F[i]);
        if (accum) {
            A_re[i] = mix * num.real() + (1.f - mix) * A_re[i];
            A_im[i] = mix * num.imag() + (1.f - mix) * A_im[i];
            B[i] = mix * den + (1.f - mix) * B[i];
        }
        else {
            A_re[i] = num.real();
            A_im[i] = num.imag();
            B[i] = den;
        }
    }
}

}  // namespace

void dcf_appearance_clear(DcfAppearance *a)
{
    if (!a)
        return;
    std::memset(a, 0, sizeof *a);
}

int dcf_extract(const NvMOTFrame *frame, const NvMOTRect &bb, DcfAppearance *out)
{
    dcf_appearance_clear(out);
    const NvBufSurfaceParams *p = first_buf(frame);
    int x0, y0, x1, y1;
    if (!p || !dcf_surface_host_readable(p) || !clip_bb(p, bb, &x0, &y0, &x1, &y1))
        return 0;
    const int n = DCF_FEAT;
    float bw = (float)(x1 - x0), bh = (float)(y1 - y0);
    if (bw < 1.f || bh < 1.f)
        return 0;
    int counted = 0;
    for (int j = 0; j < n; j++) {
        for (int i = 0; i < n; i++) {
            float sx = (float)x0 + ((float)i + 0.5f) * bw / (float)n;
            float sy = (float)y0 + ((float)j + 0.5f) * bh / (float)n;
            int ix = (int)sx, iy = (int)sy;
            if (ix >= x1)
                ix = x1 - 1;
            if (iy >= y1)
                iy = y1 - 1;
            if (ix < x0)
                ix = x0;
            if (iy < y0)
                iy = y0;
            float r, g, b;
            if (!sample_rgb(p, ix, iy, &r, &g, &b))
                continue;
            out->gray[j * n + i] = 0.299f * r + 0.587f * g + 0.114f * b;
            int br = (int)(r * 4.f / 256.f);
            int bg = (int)(g * 4.f / 256.f);
            int bbv = (int)(b * 4.f / 256.f);
            if (br > 3)
                br = 3;
            if (bg > 3)
                bg = 3;
            if (bbv > 3)
                bbv = 3;
            if (br < 0)
                br = 0;
            if (bg < 0)
                bg = 0;
            if (bbv < 0)
                bbv = 0;
            out->color[br * 16 + bg * 4 + bbv] += 1.f;
            counted++;
        }
    }
    if (counted < n * n / 4)
        return 0;
    l2norm(out->color, DCF_COLOR_DIM);
    out->has_color = 1;
    for (int j = 1; j < n - 1; j++) {
        for (int i = 1; i < n - 1; i++) {
            float gx = out->gray[j * n + i + 1] - out->gray[j * n + i - 1];
            float gy = out->gray[(j + 1) * n + i] - out->gray[(j - 1) * n + i];
            float mag = std::sqrt(gx * gx + gy * gy);
            if (mag < 1e-3f)
                continue;
            float ang = std::atan2(gy, gx);
            if (ang < 0.f)
                ang += kPi;
            int bin = (int)(ang * (float)DCF_HOG_DIM / kPi);
            if (bin < 0)
                bin = 0;
            if (bin >= DCF_HOG_DIM)
                bin = DCF_HOG_DIM - 1;
            out->hog[bin] += mag;
            out->has_hog = 1;
        }
    }
    if (out->has_hog)
        l2norm(out->hog, DCF_HOG_DIM);
    out->valid = 1;
    return 1;
}

void dcf_filter_init(DcfFilter *f, const DcfAppearance &a, float gaussian_sigma)
{
    std::memset(f, 0, sizeof *f);
    if (!a.valid)
        return;
    f->tmpl = a;
    mosse_accum(a, gaussian_sigma, f->A_re, f->A_im, f->B, 1.f, 0);
    f->inited = 1;
}

void dcf_filter_update(DcfFilter *f, const DcfAppearance &a, float lr, float gaussian_sigma)
{
    if (!a.valid)
        return;
    if (!f->inited) {
        dcf_filter_init(f, a, gaussian_sigma);
        return;
    }
    if (lr < 0.f)
        lr = 0.f;
    if (lr > 1.f)
        lr = 1.f;
    mosse_accum(a, gaussian_sigma, f->A_re, f->A_im, f->B, lr, 1);
    for (int i = 0; i < DCF_FEAT * DCF_FEAT; i++)
        f->tmpl.gray[i] = (1.f - lr) * f->tmpl.gray[i] + lr * a.gray[i];
    if (a.has_color) {
        for (int i = 0; i < DCF_COLOR_DIM; i++)
            f->tmpl.color[i] = (1.f - lr) * f->tmpl.color[i] + lr * a.color[i];
        l2norm(f->tmpl.color, DCF_COLOR_DIM);
        f->tmpl.has_color = 1;
    }
    if (a.has_hog) {
        for (int i = 0; i < DCF_HOG_DIM; i++)
            f->tmpl.hog[i] = (1.f - lr) * f->tmpl.hog[i] + lr * a.hog[i];
        l2norm(f->tmpl.hog, DCF_HOG_DIM);
        f->tmpl.has_hog = 1;
    }
    f->tmpl.valid = 1;
}

float dcf_ncc(const float *a, const float *b, int n)
{
    if (!a || !b || n < 4)
        return 0.f;
    float ma = 0.f, mb = 0.f;
    for (int i = 0; i < n; i++) {
        ma += a[i];
        mb += b[i];
    }
    ma /= (float)n;
    mb /= (float)n;
    float num = 0.f, va = 0.f, vb = 0.f;
    for (int i = 0; i < n; i++) {
        float da = a[i] - ma, db = b[i] - mb;
        num += da * db;
        va += da * da;
        vb += db * db;
    }
    float den = std::sqrt(va * vb);
    if (den < 1e-6f)
        return 0.f;
    float s = num / den;
    if (s < 0.f)
        return 0.f;
    if (s > 1.f)
        return 1.f;
    return s;
}

float dcf_color_sim(const DcfAppearance &a, const DcfAppearance &b)
{
    if (!a.has_color || !b.has_color)
        return 0.f;
    float d = 0.f;
    for (int i = 0; i < DCF_COLOR_DIM; i++)
        d += a.color[i] * b.color[i];
    if (d < 0.f)
        return 0.f;
    if (d > 1.f)
        return 1.f;
    return d;
}

float dcf_hog_sim(const DcfAppearance &a, const DcfAppearance &b)
{
    if (!a.has_hog || !b.has_hog)
        return 0.f;
    float d = 0.f;
    for (int i = 0; i < DCF_HOG_DIM; i++)
        d += a.hog[i] * b.hog[i];
    if (d < 0.f)
        return 0.f;
    if (d > 1.f)
        return 1.f;
    return d;
}

float dcf_peak_response(const DcfFilter &f, const DcfAppearance &a)
{
    if (!f.inited || !a.valid)
        return 0.f;
    const int n = DCF_FEAT;
    std::vector<std::complex<float>> F(n * n), R(n * n);
    windowed_fft(a.gray, F.data());
    for (int i = 0; i < n * n; i++) {
        std::complex<float> H(f.A_re[i], f.A_im[i]);
        float den = f.B[i] + 1e-4f;
        H /= den;
        R[i] = H * F[i];
    }
    fft2(R.data(), n, 1);
    float peak = 0.f;
    for (int i = 0; i < n * n; i++) {
        float v = R[i].real();
        if (v > peak)
            peak = v;
    }
    if (peak < 0.f)
        return 0.f;
    if (peak > 1.f)
        return 1.f;
    return peak;
}

int dcf_localize(const DcfFilter &f, const NvMOTFrame *frame, const NvMOTRect &pred,
                 float pad_scale, NvMOTRect *out, float *conf)
{
    if (!f.inited || !out)
        return 0;
    float diag = std::sqrt(pred.width * pred.width + pred.height * pred.height);
    float pad = pad_scale > 0.f ? pad_scale : 1.f;
    NvMOTRect search = pred;
    search.x -= 0.5f * pad * diag;
    search.y -= 0.5f * pad * diag;
    search.width += pad * diag;
    search.height += pad * diag;
    DcfAppearance a;
    if (!dcf_extract(frame, search, &a))
        return 0;
    const int n = DCF_FEAT;
    std::vector<std::complex<float>> F(n * n), R(n * n);
    windowed_fft(a.gray, F.data());
    for (int i = 0; i < n * n; i++) {
        std::complex<float> H(f.A_re[i], f.A_im[i]);
        H /= (f.B[i] + 1e-4f);
        R[i] = H * F[i];
    }
    fft2(R.data(), n, 1);
    int pk = 0;
    float peak = R[0].real();
    for (int i = 1; i < n * n; i++) {
        if (R[i].real() > peak) {
            peak = R[i].real();
            pk = i;
        }
    }
    int px = pk % n, py = pk / n;
    float dx = ((float)px - 0.5f * (float)(n - 1)) / (float)n * search.width;
    float dy = ((float)py - 0.5f * (float)(n - 1)) / (float)n * search.height;
    out->x = pred.x + dx;
    out->y = pred.y + dy;
    out->width = pred.width;
    out->height = pred.height;
    if (conf) {
        float c = peak;
        if (c < 0.f)
            c = 0.f;
        if (c > 1.f)
            c = 1.f;
        *conf = c;
    }
    return peak > 0.15f;
}
