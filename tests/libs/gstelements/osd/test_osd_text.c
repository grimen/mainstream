/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract checks for the size-aware OSD glyph atlas. See docs/taskpackets/349-gpu-text.md. */
#include "osd_text.h"

#include <stdio.h>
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

static int find_cov(const OsdTextAtlas *atlas, unsigned char ch, int x0, int x1, int want_solid,
                    int *lx, int *ly)
{
    for (int y = 0; y < atlas->cell; y++) {
        for (int x = x0; x <= x1 && x < atlas->cell; x++) {
            int cov;
            if (x < 0)
                continue;
            cov = slot_cov(atlas, ch, x, y);
            if (want_solid ? cov == 255 : cov == 0) {
                *lx = x;
                *ly = y;
                return 1;
            }
        }
    }
    return 0;
}

static int count_slot(const OsdTextAtlas *atlas, unsigned char ch)
{
    int n = 0;
    int i = (int)ch - OSD_GLYPH_FIRST;
    int ox = (i % OSD_ATLAS_COLS) * atlas->cell;
    int oy = (i / OSD_ATLAS_COLS) * atlas->cell;
    for (int y = 0; y < atlas->cell; y++)
        for (int x = 0; x < atlas->cell; x++)
            if (atlas->a8[(oy + y) * atlas->width + ox + x])
                n++;
    return n;
}

static unsigned char blend_u8(unsigned char dst, unsigned src, float fa)
{
    float ia = 1.f - fa;
    return (unsigned char)((float)dst * ia + (float)src * fa);
}

static void test_sizes(void)
{
    OsdTextAtlas a8, a16, a24;
    OsdTextSpec spec;
    OsdTextBlit b8, b16, spaced[4];
    int iw8 = 0, ih8 = 0, iw16 = 0, ih16 = 0, iw24 = 0, ih24 = 0, n;
    CHECK(osd_text_cell(0) == 8, "size 0 is the 8px cell");
    CHECK(osd_text_cell(8) == 8, "size 8");
    CHECK(osd_text_cell(16) == 16, "size 16");
    CHECK(osd_text_cell(10000) == OSD_TEXT_MAX_CELL, "size clamps");
    CHECK(osd_text_atlas_build(8, "builtin", &a8) == 0, "build 8");
    CHECK(osd_text_atlas_build(16, "builtin", &a16) == 0, "build 16");
    CHECK(osd_text_atlas_build(24, NULL, &a24) == 0, "build 24 builtin via NULL");
    CHECK(a8.cell == 8 && a16.cell == 16 && a24.cell == 24, "atlas cell follows size");
    CHECK(a8.raster == 0 && a16.raster == 0 && a24.raster == 0, "builtin raster");
    CHECK(a16.width == OSD_ATLAS_COLS * 16 && a16.height == OSD_ATLAS_ROWS * 16, "16px grid");
    CHECK(a8.width != a16.width && a16.width != a24.width, "atlas extent changes with size");
    memset(&spec, 0, sizeof(spec));
    spec.text = "#";
    spec.a = 1.f;
    spec.font_name = "builtin";
    spec.font_size = 8;
    CHECK(osd_text_layout_atlas(&a8, &spec, &b8, 1) == 1, "layout # at 8");
    spec.font_size = 16;
    CHECK(osd_text_layout_atlas(&a16, &spec, &b16, 1) == 1, "layout # at 16");
    CHECK(b8.src_w == 8 && b8.src_h == 8 && b8.dst_w == 8 && b8.dst_h == 8, "8px glyph extent");
    CHECK(b16.src_w == 16 && b16.src_h == 16 && b16.dst_w == 16 && b16.dst_h == 16,
          "16px glyph extent");
    CHECK(!(b16.src_w == 8 && b16.src_h == 8), "16px glyph is not an 8x8 stamp");
    CHECK(osd_text_glyph_ink(&a8, '#', &iw8, &ih8) == 1, "ink 8");
    CHECK(osd_text_glyph_ink(&a16, '#', &iw16, &ih16) == 1, "ink 16");
    CHECK(osd_text_glyph_ink(&a24, '#', &iw24, &ih24) == 1, "ink 24");
    CHECK(ih8 != ih16 && ih16 != ih24 && ih8 != ih24, "ink height changes with size");
    CHECK(iw8 != iw16 && iw16 != iw24, "ink width changes with size");
    CHECK(ih16 > 8 && ih24 > ih16, "larger size is not the same 8px stamp");
    CHECK(count_slot(&a16, '#') > count_slot(&a8, '#'), "16px slot holds more ink");
    spec.font_size = 8;
    spec.x = 3;
    spec.text = "A B";
    n = osd_text_layout_atlas(&a8, &spec, spaced, 4);
    CHECK(n == 2, "space emits no blit");
    CHECK(spaced[0].dst_x == 3 && spaced[1].dst_x == 3 + 16, "space still advances one cell");
    CHECK(osd_text_validate("ok") == 0, "ascii ok");
    CHECK(osd_text_validate("") == 0, "empty ok");
    CHECK(osd_text_validate(NULL) == -1, "null rejected");
    CHECK(osd_text_validate("A\xC3\xA9") == -1, "utf-8 rejected");
    spec.text = "A\xC3\xA9";
    CHECK(osd_text_layout_atlas(&a8, &spec, spaced, 4) == -1, "layout rejects utf-8");
    osd_text_atlas_free(&a8);
    osd_text_atlas_free(&a16);
    osd_text_atlas_free(&a24);
}

