/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract checks for the size-aware OSD glyph atlas. See docs/taskpackets/349-gpu-text.md. */
#include "osd_text.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

/* The 8x8 built-in atlas: 95 printable ASCII glyphs in a 16-column grid. */
static void test_builtin_grid(void)
{
    unsigned char a8[OSD_ATLAS_WIDTH * OSD_ATLAS_HEIGHT];
    int w = 0, h = 0, sx = -1, sy = -1, qx = -1, qy = -1;
    osd_text_atlas_a8(NULL, &w, &h);
    CHECK(w == OSD_ATLAS_WIDTH && h == OSD_ATLAS_HEIGHT, "size query without a buffer");
    osd_text_atlas_a8(a8, NULL, NULL);
    CHECK(osd_text_glyph_src(' ', &sx, &sy) == 1 && sx == 0 && sy == 0, "space is slot 0");
    CHECK(osd_text_glyph_src('0', &sx, &sy) == 1 && sx == 0 && sy == OSD_GLYPH_CELL,
          "'0' starts the second row");
    CHECK(osd_text_glyph_src('~', &sx, &sy) == 1 && sx == 14 * OSD_GLYPH_CELL &&
              sy == 5 * OSD_GLYPH_CELL,
          "'~' is the last glyph");
    CHECK(osd_text_glyph_src('?', &qx, &qy) == 1, "'?' slot");
    CHECK(osd_text_glyph_src('\n', &sx, &sy) == 1 && sx == qx && sy == qy,
          "non-printable maps to the '?' slot");
    CHECK(osd_text_glyph_src('A', NULL, NULL) == 1, "slot query tolerates NULL outputs");
    {
        int ink = 0, blank = 0;
        osd_text_glyph_src(' ', &sx, &sy);
        for (int y = 0; y < OSD_GLYPH_CELL; y++)
            for (int x = 0; x < OSD_GLYPH_CELL; x++)
                blank += a8[(sy + y) * w + sx + x] != 0;
        osd_text_glyph_src('#', &sx, &sy);
        for (int y = 0; y < OSD_GLYPH_CELL; y++)
            for (int x = 0; x < OSD_GLYPH_CELL; x++) {
                unsigned char v = a8[(sy + y) * w + sx + x];
                CHECK(v == 0 || v == 255, "built-in atlas is binary coverage");
                ink += v != 0;
            }
        CHECK(blank == 0, "space has no ink");
        CHECK(ink > 0, "'#' has ink");
    }
}

/* Bounds: [x, y] .. [x + nchars * cell, y + cell]; size 0 is the 8px cell. */
static void test_bounds_and_layout_api(void)
{
    OsdTextSpec spec;
    OsdTextBlit blits[4];
    const OsdTextAtlas *atlas;
    int x0, y0, x1, y1, iw = -1, ih = -1;
    memset(&spec, 0, sizeof(spec));
    spec.x = 5;
    spec.y = 7;
    spec.text = "abc";
    spec.font_size = 0;
    osd_text_bounds(&spec, &x0, &y0, &x1, &y1);
    CHECK(x0 == 5 && y0 == 7 && x1 == 5 + 3 * 8 && y1 == 7 + 8, "bounds at size 0");
    spec.font_size = 20;
    osd_text_bounds(&spec, NULL, NULL, &x1, &y1);
    CHECK(x1 == 5 + 3 * 20 && y1 == 7 + 20, "bounds follow the size");
    osd_text_bounds(NULL, &x0, &y0, &x1, &y1);
    CHECK(x0 == 0 && y0 == 0 && x1 == 0 && y1 == 8, "NULL spec is an empty box at the origin");
    CHECK(osd_text_nchars(NULL) == 0 && osd_text_nchars("") == 0 && osd_text_nchars("xyz") == 3,
          "nchars");

    osd_text_cache_reset();
    spec.font_name = "builtin";
    spec.a = 1.f;
    spec.text = "ab";
    CHECK(osd_text_layout(NULL, blits, 4) == -1, "layout rejects NULL spec");
    CHECK(osd_text_layout(&spec, blits, 4) == 2, "cached layout");
    CHECK(blits[0].dst_x == 5 && blits[1].dst_x == 25 && blits[0].dst_y == 7, "cached pen");
    CHECK(blits[0].dst_w == 20 && blits[0].dst_h == 20, "cached layout uses the size");
    CHECK(osd_text_layout(&spec, NULL, 0) == 0, "zero capacity emits nothing");
    atlas = osd_text_atlas_acquire(20, "builtin");
    CHECK(osd_text_layout_atlas(atlas, &spec, NULL, 4) == 2, "count without output");
    CHECK(osd_text_layout_atlas(atlas, &spec, blits, 1) == 1, "capacity caps blits");
    spec.a = 0.f;
    CHECK(osd_text_layout_atlas(atlas, &spec, blits, 4) == 0, "invisible text emits nothing");
    spec.a = 1.f;
    CHECK(osd_text_layout_atlas(NULL, &spec, blits, 4) == -1, "NULL atlas");
    CHECK(osd_text_layout_atlas(atlas, NULL, blits, 4) == -1, "NULL spec");

    CHECK(osd_text_glyph_ink(atlas, ' ', &iw, &ih) == 0 && iw == 0 && ih == 0, "space has no ink");
    CHECK(osd_text_glyph_ink(atlas, 0x7f, &iw, &ih) == -1, "DEL is not a glyph");
    CHECK(osd_text_glyph_ink(atlas, 'A', NULL, &ih) == -1, "ink needs outputs");
    CHECK(osd_text_glyph_ink(NULL, 'A', &iw, &ih) == -1, "ink needs an atlas");

    CHECK(osd_text_atlas_build(8, NULL, NULL) == -1, "build needs an output");
    osd_text_atlas_free(NULL);
}

