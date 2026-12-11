/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* HIP glyph blend into a device-resident RGBA surface. */
#include "osd_gpu.h"
#include "osd_text.h"

#include <hip/hip_runtime_api.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int slot_cov(const OsdTextAtlas *atlas, unsigned char ch, int lx, int ly)
{
    int i = (int)ch - OSD_GLYPH_FIRST;
    int ox = (i % OSD_ATLAS_COLS) * atlas->cell;
    int oy = (i / OSD_ATLAS_COLS) * atlas->cell;
    return atlas->a8[(oy + ly) * atlas->width + ox + lx];
}

static int find_solid(const OsdTextAtlas *atlas, unsigned char ch, int *lx, int *ly)
{
    for (int y = 0; y < atlas->cell; y++) {
        for (int x = 0; x < atlas->cell; x++) {
            if (slot_cov(atlas, ch, x, y) == 255) {
                *lx = x;
                *ly = y;
                return 1;
            }
        }
    }
    return 0;
}

static void spec_from_gpu(OsdTextSpec *spec, const OsdGpuText *text)
{
    memset(spec, 0, sizeof(*spec));
    spec->x = text->x;
    spec->y = text->y;
    spec->text = text->text;
    spec->font_size = text->font_size;
    spec->r = text->r;
    spec->g = text->g;
    spec->b = text->b;
    spec->a = text->a;
    spec->has_bg = text->has_bg;
    spec->br = text->br;
    spec->bg = text->bg;
    spec->bb = text->bb;
    spec->ba = text->ba;
    spec->font_name = text->font_name;
}

static int max_rgb_diff(const unsigned char *gpu, const unsigned char *cpu, int w, int h,
                        int stride, int *painted)
{
    int worst = 0;
    *painted = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const unsigned char *g = gpu + (size_t)y * (size_t)stride + (size_t)x * 4;
            const unsigned char *c = cpu + (size_t)y * (size_t)stride + (size_t)x * 4;
            if (c[0] || c[1] || c[2])
                *painted = 1;
            for (int ch = 0; ch < 3; ch++) {
                int d = (int)g[ch] - (int)c[ch];
                if (d < 0)
                    d = -d;
                if (d > worst)
                    worst = d;
            }
        }
    }
    return worst;
}

static int draw_device(unsigned char *dev, int w, int h, int stride, const OsdGpuText *texts,
                       int nt)
{
    return osd_gpu_draw_rgba_device(dev, w, h, stride, 0, NULL, 0, texts, nt);
}