static void test_draw(void)
{
    enum { W = 32, H = 24, STRIDE = W * 4 };
    unsigned char buf[H * STRIDE];
    unsigned char saved[H * STRIDE];
    OsdTextSpec ts[2];
    OsdTextSpec one;
    const OsdTextAtlas *atlas;
    int lx = 0, ly = 0;
    unsigned char *px;
    osd_text_cache_reset();
    memset(buf, 0, sizeof(buf));
    memset(ts, 0, sizeof(ts));
    ts[0].text = "8";
    ts[0].font_size = 8;
    ts[0].font_name = "builtin";
    ts[0].x = 1;
    ts[0].y = 1;
    ts[0].r = 255;
    ts[0].a = 1.f;
    ts[1].text = "#";
    ts[1].font_size = 8;
    ts[1].font_name = "builtin";
    ts[1].x = 14;
    ts[1].y = 1;
    ts[1].b = 255;
    ts[1].a = 1.f;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, ts, 2) == 0, "two strings");
    atlas = osd_text_atlas_acquire(8, "builtin");
    CHECK(atlas != NULL, "acquire builtin");
    CHECK(find_cov(atlas, '8', 0, 7, 1, &lx, &ly), "solid 8");
    px = buf + (size_t)(1 + ly) * STRIDE + (size_t)(1 + lx) * 4;
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0, "8 is red");
    CHECK(find_cov(atlas, '#', 0, 7, 1, &lx, &ly), "solid #");
    px = buf + (size_t)(1 + ly) * STRIDE + (size_t)(14 + lx) * 4;
    CHECK(px[0] == 0 && px[1] == 0 && px[2] == 255, "# is blue");
    CHECK(buf[0] == 0 && buf[1] == 0 && buf[2] == 0, "origin stays clear");

    memset(buf, 0, sizeof(buf));
    memset(&one, 0, sizeof(one));
    one.text = "#";
    one.font_size = 8;
    one.font_name = "builtin";
    one.x = W - 2;
    one.y = 0;
    one.r = 255;
    one.a = 1.f;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &one, 1) == 0, "right clip");
    CHECK(find_cov(atlas, '#', 0, 1, 1, &lx, &ly), "ink in visible columns");
    px = buf + (size_t)ly * STRIDE + (size_t)(one.x + lx) * 4;
    CHECK(px[0] == 255, "clipped glyph paints the edge");
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < one.x; x++) {
            unsigned char *p = buf + (size_t)y * STRIDE + (size_t)x * 4;
            CHECK(p[0] == 0 && p[1] == 0 && p[2] == 0, "right clip leaves the left clear");
        }
    }

    memset(buf, 0, sizeof(buf));
    one.x = -6;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &one, 1) == 0, "left clip");
    CHECK(find_cov(atlas, '#', 6, 7, 1, &lx, &ly), "ink in the visible tail");
    CHECK(one.x + lx >= 0 && one.x + lx < W, "tail lands in frame");
    px = buf + (size_t)ly * STRIDE + (size_t)(one.x + lx) * 4;
    CHECK(px[0] == 255, "negative origin still paints the visible tail");
    for (int y = 0; y < H; y++) {
        for (int x = 2; x < W; x++) {
            unsigned char *p = buf + (size_t)y * STRIDE + (size_t)x * 4;
            CHECK(p[0] == 0 && p[1] == 0 && p[2] == 0, "left clip stays inside x<2");
        }
    }

    for (int i = 0; i < H * STRIDE; i += 4) {
        buf[i] = 10;
        buf[i + 1] = 20;
        buf[i + 2] = 30;
        buf[i + 3] = 255;
    }
    one.x = 4;
    one.y = 3;
    one.a = 0.5f;
    one.r = 255;
    one.g = 0;
    one.b = 0;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &one, 1) == 0, "alpha draw");
    CHECK(find_cov(atlas, '#', 0, 7, 1, &lx, &ly), "solid for alpha");
    px = buf + (size_t)(one.y + ly) * STRIDE + (size_t)(one.x + lx) * 4;
    CHECK(px[0] == blend_u8(10, 255, 0.5f), "alpha red");
    CHECK(px[1] == blend_u8(20, 0, 0.5f), "alpha green");
    CHECK(px[2] == blend_u8(30, 0, 0.5f), "alpha blue");
    CHECK(px[3] == 255, "alpha channel unchanged");
    CHECK(find_cov(atlas, '#', 0, 7, 0, &lx, &ly), "empty coverage");
    px = buf + (size_t)(one.y + ly) * STRIDE + (size_t)(one.x + lx) * 4;
    CHECK(px[0] == 10 && px[1] == 20 && px[2] == 30, "empty glyph pixel keeps background");

    memcpy(saved, buf, sizeof(buf));
    one.text = "A\xC3\xA9";
    one.a = 1.f;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &one, 1) == -1, "unsupported draws nothing");
    CHECK(memcmp(buf, saved, sizeof(buf)) == 0, "failed draw leaves pixels");

    {
        OsdTextAtlas bad, serif, builtin;
        CHECK(osd_text_atlas_build(16, "NoSuchFont___349", &bad) == 0, "missing font builds");
        CHECK(bad.raster == 0 && bad.cell == 16, "missing font falls back and honors size");
        osd_text_atlas_free(&bad);
        if (osd_text_have_freetype()) {
            int iw = 0, ih = 0, differs = 0;
            CHECK(osd_text_atlas_build(16, "Serif", &serif) == 0, "serif builds");
            CHECK(serif.raster == 1 && serif.cell == 16, "serif uses freetype at the size");
            CHECK(osd_text_glyph_ink(&serif, '#', &iw, &ih) == 1 && ih > 0, "serif # has ink");
            CHECK(osd_text_atlas_build(16, "builtin", &builtin) == 0, "builtin compare");
            if (serif.width == builtin.width && serif.height == builtin.height) {
                size_t nbytes = (size_t)serif.width * (size_t)serif.height;
                for (size_t i = 0; i < nbytes; i++)
                    if (serif.a8[i] != builtin.a8[i])
                        differs = 1;
            }
            else {
                differs = 1;
            }
            CHECK(differs, "freetype atlas is not the builtin stamp");
            osd_text_atlas_free(&serif);
            osd_text_atlas_free(&builtin);
        }
    }
}