static void fill_rgba(unsigned char *buf, int n, unsigned char r, unsigned char g, unsigned char b)
{
    for (int i = 0; i < n; i += 4) {
        buf[i] = r;
        buf[i + 1] = g;
        buf[i + 2] = b;
        buf[i + 3] = 255;
    }
}

static void test_draw_background_and_clip(void)
{
    enum { W = 40, H = 20, STRIDE = W * 4 };
    unsigned char buf[H * STRIDE];
    unsigned char saved[H * STRIDE];
    OsdTextSpec t;
    unsigned char *px;
    osd_text_cache_reset();
    memset(&t, 0, sizeof(t));
    memset(buf, 0, sizeof(buf));
    CHECK(osd_text_draw_rgba(NULL, W, H, STRIDE, &t, 1) == -1, "NULL frame");
    CHECK(osd_text_draw_rgba(buf, 0, H, STRIDE, &t, 1) == -1, "zero width");
    CHECK(osd_text_draw_rgba(buf, W, H, W * 4 - 1, &t, 1) == -1, "stride below a row");
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, NULL, 1) == -1, "texts missing");
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, -1) == -1, "negative count");
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, NULL, 0) == 0, "nothing to draw");
    memcpy(saved, buf, sizeof(buf));
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, 1) == -1, "NULL text rejected");
    CHECK(memcmp(buf, saved, sizeof(buf)) == 0, "rejected text leaves pixels");

    /* Half-transparent background over grey: the box is blended, outside is not. */
    fill_rgba(buf, (int)sizeof(buf), 100, 100, 100);
    t.text = "  ";
    t.font_size = 8;
    t.font_name = "builtin";
    t.x = 4;
    t.y = 2;
    t.a = 1.f;
    t.has_bg = 1;
    t.bb = 255;
    t.ba = 0.5f;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, 1) == 0, "background draw");
    px = buf + 2 * STRIDE + 4 * 4;
    CHECK(px[0] == blend_u8(100, 0, 0.5f) && px[2] == blend_u8(100, 255, 0.5f),
          "background top-left blended");
    px = buf + 9 * STRIDE + 19 * 4;
    CHECK(px[2] == blend_u8(100, 255, 0.5f), "background bottom-right blended");
    px = buf + 10 * STRIDE + 19 * 4;
    CHECK(px[0] == 100 && px[2] == 100, "below the box untouched");
    px = buf + 2 * STRIDE + 20 * 4;
    CHECK(px[0] == 100 && px[2] == 100, "right of the box untouched");
    px = buf + 2 * STRIDE + 3 * 4;
    CHECK(px[2] == 100, "left of the box untouched");

    /* A background partly off-frame is clipped; alpha above 1 is opaque. */
    fill_rgba(buf, (int)sizeof(buf), 0, 0, 0);
    t.x = -4;
    t.y = -4;
    t.text = "     ";
    t.ba = 2.0f;
    t.bb = 0;
    t.bg = 200;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, 1) == 0, "clipped background");
    CHECK(buf[1] == 200, "visible corner painted opaque");
    px = buf + 3 * STRIDE + 35 * 4;
    CHECK(px[1] == 200, "visible tail painted");
    px = buf + 4 * STRIDE;
    CHECK(px[1] == 0, "row below the box clear");
    t.x = W - 8;
    t.y = H - 4;
    t.text = "  ";
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, 1) == 0, "bottom-right clipped background");
    px = buf + (H - 1) * STRIDE + (W - 1) * 4;
    CHECK(px[1] == 200, "bottom-right corner painted");

    /* Text with zero alpha and no background draws nothing. */
    fill_rgba(buf, (int)sizeof(buf), 9, 9, 9);
    memcpy(saved, buf, sizeof(buf));
    t.x = 2;
    t.y = 2;
    t.text = "##";
    t.has_bg = 0;
    t.a = 0.f;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, 1) == 0, "invisible text");
    CHECK(memcmp(buf, saved, sizeof(buf)) == 0, "invisible text leaves pixels");

    /* Glyphs partly above and below the frame keep only the visible rows. */
    t.a = 1.f;
    t.r = 255;
    t.y = -4;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, 1) == 0, "top clip");
    t.y = H - 4;
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, 1) == 0, "bottom clip");
    {
        int top = 0, bottom = 0, middle = 0;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                if (buf[y * STRIDE + x * 4] == 255) {
                    if (y < 4)
                        top++;
                    else if (y >= H - 4)
                        bottom++;
                    else
                        middle++;
                }
        CHECK(top > 0 && bottom > 0, "visible rows of clipped glyphs painted");
        CHECK(middle == 0, "clipped glyphs stay in their rows");
    }
}

