// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// dcf.h module contract: MOSSE filter (Bolme et al., CVPR 2010) with NCC,
// colour-histogram and HOG similarities in [0, 1]. Pixels come from host
// NvBufSurfaceParams (includes/nvbufsurface.h: pitch 0 means packed rows).
#include "dcf.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

struct Image {
    std::vector<uint8_t> px;
    NvBufSurfaceParams p{};
    NvBufSurfaceParams *slot = &p;
    NvMOTFrame f{};
    Image(uint32_t w, uint32_t h)
    {
        px.assign((size_t)w * h * 4u, 0);
        p.width = w;
        p.height = h;
        p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        p.dataPtr = px.data();
        p.dataSize = (uint32_t)px.size();
        /* pitch and planeParams.pitch[0] stay 0: packed RGBA rows. */
        f.numBuffers = 1;
        f.bufferList = &slot;
    }
    void put(uint32_t x, uint32_t y, uint8_t v)
    {
        uint8_t *q = &px[((size_t)y * p.width + x) * 4u];
        q[0] = q[1] = q[2] = v;
        q[3] = 255;
    }
};

static uint32_t g_seed = 12345u;
static float next_unit()
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return (float)(g_seed >> 8) / (float)(1u << 24);
}

static void unit(float *v, int n)
{
    float s = 0.f;
    for (int i = 0; i < n; i++)
        s += v[i] * v[i];
    s = std::sqrt(s);
    for (int i = 0; i < n; i++)
        v[i] /= s;
}

int main()
{
    CHECK(!dcf_surface_host_readable(nullptr), "no surface is not readable");

    /* Packed rows (no pitch given) still give an appearance. */
    Image flat(64, 64);
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++)
            flat.put(x, y, 120);
    DcfAppearance a_flat;
    CHECK(dcf_extract(&flat.f, {0.f, 0.f, 64.f, 64.f}, &a_flat) == 1 && a_flat.valid,
          "packed rows without pitch");
    CHECK(!a_flat.has_hog, "flat crop has no gradient");

    Image stripes(64, 64);
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++)
            stripes.put(x, y, (x / 4) % 2 ? 230 : 20);
    DcfAppearance a_tex;
    CHECK(dcf_extract(&stripes.f, {0.f, 0.f, 64.f, 64.f}, &a_tex) == 1 && a_tex.has_hog,
          "striped crop has a gradient histogram");

    /* Learning rate is a fraction: below 0 keeps the template, above 1
     * replaces it. A flat template keeps a zero gradient histogram. */
    DcfFilter f;
    dcf_filter_init(&f, a_flat, 2.f);
    dcf_filter_update(&f, a_tex, -1.f, 2.f);
    CHECK(f.tmpl.gray[100] == a_flat.gray[100], "negative rate keeps the template");
    CHECK(dcf_hog_sim(f.tmpl, a_tex) == 0.f, "zero gradient template matches nothing");
    dcf_filter_update(&f, a_tex, 2.f, 2.f);
    CHECK(f.tmpl.gray[100] == a_tex.gray[100] && f.tmpl.gray[2] == a_tex.gray[2],
          "rate above one replaces the template");

    /* Updating a filter that was never initialised initialises it. */
    DcfFilter g;
    std::memset(&g, 0, sizeof g);
    CHECK(dcf_peak_response(g, a_tex) == 0.f, "uninitialised filter has no response");
    dcf_filter_update(&g, a_tex, 0.5f, 2.f);
    CHECK(g.inited && g.tmpl.gray[7] == a_tex.gray[7], "first update initialises");

    /* A missing colour histogram has no colour similarity. */
    DcfAppearance none;
    dcf_appearance_clear(&none);
    CHECK(dcf_color_sim(none, a_tex) == 0.f, "no colour histogram");

    /* Similarities of a unit vector with itself, or of linearly related
     * images, are 1 and never above it under float rounding. */
    for (int t = 0; t < 50; t++) {
        DcfAppearance x;
        dcf_appearance_clear(&x);
        x.valid = x.has_color = x.has_hog = 1;
        for (int i = 0; i < DCF_COLOR_DIM; i++)
            x.color[i] = next_unit();
        for (int i = 0; i < DCF_HOG_DIM; i++)
            x.hog[i] = next_unit();
        unit(x.color, DCF_COLOR_DIM);
        unit(x.hog, DCF_HOG_DIM);
        float c = dcf_color_sim(x, x), h = dcf_hog_sim(x, x);
        CHECK(c <= 1.f && c > 0.999f, "colour self-similarity is 1");
        CHECK(h <= 1.f && h > 0.999f, "HOG self-similarity is 1");
        std::vector<float> p(DCF_FEAT * DCF_FEAT), q(DCF_FEAT * DCF_FEAT);
        for (size_t i = 0; i < p.size(); i++) {
            p[i] = 255.f * next_unit();
            q[i] = p[i] * 0.299f + 7.f;
        }
        float n = dcf_ncc(p.data(), q.data(), (int)p.size());
        CHECK(n <= 1.f && n > 0.999f, "NCC of linearly related images is 1");
    }

    /* Localisation needs pixels in the search window. */
    NvMOTFrame empty{};
    NvMOTRect out{};
    float conf = -1.f;
    CHECK(!dcf_localize(f, &empty, {8.f, 8.f, 16.f, 16.f}, 1.f, &out, &conf),
          "no surface, no localisation");

    /* A filter whose response is negative everywhere reports confidence 0. */
    DcfFilter neg;
    std::memset(&neg, 0, sizeof neg);
    neg.inited = 1;
    neg.A_re[0] = -1.f;
    conf = -1.f;
    CHECK(!dcf_localize(neg, &flat.f, {16.f, 16.f, 16.f, 16.f}, 1.f, &out, &conf) && conf == 0.f,
          "negative response gives confidence 0");

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("dcf: all checks passed\n");
    return 0;
}
