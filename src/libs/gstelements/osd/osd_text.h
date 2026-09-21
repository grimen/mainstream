/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_TEXT_H
#define OSD_TEXT_H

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

typedef struct OsdTextSpec {
    int x, y;
    const char *text;
    unsigned font_size;
    unsigned r, g, b;
    float a;
    int has_bg;
    unsigned br, bg, bb;
    float ba;
} OsdTextSpec;

typedef struct OsdTextBlit {
    int dst_x, dst_y;
    int src_x, src_y;
    int src_w, src_h;
    int dst_w, dst_h;
    unsigned r, g, b;
    float a;
} OsdTextBlit;

int osd_text_cell(unsigned font_size);
int osd_text_glyph_src(unsigned char ch, int *sx, int *sy);
void osd_text_atlas_a8(unsigned char *dst, int *width, int *height);
int osd_text_nchars(const char *text);
void osd_text_bounds(const OsdTextSpec *t, int *x0, int *y0, int *x1, int *y1);
int osd_text_layout(const OsdTextSpec *t, OsdTextBlit *out, int cap);

#ifdef __cplusplus
}
#endif
#endif