static void test_reuse(void)
{
    enum { W = 40, H = 40, STRIDE = W * 4 };
    unsigned char buf[H * STRIDE];
    OsdTextSpec spec;
    OsdTextAtlas tmp;
    OsdTextSpec two[2];
    uint64_t r0, r1;
    osd_text_cache_reset();
    r0 = osd_text_atlas_rasters();
    CHECK(osd_text_atlas_build(12, "builtin", &tmp) == 0, "direct build");
    CHECK(osd_text_atlas_rasters() == r0, "direct build is not a cache upload");
    osd_text_atlas_free(&tmp);
    memset(buf, 0, sizeof(buf));
    memset(&spec, 0, sizeof(spec));
    spec.text = "8";
    spec.font_size = 12;
    spec.font_name = "builtin";
    spec.r = 255;
    spec.a = 1.f;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &spec, 1) == 0, "first draw");
    r1 = osd_text_atlas_rasters();
    CHECK(r1 == r0 + 1, "first draw rasters once");
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &spec, 1) == 0, "second draw");
    CHECK(osd_text_atlas_rasters() == r1, "second draw reuses the atlas");
    spec.font_size = 20;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &spec, 1) == 0, "size change");
    CHECK(osd_text_atlas_rasters() == r1 + 1, "size change rebuilds the atlas");
    osd_text_cache_reset();
    memset(two, 0, sizeof(two));
    two[0].text = "8";
    two[0].font_size = 18;
    two[0].font_name = "builtin";
    two[0].a = 1.f;
    two[0].r = 255;
    two[1].text = "#";
    two[1].font_size = 18;
    two[1].font_name = "builtin";
    two[1].x = 20;
    two[1].a = 1.f;
    two[1].g = 255;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, two, 2) == 0, "same-size pair");
    CHECK(osd_text_atlas_rasters() == 1, "one atlas for two strings at one size");
    printf("osd_text: atlas rasters flat on second draw\n");
}

int main(void)
{
    test_sizes();
    test_draw();
    test_reuse();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("osd_text: all checks passed\n");
    return 0;
}