/* More strings than the on-stack table still all draw. */
static void test_draw_many(void)
{
    enum { N = 70, W = N * 8, H = 8, STRIDE = W * 4 };
    static unsigned char buf[H * STRIDE];
    static OsdTextSpec ts[N];
    const OsdTextAtlas *atlas;
    int lx = 0, ly = 0;
    osd_text_cache_reset();
    memset(buf, 0, sizeof(buf));
    memset(ts, 0, sizeof(ts));
    for (int i = 0; i < N; i++) {
        ts[i].text = "#";
        ts[i].font_size = 8;
        ts[i].font_name = "builtin";
        ts[i].x = i * 8;
        ts[i].g = 255;
        ts[i].a = 1.f;
    }
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, ts, N) == 0, "70 strings");
    atlas = osd_text_atlas_acquire(8, "builtin");
    CHECK(find_cov(atlas, '#', 0, 7, 1, &lx, &ly), "solid #");
    for (int i = 0; i < N; i++)
        CHECK(buf[ly * STRIDE + (i * 8 + lx) * 4 + 1] == 255, "every string drawn");
    ts[N - 1].text = "\x01";
    CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, ts, N) == -1, "one bad string rejects the batch");
}

/* osd_text.h: an acquired atlas is NULL only on allocation failure, so a
 * program using many sizes still gets every one. */
static void test_many_sizes(void)
{
    const OsdTextAtlas *first;
    osd_text_cache_reset();
    first = osd_text_atlas_acquire(1, "builtin");
    CHECK(first != NULL, "first size");
    for (unsigned s = 2; s <= 40; s++) {
        const OsdTextAtlas *a = osd_text_atlas_acquire(s, "builtin");
        CHECK(a != NULL, "every distinct size gets an atlas");
        if (a)
            CHECK(a->cell == osd_text_cell(s), "atlas cell matches its size");
    }
    CHECK(osd_text_atlas_acquire(1, "builtin") == first, "earlier atlas stays cached and stable");
    CHECK(osd_text_atlas_acquire(40, "builtin") == osd_text_atlas_acquire(40, NULL),
          "NULL font name is the builtin atlas");
    CHECK(osd_text_atlas_rasters() == 40, "each size rasterized once");
    {
        enum { W = 64, H = 64, STRIDE = W * 4 };
        unsigned char buf[H * STRIDE];
        OsdTextSpec t;
        int lit = 0;
        memset(buf, 0, sizeof(buf));
        memset(&t, 0, sizeof(t));
        t.text = "#";
        t.font_size = 41;
        t.font_name = "builtin";
        t.r = 255;
        t.a = 1.f;
        CHECK(osd_text_draw_rgba(buf, W, H, STRIDE, &t, 1) == 0, "draw at a 41st size");
        for (int i = 0; i < H * STRIDE; i += 4)
            lit += buf[i] == 255;
        CHECK(lit > 0, "41st size paints");
    }
    osd_text_cache_reset();
    CHECK(osd_text_atlas_rasters() == 0, "reset clears the cache");
}

