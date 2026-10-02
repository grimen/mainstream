/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_TEXT_H
#define OSD_TEXT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSD_GLYPH_CELL 8
#define OSD_GLYPH_FIRST 32
#define OSD_GLYPH_COUNT 95
#define OSD_ATLAS_COLS 16
#define OSD_ATLAS_WIDTH (OSD_ATLAS_COLS * OSD_GLYPH_CELL)
#define OSD_ATLAS_ROWS ((OSD_GLYPH_COUNT + OSD_ATLAS_COLS - 1) / OSD_ATLAS_COLS)
#define OSD_ATLAS_HEIGHT (OSD_ATLAS_ROWS * OSD_GLYPH_CELL)
/* Requested sizes above this clamp so an atlas stays bounded. */
#define OSD_TEXT_MAX_CELL 128
#define OSD_TEXT_MAX_BLITS 1024

typedef struct OsdTextSpec {
    int x, y;
    const char *text;
    unsigned font_size;
    unsigned r, g, b;
    float a;
    int has_bg;
    unsigned br, bg, bb;
    float ba;
    /* NULL or "builtin": scaled 8x8 atlas. Otherwise FreeType when it resolves. */
    const char *font_name;
} OsdTextSpec;

typedef struct OsdTextBlit {
    int dst_x, dst_y;
    int src_x, src_y;
    int src_w, src_h;
    int dst_w, dst_h;
    unsigned r, g, b;
    float a;
} OsdTextBlit;

/* A8 atlas. Slot extent is `cell` (not a fixed 8). Caller owns `a8` from build. */
typedef struct OsdTextAtlas {
    unsigned font_size;
    int cell;
    int width;
    int height;
    int raster; /* 0 built-in bitmap, 1 FreeType */
    unsigned char *a8;
} OsdTextAtlas;

int osd_text_cell(unsigned font_size);
/* 0 if text is empty or every byte is ASCII 32..126. -1 if NULL or any other byte. */
int osd_text_validate(const char *text);
int osd_text_have_freetype(void);

int osd_text_atlas_build(unsigned font_size, const char *font_name, OsdTextAtlas *out);
void osd_text_atlas_free(OsdTextAtlas *atlas);
/* Cached atlas. Stable until osd_text_cache_reset. NULL on allocation failure. */
const OsdTextAtlas *osd_text_atlas_acquire(unsigned font_size, const char *font_name);
uint64_t osd_text_atlas_rasters(void);
void osd_text_cache_reset(void);

/* Tight nonzero box of one glyph inside its cell. 1 if ink, 0 if empty, -1 on error. */
int osd_text_glyph_ink(const OsdTextAtlas *atlas, unsigned char ch, int *ink_w, int *ink_h);

int osd_text_glyph_src(unsigned char ch, int *sx, int *sy);
void osd_text_atlas_a8(unsigned char *dst, int *width, int *height);
int osd_text_nchars(const char *text);
void osd_text_bounds(const OsdTextSpec *t, int *x0, int *y0, int *x1, int *y1);
/* Blits against `atlas`: src and dst extents are atlas->cell. -1 if unsupported. */
int osd_text_layout_atlas(const OsdTextAtlas *atlas, const OsdTextSpec *t, OsdTextBlit *out,
                          int cap);
int osd_text_layout(const OsdTextSpec *t, OsdTextBlit *out, int cap);

/* Clip and blend texts into host RGBA. -1 leaves the buffer unchanged. */
int osd_text_draw_rgba(unsigned char *rgba, int w, int h, int stride, const OsdTextSpec *texts,
                       int nt);

#ifdef __cplusplus
}
#endif
#endif