static void test_device_text(void)
{
    enum { W = 40, H = 32, STRIDE = W * 4 };
    unsigned char *dev = NULL;
    unsigned char host[H * STRIDE];
    unsigned char cpu[H * STRIDE];
    unsigned char blank[H * STRIDE];
    OsdGpuText text;
    OsdTextSpec spec;
    OsdGpuXferStats s0, s1, s2, s3;
    const OsdTextAtlas *atlas;
    OsdTextBlit blit;
    int lx = 0, ly = 0, painted = 0, glyphs = 0;
    CHECK(hipMalloc((void **)&dev, sizeof(host)) == hipSuccess, "device rgba");
    CHECK(hipMemset(dev, 0, sizeof(host)) == hipSuccess, "clear device");
    osd_gpu_xfer_reset();
    osd_text_cache_reset();
    osd_gpu_xfer_stats(&s0);
    memset(&text, 0, sizeof(text));
    text.x = 2;
    text.y = 2;
    text.text = "#";
    text.font_size = 8;
    text.font_name = "builtin";
    text.r = 255;
    text.a = 1.f;
    CHECK(draw_device(dev, W, H, STRIDE, &text, 1) == 0, "first device draw");
    osd_gpu_xfer_stats(&s1);
    CHECK(s1.frame_h2d_bytes == s0.frame_h2d_bytes, "first draw does not H2D the frame");
    CHECK(s1.frame_d2h_bytes == 0, "first draw does not D2H the frame");
    CHECK(s1.atlas_uploads == s0.atlas_uploads + 1, "first draw uploads the atlas");
    CHECK(s1.atlas_h2d_bytes > s0.atlas_h2d_bytes, "atlas H2D bytes increase");
    CHECK(hipMemcpy(host, dev, sizeof(host), hipMemcpyDeviceToHost) == hipSuccess, "readback");
    memset(cpu, 0, sizeof(cpu));
    memset(blank, 0, sizeof(blank));
    spec_from_gpu(&spec, &text);
    CHECK(osd_text_draw_rgba(cpu, W, H, STRIDE, &spec, 1) == 0, "cpu reference");
    CHECK(memcmp(host, blank, sizeof(host)) != 0, "glyphs differ from an unpainted buffer");
    CHECK(max_rgb_diff(host, cpu, W, H, STRIDE, &painted) <= 2, "gpu matches cpu reference");
    CHECK(painted, "reference painted");
    atlas = osd_text_atlas_acquire(8, "builtin");
    CHECK(atlas && find_solid(atlas, '#', &lx, &ly), "solid # coverage");
    {
        unsigned char *px = host + (size_t)(text.y + ly) * STRIDE + (size_t)(text.x + lx) * 4;
        CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0, "solid glyph pixel is the text color");
    }
    glyphs = osd_text_layout_atlas(atlas, &spec, &blit, 1);
    CHECK(draw_device(dev, W, H, STRIDE, &text, 1) == 0, "second device draw");
    osd_gpu_xfer_stats(&s2);
    printf("glyphs drawn: %d\n", glyphs);
    printf("second draw frame H2D=%llu\n", (unsigned long long)s2.frame_h2d_bytes);
    printf("second draw atlas_h2d_bytes=%llu atlas_uploads=%llu\n",
           (unsigned long long)s2.atlas_h2d_bytes, (unsigned long long)s2.atlas_uploads);
    fflush(stdout);
    CHECK(s2.frame_h2d_bytes == 0, "second draw frame H2D=0");
    CHECK(s2.atlas_h2d_bytes == s1.atlas_h2d_bytes, "atlas H2D flat on second draw");
    CHECK(s2.atlas_uploads == s1.atlas_uploads, "atlas uploads flat on second draw");
    text.font_size = 16;
    CHECK(draw_device(dev, W, H, STRIDE, &text, 1) == 0, "size change");
    osd_gpu_xfer_stats(&s3);
    CHECK(s3.atlas_uploads == s2.atlas_uploads + 1, "size change rebuilds the atlas");
    CHECK(s3.atlas_h2d_bytes > s2.atlas_h2d_bytes, "size change uploads atlas bytes");
    CHECK(s3.frame_h2d_bytes == 0, "size change still does not H2D the frame");

    {
        OsdGpuText many[2];
        OsdTextSpec refs[2];
        memset(many, 0, sizeof(many));
        many[0].text = "8";
        many[0].font_size = 8;
        many[0].font_name = "builtin";
        many[0].x = 1;
        many[0].y = 18;
        many[0].r = 255;
        many[0].a = 1.f;
        many[1].text = "#";
        many[1].font_size = 8;
        many[1].font_name = "builtin";
        many[1].x = 20;
        many[1].y = 18;
        many[1].g = 255;
        many[1].a = 1.f;
        many[1].has_bg = 1;
        many[1].bb = 40;
        many[1].ba = 1.f;
        CHECK(hipMemset(dev, 0, sizeof(host)) == hipSuccess, "clear for multi");
        CHECK(draw_device(dev, W, H, STRIDE, many, 2) == 0, "multi draw");
        CHECK(hipMemcpy(host, dev, sizeof(host), hipMemcpyDeviceToHost) == hipSuccess,
              "multi read");
        memset(cpu, 0, sizeof(cpu));
        spec_from_gpu(&refs[0], &many[0]);
        spec_from_gpu(&refs[1], &many[1]);
        CHECK(osd_text_draw_rgba(cpu, W, H, STRIDE, refs, 2) == 0, "multi cpu");
        CHECK(max_rgb_diff(host, cpu, W, H, STRIDE, &painted) <= 2, "multi matches");
        CHECK(painted, "multi painted");
    }
    {
        OsdGpuText clip;
        OsdTextSpec ref;
        uint64_t frame_before;
        osd_gpu_xfer_stats(&s3);
        frame_before = s3.frame_h2d_bytes;
        memset(&clip, 0, sizeof(clip));
        clip.text = "#";
        clip.font_size = 8;
        clip.font_name = "builtin";
        clip.x = W - 2;
        clip.y = 0;
        clip.r = 255;
        clip.a = 0.5f;
        CHECK(hipMemset(dev, 8, sizeof(host)) == hipSuccess, "clear for clip");
        CHECK(draw_device(dev, W, H, STRIDE, &clip, 1) == 0, "clip draw");
        CHECK(hipMemcpy(host, dev, sizeof(host), hipMemcpyDeviceToHost) == hipSuccess, "clip read");
        memset(cpu, 8, sizeof(cpu));
        spec_from_gpu(&ref, &clip);
        CHECK(osd_text_draw_rgba(cpu, W, H, STRIDE, &ref, 1) == 0, "clip cpu");
        CHECK(max_rgb_diff(host, cpu, W, H, STRIDE, &painted) <= 2, "clip and alpha match");
        CHECK(painted, "clip painted");
        osd_gpu_xfer_stats(&s3);
        CHECK(s3.frame_h2d_bytes == frame_before, "clip draw does not H2D the frame");
        clip.text = "no\x80";
        CHECK(draw_device(dev, W, H, STRIDE, &clip, 1) == -1, "bad text rejected");
        osd_gpu_xfer_stats(&s3);
        CHECK(s3.frame_h2d_bytes == frame_before, "rejected text does not H2D the frame");
    }
    (void)hipFree(dev);
}