/* A font request always yields an atlas at the requested size: FreeType when the
 * name resolves to a usable face, else the built-in glyphs. */
static void test_font_fallbacks(void)
{
    char path[] = "/tmp/osd-text-notafont-XXXXXX";
    int fd = mkstemp(path);
    OsdTextAtlas a;
    int iw = 0, ih = 0;
    CHECK(fd >= 0, "temp file");
    if (fd >= 0) {
        CHECK(write(fd, "not a font\n", 11) == 11, "write temp file");
        close(fd);
        CHECK(osd_text_atlas_build(12, path, &a) == 0, "non-font file builds");
        CHECK(a.raster == 0 && a.cell == 12, "non-font file falls back to builtin");
        osd_text_atlas_free(&a);
        unlink(path);
    }
    CHECK(osd_text_atlas_build(12, "/nonexistent/dir/font.ttf", &a) == 0, "missing file builds");
    CHECK(a.raster == 0 && a.cell == 12, "missing file falls back to builtin");
    osd_text_atlas_free(&a);
    static const char *names[] = {"NoSuchMono349", "NoSuchSerif349", "Monospace", "sans-serif",
                                  "Serif:bold"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        CHECK(osd_text_atlas_build(14, names[i], &a) == 0, names[i]);
        CHECK(a.cell == 14, "font request honors the size");
        CHECK(osd_text_glyph_ink(&a, 'H', &iw, &ih) == 1 && ih > 0, "font request has ink");
        osd_text_atlas_free(&a);
    }
}

#define ACQUIRE_THREADS 8

struct acquire_job {
    pthread_barrier_t *start;
    const OsdTextAtlas *atlas;
};

static void *acquire_thread(void *data)
{
    struct acquire_job *job = data;
    pthread_barrier_wait(job->start);
    job->atlas = osd_text_atlas_acquire(24, "Serif");
    return NULL;
}

/* A pipeline draws each stream on its own thread, and all of them share the cache.
 * The first request for a font must give every thread the same finished atlas. */
static void test_concurrent_acquire(void)
{
    for (int round = 0; round < 200 && !g_fail; round++) {
        pthread_t threads[ACQUIRE_THREADS];
        struct acquire_job jobs[ACQUIRE_THREADS];
        pthread_barrier_t start;
        int iw = 0, ih = 0;
        osd_text_cache_reset();
        pthread_barrier_init(&start, NULL, ACQUIRE_THREADS);
        for (int i = 0; i < ACQUIRE_THREADS; i++) {
            jobs[i].start = &start;
            jobs[i].atlas = NULL;
            if (pthread_create(&threads[i], NULL, acquire_thread, &jobs[i]) != 0) {
                fprintf(stderr, "FAIL: cannot start a thread\n");
                exit(1);
            }
        }
        for (int i = 0; i < ACQUIRE_THREADS; i++)
            pthread_join(threads[i], NULL);
        pthread_barrier_destroy(&start);
        CHECK(jobs[0].atlas != NULL, "concurrent request returns an atlas");
        for (int i = 1; i < ACQUIRE_THREADS; i++)
            CHECK(jobs[i].atlas == jobs[0].atlas, "threads share one atlas");
        CHECK(osd_text_atlas_rasters() == 1, "one font and size is drawn once");
        CHECK(osd_text_glyph_ink(jobs[0].atlas, 'H', &iw, &ih) == 1, "shared atlas has ink");
    }
    osd_text_cache_reset();
}

int main(void)
{
    test_sizes();
    test_draw();
    test_reuse();
    test_builtin_grid();
    test_bounds_and_layout_api();
    test_draw_background_and_clip();
    test_draw_many();
    test_many_sizes();
    test_font_fallbacks();
    test_concurrent_acquire();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("osd_text: all checks passed\n");
    return 0;
}
