#ifndef CUSTOM_TILER_LAYOUT_H
#define CUSTOM_TILER_LAYOUT_H

#include "nvdstilerconfig.h"

#include <stddef.h>
#include <stdint.h>

/* Pixel rectangle the tiler draws for one normalized tile on a canvas.
 * Rounding matches nvmultistreamtiler's custom-tile-config path. */
int custom_tiler_tile_pixels(const CustomTile *tile, uint32_t canvas_w, uint32_t canvas_h,
                             int *ox, int *oy, int *tw, int *th);

/* Historical no-option layout. n tiles are written; callers zero the array first. */
void custom_tiler_default_tiles(uint32_t n, CustomTile *tiles);

/* Opt-in gap layout. spec is "id:x:y:w:h,..." with normalized coordinates on
 * canvas_w x canvas_h. Rejects a bad token, a non-finite or out-of-range
 * value, zero area, an unknown or duplicate source, overlap, integer
 * overflow, and a union that covers every canvas pixel. On success *out is
 * g_malloc'd and the complement is nonempty. */
int custom_tiler_parse_gap(const char *spec, uint32_t num_sources, uint32_t canvas_w,
                           uint32_t canvas_h, CustomTile **out, uint32_t *out_n, char *err,
                           size_t err_len);

#endif