/* More (font, size) pairs than the first device atlas slots still draw, and a
 * pair drawn earlier draws again; each matches the CPU reference. */
static void test_many_atlases(void)
{
    enum { W = 48, H = 48, STRIDE = W * 4, PAIRS = 48 };
    unsigned char *dev = NULL;
    unsigned char host[H * STRIDE];
    unsigned char cpu[H * STRIDE];
    OsdGpuXferStats st;
    int painted = 0;
    CHECK(hipMalloc((void **)&dev, sizeof(host)) == hipSuccess, "device rgba");
    osd_gpu_xfer_reset();
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < PAIRS; i++) {
            OsdGpuText text;
            OsdTextSpec spec;
            memset(&text, 0, sizeof(text));
            text.x = 1;
            text.y = 1;
            text.text = "#";
            text.font_size = (unsigned)(i % 40) + 1;
            text.font_name = i < 40 ? "builtin" : "builtin-alt";
            text.g = 255;
            text.a = 1.f;
            CHECK(hipMemset(dev, 0, sizeof(host)) == hipSuccess, "clear");
            CHECK(draw_device(dev, W, H, STRIDE, &text, 1) == 0, "draw past the slot count");
            CHECK(hipMemcpy(host, dev, sizeof(host), hipMemcpyDeviceToHost) == hipSuccess,
                  "readback");
            memset(cpu, 0, sizeof(cpu));
            spec_from_gpu(&spec, &text);
            CHECK(osd_text_draw_rgba(cpu, W, H, STRIDE, &spec, 1) == 0, "cpu reference");
            CHECK(max_rgb_diff(host, cpu, W, H, STRIDE, &painted) <= 2, "gpu matches cpu");
        }
    }
    osd_gpu_xfer_stats(&st);
    CHECK(st.atlas_uploads == PAIRS, "each pair uploaded once while cached");
    osd_gpu_xfer_reset();
    (void)hipFree(dev);
}

int main(void)
{
    int ndev = 0;
    hipDeviceProp_t prop;
    if (hipGetDeviceCount(&ndev) != hipSuccess || ndev < 1) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    if (hipSetDevice(0) != hipSuccess) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    if (hipGetDeviceProperties(&prop, 0) == hipSuccess)
        printf("HIP device 0: %s\n", prop.name);
    test_device_text();
    test_many_atlases();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("osd_gpu_text: device glyph blend ok\n");
    return 0;
}
