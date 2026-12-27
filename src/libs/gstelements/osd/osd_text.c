/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Monospace glyph atlas. Built-in bitmaps are public-domain font8x8
 * (Marcel Sondaar / Daniel Hepper, CC0), LSB = leftmost, scaled to the
 * requested cell. FreeType is used when a named font actually resolves.
 */
#include "osd_text.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef OSD_HAVE_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif
#ifdef OSD_HAVE_FONTCONFIG
#include <fontconfig/fontconfig.h>
#endif

static const unsigned char k_font8x8[OSD_GLYPH_COUNT][OSD_GLYPH_CELL] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* 32 space */
    {0x18, 0x3C, 0x3C, 0x18, 0x18, 0x00, 0x18, 0x00}, /* ! */
    {0x36, 0x36, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* " */
    {0x36, 0x36, 0x7F, 0x36, 0x7F, 0x36, 0x36, 0x00}, /* # */
    {0x0C, 0x3E, 0x03, 0x1E, 0x30, 0x1F, 0x0C, 0x00}, /* $ */
    {0x00, 0x63, 0x33, 0x18, 0x0C, 0x66, 0x63, 0x00}, /* % */
    {0x1C, 0x36, 0x1C, 0x6E, 0x3B, 0x33, 0x6E, 0x00}, /* & */
    {0x06, 0x06, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ' */
    {0x18, 0x0C, 0x06, 0x06, 0x06, 0x0C, 0x18, 0x00}, /* ( */
    {0x06, 0x0C, 0x18, 0x18, 0x18, 0x0C, 0x06, 0x00}, /* ) */
    {0x00, 0x66, 0x3C, 0xFF, 0x3C, 0x66, 0x00, 0x00}, /* * */
    {0x00, 0x0C, 0x0C, 0x3F, 0x0C, 0x0C, 0x00, 0x00}, /* + */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C, 0x06}, /* , */
    {0x00, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x00, 0x00}, /* - */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C, 0x00}, /* . */
    {0x60, 0x30, 0x18, 0x0C, 0x06, 0x03, 0x01, 0x00}, /* / */
    {0x3E, 0x63, 0x73, 0x7B, 0x6F, 0x67, 0x3E, 0x00}, /* 0 */
    {0x0C, 0x0E, 0x0C, 0x0C, 0x0C, 0x0C, 0x3F, 0x00}, /* 1 */
    {0x1E, 0x33, 0x30, 0x1C, 0x06, 0x33, 0x3F, 0x00}, /* 2 */
    {0x1E, 0x33, 0x30, 0x1C, 0x30, 0x33, 0x1E, 0x00}, /* 3 */
    {0x38, 0x3C, 0x36, 0x33, 0x7F, 0x30, 0x78, 0x00}, /* 4 */
    {0x3F, 0x03, 0x1F, 0x30, 0x30, 0x33, 0x1E, 0x00}, /* 5 */
    {0x1C, 0x06, 0x03, 0x1F, 0x33, 0x33, 0x1E, 0x00}, /* 6 */
    {0x3F, 0x33, 0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x00}, /* 7 */
    {0x1E, 0x33, 0x33, 0x1E, 0x33, 0x33, 0x1E, 0x00}, /* 8 */
    {0x1E, 0x33, 0x33, 0x3E, 0x30, 0x18, 0x0E, 0x00}, /* 9 */
    {0x00, 0x0C, 0x0C, 0x00, 0x00, 0x0C, 0x0C, 0x00}, /* : */
    {0x00, 0x0C, 0x0C, 0x00, 0x00, 0x0C, 0x0C, 0x06}, /* ; */
    {0x18, 0x0C, 0x06, 0x03, 0x06, 0x0C, 0x18, 0x00}, /* < */
    {0x00, 0x00, 0x3F, 0x00, 0x00, 0x3F, 0x00, 0x00}, /* = */
    {0x06, 0x0C, 0x18, 0x30, 0x18, 0x0C, 0x06, 0x00}, /* > */
    {0x1E, 0x33, 0x30, 0x18, 0x0C, 0x00, 0x0C, 0x00}, /* ? */
    {0x3E, 0x63, 0x7B, 0x7B, 0x7B, 0x03, 0x1E, 0x00}, /* @ */
    {0x0C, 0x1E, 0x33, 0x33, 0x3F, 0x33, 0x33, 0x00}, /* A */
    {0x3F, 0x66, 0x66, 0x3E, 0x66, 0x66, 0x3F, 0x00}, /* B */
    {0x3C, 0x66, 0x03, 0x03, 0x03, 0x66, 0x3C, 0x00}, /* C */
    {0x1F, 0x36, 0x66, 0x66, 0x66, 0x36, 0x1F, 0x00}, /* D */
    {0x7F, 0x46, 0x16, 0x1E, 0x16, 0x46, 0x7F, 0x00}, /* E */
    {0x7F, 0x46, 0x16, 0x1E, 0x16, 0x06, 0x0F, 0x00}, /* F */
    {0x3C, 0x66, 0x03, 0x03, 0x73, 0x66, 0x7C, 0x00}, /* G */
    {0x33, 0x33, 0x33, 0x3F, 0x33, 0x33, 0x33, 0x00}, /* H */
    {0x1E, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x1E, 0x00}, /* I */
    {0x78, 0x30, 0x30, 0x30, 0x33, 0x33, 0x1E, 0x00}, /* J */
    {0x67, 0x66, 0x36, 0x1E, 0x36, 0x66, 0x67, 0x00}, /* K */
    {0x0F, 0x06, 0x06, 0x06, 0x46, 0x66, 0x7F, 0x00}, /* L */
    {0x63, 0x77, 0x7F, 0x6B, 0x63, 0x63, 0x63, 0x00}, /* M */
    {0x63, 0x67, 0x6F, 0x7B, 0x73, 0x63, 0x63, 0x00}, /* N */
    {0x1C, 0x36, 0x63, 0x63, 0x63, 0x36, 0x1C, 0x00}, /* O */
    {0x3F, 0x66, 0x66, 0x3E, 0x06, 0x06, 0x0F, 0x00}, /* P */
    {0x1E, 0x33, 0x33, 0x33, 0x3B, 0x1E, 0x38, 0x00}, /* Q */
    {0x3F, 0x66, 0x66, 0x3E, 0x36, 0x66, 0x67, 0x00}, /* R */
    {0x1E, 0x33, 0x07, 0x0E, 0x38, 0x33, 0x1E, 0x00}, /* S */
    {0x3F, 0x2D, 0x0C, 0x0C, 0x0C, 0x0C, 0x1E, 0x00}, /* T */
    {0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x3F, 0x00}, /* U */
    {0x33, 0x33, 0x33, 0x33, 0x33, 0x1E, 0x0C, 0x00}, /* V */
    {0x63, 0x63, 0x63, 0x6B, 0x7F, 0x77, 0x63, 0x00}, /* W */
    {0x63, 0x63, 0x36, 0x1C, 0x1C, 0x36, 0x63, 0x00}, /* X */
    {0x33, 0x33, 0x33, 0x1E, 0x0C, 0x0C, 0x1E, 0x00}, /* Y */
    {0x7F, 0x63, 0x31, 0x18, 0x4C, 0x66, 0x7F, 0x00}, /* Z */
    {0x1E, 0x06, 0x06, 0x06, 0x06, 0x06, 0x1E, 0x00}, /* [ */
    {0x03, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x40, 0x00}, /* \ */
    {0x1E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x1E, 0x00}, /* ] */
    {0x08, 0x1C, 0x36, 0x63, 0x00, 0x00, 0x00, 0x00}, /* ^ */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF}, /* _ */
    {0x0C, 0x0C, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ` */
    {0x00, 0x00, 0x1E, 0x30, 0x3E, 0x33, 0x6E, 0x00}, /* a */
    {0x07, 0x06, 0x06, 0x3E, 0x66, 0x66, 0x3B, 0x00}, /* b */
    {0x00, 0x00, 0x1E, 0x33, 0x03, 0x33, 0x1E, 0x00}, /* c */
    {0x38, 0x30, 0x30, 0x3e, 0x33, 0x33, 0x6E, 0x00}, /* d */
    {0x00, 0x00, 0x1E, 0x33, 0x3f, 0x03, 0x1E, 0x00}, /* e */
    {0x1C, 0x36, 0x06, 0x0f, 0x06, 0x06, 0x0F, 0x00}, /* f */
    {0x00, 0x00, 0x6E, 0x33, 0x33, 0x3E, 0x30, 0x1F}, /* g */
    {0x07, 0x06, 0x36, 0x6E, 0x66, 0x66, 0x67, 0x00}, /* h */
    {0x0C, 0x00, 0x0E, 0x0C, 0x0C, 0x0C, 0x1E, 0x00}, /* i */
    {0x30, 0x00, 0x30, 0x30, 0x30, 0x33, 0x33, 0x1E}, /* j */
    {0x07, 0x06, 0x66, 0x36, 0x1E, 0x36, 0x67, 0x00}, /* k */
    {0x0E, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x1E, 0x00}, /* l */
    {0x00, 0x00, 0x33, 0x7F, 0x7F, 0x6B, 0x63, 0x00}, /* m */
    {0x00, 0x00, 0x1F, 0x33, 0x33, 0x33, 0x33, 0x00}, /* n */
    {0x00, 0x00, 0x1E, 0x33, 0x33, 0x33, 0x1E, 0x00}, /* o */
    {0x00, 0x00, 0x3B, 0x66, 0x66, 0x3E, 0x06, 0x0F}, /* p */
    {0x00, 0x00, 0x6E, 0x33, 0x33, 0x3E, 0x30, 0x78}, /* q */
    {0x00, 0x00, 0x3B, 0x6E, 0x66, 0x06, 0x0F, 0x00}, /* r */
    {0x00, 0x00, 0x3E, 0x03, 0x1E, 0x30, 0x1F, 0x00}, /* s */
    {0x08, 0x0C, 0x3E, 0x0C, 0x0C, 0x2C, 0x18, 0x00}, /* t */
    {0x00, 0x00, 0x33, 0x33, 0x33, 0x33, 0x6E, 0x00}, /* u */
    {0x00, 0x00, 0x33, 0x33, 0x33, 0x1E, 0x0C, 0x00}, /* v */
    {0x00, 0x00, 0x63, 0x6B, 0x7F, 0x7F, 0x36, 0x00}, /* w */
    {0x00, 0x00, 0x63, 0x36, 0x1C, 0x36, 0x63, 0x00}, /* x */
    {0x00, 0x00, 0x33, 0x33, 0x33, 0x3E, 0x30, 0x1F}, /* y */
    {0x00, 0x00, 0x3F, 0x19, 0x0C, 0x26, 0x3F, 0x00}, /* z */
    {0x38, 0x0C, 0x0C, 0x07, 0x0C, 0x0C, 0x38, 0x00}, /* { */
    {0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x18, 0x00}, /* | */
    {0x07, 0x0C, 0x0C, 0x38, 0x0C, 0x0C, 0x07, 0x00}, /* } */
    {0x6E, 0x3B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ~ */
};

int osd_text_cell(unsigned font_size)
{
    if (font_size == 0)
        return OSD_GLYPH_CELL;
    if (font_size > OSD_TEXT_MAX_CELL)
        return OSD_TEXT_MAX_CELL;
    return (int)font_size;
}

int osd_text_validate(const char *text)
{
    const unsigned char *p;
    if (!text)
        return -1;
    for (p = (const unsigned char *)text; *p; p++) {
        if (*p < OSD_GLYPH_FIRST || *p >= OSD_GLYPH_FIRST + OSD_GLYPH_COUNT)
            return -1;
    }
    return 0;
}

int osd_text_glyph_src(unsigned char ch, int *sx, int *sy)
{
    if (ch < OSD_GLYPH_FIRST || ch >= OSD_GLYPH_FIRST + OSD_GLYPH_COUNT)
        ch = '?';
    int i = (int)ch - OSD_GLYPH_FIRST;
    if (sx)
        *sx = (i % OSD_ATLAS_COLS) * OSD_GLYPH_CELL;
    if (sy)
        *sy = (i / OSD_ATLAS_COLS) * OSD_GLYPH_CELL;
    return 1;
}

void osd_text_atlas_a8(unsigned char *dst, int *width, int *height)
{
    int w = OSD_ATLAS_WIDTH;
    int h = OSD_ATLAS_HEIGHT;
    if (width)
        *width = w;
    if (height)
        *height = h;
    if (!dst)
        return;
    memset(dst, 0, (size_t)w * (size_t)h);
    for (int i = 0; i < OSD_GLYPH_COUNT; i++) {
        int ox = (i % OSD_ATLAS_COLS) * OSD_GLYPH_CELL;
        int oy = (i / OSD_ATLAS_COLS) * OSD_GLYPH_CELL;
        for (int row = 0; row < OSD_GLYPH_CELL; row++) {
            unsigned char bits = k_font8x8[i][row];
            for (int col = 0; col < OSD_GLYPH_CELL; col++) {
                if (bits & (unsigned char)(1u << col))
                    dst[(oy + row) * w + (ox + col)] = 255;
            }
        }
    }
}

int osd_text_nchars(const char *text)
{
    if (!text)
        return 0;
    int n = 0;
    while (text[n] != '\0')
        n++;
    return n;
}

void osd_text_bounds(const OsdTextSpec *t, int *x0, int *y0, int *x1, int *y1)
{
    int cell = osd_text_cell(t ? t->font_size : 0);
    int n = t ? osd_text_nchars(t->text) : 0;
    int x = t ? t->x : 0;
    int y = t ? t->y : 0;
    if (x0)
        *x0 = x;
    if (y0)
        *y0 = y;
    if (x1)
        *x1 = x + n * cell;
    if (y1)
        *y1 = y + cell;
}

static void slot_origin(const OsdTextAtlas *atlas, unsigned char ch, int *sx, int *sy)
{
    int i = (int)ch - OSD_GLYPH_FIRST;
    *sx = (i % OSD_ATLAS_COLS) * atlas->cell;
    *sy = (i / OSD_ATLAS_COLS) * atlas->cell;
}

static void raster_builtin(OsdTextAtlas *atlas)
{
    int cell = atlas->cell;
    int w = atlas->width;
    memset(atlas->a8, 0, (size_t)w * (size_t)atlas->height);
    for (int i = 0; i < OSD_GLYPH_COUNT; i++) {
        int ox = (i % OSD_ATLAS_COLS) * cell;
        int oy = (i / OSD_ATLAS_COLS) * cell;
        for (int gy = 0; gy < cell; gy++) {
            int sy = gy * OSD_GLYPH_CELL / cell;
            unsigned char bits = k_font8x8[i][sy];
            for (int gx = 0; gx < cell; gx++) {
                int sx = gx * OSD_GLYPH_CELL / cell;
                if (bits & (unsigned char)(1u << sx))
                    atlas->a8[(oy + gy) * w + (ox + gx)] = 255;
            }
        }
    }
}

#ifdef OSD_HAVE_FREETYPE
static int cistrstr(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    const char *p;
    for (p = hay; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == n)
            return 1;
    }
    return 0;
}

#ifdef OSD_HAVE_FONTCONFIG
static int family_ok(const char *request, const char *family)
{
    if (!request || !family || !request[0] || !family[0])
        return 0;
    if (cistrstr(family, request) || cistrstr(request, family))
        return 1;
    if (cistrstr(request, "mono") && cistrstr(family, "mono"))
        return 1;
    if (cistrstr(request, "sans") && cistrstr(family, "sans"))
        return 1;
    if (cistrstr(request, "serif") && cistrstr(family, "serif") && !cistrstr(request, "sans"))
        return 1;
    return 0;
}
#endif

static int copy_path(char *out, size_t outlen, const char *path)
{
    if (!path || access(path, R_OK) != 0)
        return -1;
    snprintf(out, outlen, "%s", path);
    return 0;
}

static int hardcoded_font(const char *name, char *out, size_t outlen)
{
    const char *path = NULL;
    if (cistrstr(name, "mono"))
        path = "/usr/share/fonts/liberation/LiberationMono-Regular.ttf";
    else if (cistrstr(name, "sans"))
        path = "/usr/share/fonts/liberation/LiberationSans-Regular.ttf";
    else if (cistrstr(name, "serif"))
        path = "/usr/share/fonts/liberation/LiberationSerif-Regular.ttf";
    return copy_path(out, outlen, path);
}

static int resolve_font_file(const char *name, char *out, size_t outlen)
{
    if (strchr(name, '/') != NULL)
        return copy_path(out, outlen, name);
#ifdef OSD_HAVE_FONTCONFIG
    {
        FcPattern *pat = FcNameParse((const FcChar8 *)name);
        FcPattern *match = NULL;
        FcResult result = FcResultNoMatch;
        FcChar8 *file = NULL;
        FcChar8 *family = NULL;
        int rc = -1;
        if (pat && FcConfigSubstitute(NULL, pat, FcMatchPattern)) {
            FcDefaultSubstitute(pat);
            match = FcFontMatch(NULL, pat, &result);
        }
        if (match && FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch && file &&
            FcPatternGetString(match, FC_FAMILY, 0, &family) == FcResultMatch && family &&
            family_ok(name, (const char *)family)) {
            snprintf(out, outlen, "%s", (const char *)file);
            rc = 0;
        }
        if (match)
            FcPatternDestroy(match);
        if (pat)
            FcPatternDestroy(pat);
        if (rc == 0)
            return 0;
    }
#endif
    return hardcoded_font(name, out, outlen);
}

static FT_Library g_ft;
static int g_ft_ready;
static int g_ft_failed;

static int ft_ready(void)
{
    if (g_ft_ready)
        return 0;
    if (g_ft_failed)
        return -1;
    if (FT_Init_FreeType(&g_ft) != 0) {
        g_ft_failed = 1;
        return -1;
    }
    g_ft_ready = 1;
    return 0;
}

static int atlas_has_ink(const OsdTextAtlas *atlas)
{
    size_t n = (size_t)atlas->width * (size_t)atlas->height;
    for (size_t i = 0; i < n; i++) {
        if (atlas->a8[i])
            return 1;
    }
    return 0;
}

static int raster_freetype(OsdTextAtlas *atlas, const char *font_name)
{
    char path[512];
    FT_Face face = NULL;
    if (ft_ready() != 0)
        return -1;
    if (resolve_font_file(font_name, path, sizeof(path)) != 0)
        return -1;
    if (FT_New_Face(g_ft, path, 0, &face) != 0)
        return -1;
    if (FT_Set_Pixel_Sizes(face, 0, (FT_UInt)atlas->cell) != 0) {
        FT_Done_Face(face);
        return -1;
    }
    memset(atlas->a8, 0, (size_t)atlas->width * (size_t)atlas->height);
    for (int i = 0; i < OSD_GLYPH_COUNT; i++) {
        unsigned char ch = (unsigned char)(OSD_GLYPH_FIRST + i);
        FT_Bitmap *bm;
        int bw, bh, ox, oy, slot_x, slot_y;
        if (FT_Load_Char(face, ch, FT_LOAD_RENDER) != 0)
            continue;
        bm = &face->glyph->bitmap;
        if (bm->pixel_mode != FT_PIXEL_MODE_GRAY && bm->pixel_mode != FT_PIXEL_MODE_MONO)
            continue;
        if (!bm->buffer)
            continue;
        bw = (int)bm->width;
        bh = (int)bm->rows;
        ox = (atlas->cell - bw) / 2;
        oy = (atlas->cell - bh) / 2;
        slot_x = (i % OSD_ATLAS_COLS) * atlas->cell;
        slot_y = (i / OSD_ATLAS_COLS) * atlas->cell;
        for (int row = 0; row < bh; row++) {
            int dy = oy + row;
            const unsigned char *rowp;
            int pitch = bm->pitch;
            if (dy < 0 || dy >= atlas->cell)
                continue;
            if (pitch >= 0)
                rowp = bm->buffer + (size_t)row * (size_t)pitch;
            else
                rowp = bm->buffer + (size_t)(bh - 1 - row) * (size_t)(-pitch);
            for (int col = 0; col < bw; col++) {
                int dx = ox + col;
                unsigned char cov = 0;
                if (dx < 0 || dx >= atlas->cell)
                    continue;
                if (bm->pixel_mode == FT_PIXEL_MODE_GRAY) {
                    cov = rowp[col];
                }
                else {
                    unsigned char byte = rowp[col / 8];
                    cov = (byte & (unsigned char)(0x80u >> (col % 8))) ? 255 : 0;
                }
                if (cov)
                    atlas->a8[(slot_y + dy) * atlas->width + (slot_x + dx)] = cov;
            }
        }
    }
    FT_Done_Face(face);
    if (!atlas_has_ink(atlas))
        return -1;
    return 0;
}
#endif /* OSD_HAVE_FREETYPE */

int osd_text_have_freetype(void)
{
#ifdef OSD_HAVE_FREETYPE
    return ft_ready() == 0;
#else
    return 0;
#endif
}

static void font_key(char *dst, size_t n, const char *font_name)
{
    const char *s =
        (!font_name || !font_name[0] || strcmp(font_name, "builtin") == 0) ? "builtin" : font_name;
    snprintf(dst, n, "%s", s);
}

int osd_text_atlas_build(unsigned font_size, const char *font_name, OsdTextAtlas *out)
{
    int cell;
    int used_ft = 0;
    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    cell = osd_text_cell(font_size);
    out->font_size = font_size;
    out->cell = cell;
    out->width = OSD_ATLAS_COLS * cell;
    out->height = OSD_ATLAS_ROWS * cell;
    out->a8 = (unsigned char *)calloc((size_t)out->width * (size_t)out->height, 1);
    if (!out->a8)
        return -1;
#ifdef OSD_HAVE_FREETYPE
    if (font_name && font_name[0] && strcmp(font_name, "builtin") != 0) {
        if (raster_freetype(out, font_name) == 0)
            used_ft = 1;
    }
#else
    (void)font_name;
#endif
    if (!used_ft)
        raster_builtin(out);
    out->raster = used_ft;
    return 0;
}

void osd_text_atlas_free(OsdTextAtlas *atlas)
{
    if (!atlas)
        return;
    free(atlas->a8);
    memset(atlas, 0, sizeof(*atlas));
}

#define OSD_ATLAS_CACHE 32

struct OsdAtlasCacheEntry {
    int live;
    char key[160];
    unsigned font_size;
    uint64_t stamp;
    OsdTextAtlas atlas;
    struct OsdAtlasCacheEntry *next; /* overflow list only */
};

/* Fixed slots first. Further (font, size) pairs go to heap entries that are
 * never moved, so an acquired atlas stays valid until osd_text_cache_reset. */
static struct OsdAtlasCacheEntry g_cache[OSD_ATLAS_CACHE];
static struct OsdAtlasCacheEntry *g_overflow;
static uint64_t g_rasters;
static uint64_t g_cache_stamp;
/* Every stream's OSD element shares the cache. Held while an atlas is drawn, so no
 * thread sees an unfinished one. */
static pthread_mutex_t g_cache_lock = PTHREAD_MUTEX_INITIALIZER;

uint64_t osd_text_atlas_rasters(void)
{
    uint64_t n;
    pthread_mutex_lock(&g_cache_lock);
    n = g_rasters;
    pthread_mutex_unlock(&g_cache_lock);
    return n;
}

void osd_text_cache_reset(void)
{
    pthread_mutex_lock(&g_cache_lock);
    for (int i = 0; i < OSD_ATLAS_CACHE; i++) {
        if (g_cache[i].live)
            osd_text_atlas_free(&g_cache[i].atlas);
        memset(&g_cache[i], 0, sizeof(g_cache[i]));
    }
    while (g_overflow) {
        struct OsdAtlasCacheEntry *next = g_overflow->next;
        osd_text_atlas_free(&g_overflow->atlas);
        free(g_overflow);
        g_overflow = next;
    }
    g_rasters = 0;
    pthread_mutex_unlock(&g_cache_lock);
}

static const OsdTextAtlas *atlas_acquire_locked(unsigned font_size, const char *font_name)
{
    char key[160];
    struct OsdAtlasCacheEntry *entry = NULL;
    font_key(key, sizeof(key), font_name);
    for (int i = 0; i < OSD_ATLAS_CACHE; i++) {
        if (g_cache[i].live && g_cache[i].font_size == font_size &&
            strcmp(g_cache[i].key, key) == 0)
            return &g_cache[i].atlas;
        if (!g_cache[i].live && !entry)
            entry = &g_cache[i];
    }
    for (struct OsdAtlasCacheEntry *e = g_overflow; e; e = e->next) {
        if (e->font_size == font_size && strcmp(e->key, key) == 0)
            return &e->atlas;
    }
    if (!entry) {
        entry = (struct OsdAtlasCacheEntry *)calloc(1, sizeof(*entry));
        if (!entry)
            return NULL;
        if (osd_text_atlas_build(font_size, font_name, &entry->atlas) != 0) {
            free(entry);
            return NULL;
        }
        entry->next = g_overflow;
        g_overflow = entry;
    }
    else if (osd_text_atlas_build(font_size, font_name, &entry->atlas) != 0) {
        return NULL;
    }
    entry->live = 1;
    entry->font_size = font_size;
    entry->stamp = ++g_cache_stamp;
    snprintf(entry->key, sizeof(entry->key), "%s", key);
    g_rasters++;
    return &entry->atlas;
}

const OsdTextAtlas *osd_text_atlas_acquire(unsigned font_size, const char *font_name)
{
    const OsdTextAtlas *atlas;
    pthread_mutex_lock(&g_cache_lock);
    atlas = atlas_acquire_locked(font_size, font_name);
    pthread_mutex_unlock(&g_cache_lock);
    return atlas;
}

int osd_text_glyph_ink(const OsdTextAtlas *atlas, unsigned char ch, int *ink_w, int *ink_h)
{
    int sx = 0, sy = 0;
    int minx = 0, miny = 0, maxx = -1, maxy = -1;
    if (!atlas || !atlas->a8 || !ink_w || !ink_h || atlas->cell <= 0)
        return -1;
    if (ch < OSD_GLYPH_FIRST || ch >= OSD_GLYPH_FIRST + OSD_GLYPH_COUNT)
        return -1;
    slot_origin(atlas, ch, &sx, &sy);
    for (int y = 0; y < atlas->cell; y++) {
        for (int x = 0; x < atlas->cell; x++) {
            if (!atlas->a8[(sy + y) * atlas->width + (sx + x)])
                continue;
            if (maxx < 0) {
                minx = maxx = x;
                miny = maxy = y;
            }
            else {
                if (x < minx)
                    minx = x;
                if (x > maxx)
                    maxx = x;
                if (y > maxy)
                    maxy = y;
            }
        }
    }
    if (maxx < 0) {
        *ink_w = 0;
        *ink_h = 0;
        return 0;
    }
    *ink_w = maxx - minx + 1;
    *ink_h = maxy - miny + 1;
    return 1;
}

int osd_text_layout_atlas(const OsdTextAtlas *atlas, const OsdTextSpec *t, OsdTextBlit *out,
                          int cap)
{
    int n = 0;
    int pen_x;
    if (!atlas || !atlas->a8 || !t || !t->text || atlas->cell <= 0)
        return -1;
    if (osd_text_validate(t->text) != 0)
        return -1;
    if (t->a <= 0.f || cap <= 0)
        return 0;
    pen_x = t->x;
    for (const unsigned char *p = (const unsigned char *)t->text; *p; p++) {
        unsigned char ch = *p;
        int sx = 0, sy = 0;
        if (ch == ' ') {
            pen_x += atlas->cell;
            continue;
        }
        slot_origin(atlas, ch, &sx, &sy);
        if (n < cap) {
            if (out) {
                OsdTextBlit *b = &out[n];
                b->dst_x = pen_x;
                b->dst_y = t->y;
                b->src_x = sx;
                b->src_y = sy;
                b->src_w = atlas->cell;
                b->src_h = atlas->cell;
                b->dst_w = atlas->cell;
                b->dst_h = atlas->cell;
                b->r = t->r;
                b->g = t->g;
                b->b = t->b;
                b->a = t->a;
            }
            n++;
        }
        pen_x += atlas->cell;
    }
    return n;
}

int osd_text_layout(const OsdTextSpec *t, OsdTextBlit *out, int cap)
{
    const OsdTextAtlas *atlas;
    if (!t)
        return -1;
    atlas = osd_text_atlas_acquire(t->font_size, t->font_name);
    if (!atlas)
        return -1;
    return osd_text_layout_atlas(atlas, t, out, cap);
}

static void blend_channel(unsigned char *px, unsigned r, unsigned g, unsigned b, float fa)
{
    float ia;
    if (fa > 1.f)
        fa = 1.f;
    ia = 1.f - fa;
    px[0] = (unsigned char)((float)px[0] * ia + (float)r * fa);
    px[1] = (unsigned char)((float)px[1] * ia + (float)g * fa);
    px[2] = (unsigned char)((float)px[2] * ia + (float)b * fa);
}

static void blend_rect(unsigned char *rgba, int w, int h, int stride, int x0, int y0, int x1,
                       int y1, unsigned r, unsigned g, unsigned b, float a)
{
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > w)
        x1 = w;
    if (y1 > h)
        y1 = h;
    for (int y = y0; y < y1; y++) {
        unsigned char *row = rgba + (size_t)y * (size_t)stride;
        for (int x = x0; x < x1; x++)
            blend_channel(row + x * 4, r, g, b, a);
    }
}

int osd_text_draw_rgba(unsigned char *rgba, int w, int h, int stride, const OsdTextSpec *texts,
                       int nt)
{
    const OsdTextAtlas *atlases_store[64];
    const OsdTextAtlas **atlases = atlases_store;
    int heap = 0;
    int rc = 0;
    if (!rgba || w <= 0 || h <= 0 || stride < w * 4)
        return -1;
    if (nt < 0 || (nt > 0 && !texts))
        return -1;
    if (nt == 0)
        return 0;
    if (nt > 64) {
        atlases = (const OsdTextAtlas **)calloc((size_t)nt, sizeof(*atlases));
        if (!atlases)
            return -1;
        heap = 1;
    }
    for (int i = 0; i < nt; i++) {
        if (!texts[i].text || osd_text_validate(texts[i].text) != 0) {
            rc = -1;
            goto done;
        }
        atlases[i] = osd_text_atlas_acquire(texts[i].font_size, texts[i].font_name);
        if (!atlases[i]) {
            rc = -1;
            goto done;
        }
    }
    for (int i = 0; i < nt; i++) {
        const OsdTextSpec *t = &texts[i];
        OsdTextBlit blits[OSD_TEXT_MAX_BLITS];
        int n;
        if (t->has_bg && t->ba > 0.f) {
            int x0, y0, x1, y1;
            osd_text_bounds(t, &x0, &y0, &x1, &y1);
            blend_rect(rgba, w, h, stride, x0, y0, x1, y1, t->br, t->bg, t->bb, t->ba);
        }
        if (t->a <= 0.f)
            continue;
        n = osd_text_layout_atlas(atlases[i], t, blits, OSD_TEXT_MAX_BLITS);
        for (int bi = 0; bi < n; bi++) {
            const OsdTextBlit *b = &blits[bi];
            for (int y = 0; y < b->dst_h; y++) {
                int dy = b->dst_y + y;
                int sy;
                if (dy < 0 || dy >= h)
                    continue;
                sy = b->src_y;
                if (b->dst_h > 0)
                    sy += y * b->src_h / b->dst_h;
                for (int x = 0; x < b->dst_w; x++) {
                    int dx = b->dst_x + x;
                    int sx;
                    unsigned char cov;
                    if (dx < 0 || dx >= w)
                        continue;
                    sx = b->src_x;
                    if (b->dst_w > 0)
                        sx += x * b->src_w / b->dst_w;
                    cov = atlases[i]->a8[sy * atlases[i]->width + sx];
                    if (!cov)
                        continue;
                    blend_channel(rgba + (size_t)dy * (size_t)stride + (size_t)dx * 4, b->r, b->g,
                                  b->b, b->a * ((float)cov / 255.0f));
                }
            }
        }
    }
done:
    if (heap)
        free(atlases);
    return rc;
}
