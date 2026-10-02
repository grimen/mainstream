#include "custom_tiler_layout.h"

#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int custom_tiler_tile_pixels(const CustomTile *tile, uint32_t canvas_w, uint32_t canvas_h,
                             int *ox, int *oy, int *tw, int *th)
{
    double oxd, oyd, twd, thd;
    if (!tile || !ox || !oy || !tw || !th || canvas_w < 1 || canvas_h < 1)
        return 0;
    if (!isfinite(tile->x) || !isfinite(tile->y) || !isfinite(tile->width) ||
        !isfinite(tile->height))
        return 0;
    if (tile->x < 0.f || tile->y < 0.f || tile->width <= 0.f || tile->height <= 0.f)
        return 0;
    if ((double)tile->x + (double)tile->width > 1.001 ||
        (double)tile->y + (double)tile->height > 1.001)
        return 0;
    oxd = (double)tile->x * (double)canvas_w;
    oyd = (double)tile->y * (double)canvas_h;
    twd = (double)tile->width * (double)canvas_w;
    thd = (double)tile->height * (double)canvas_h;
    if (oxd > 2147483647.0 || oyd > 2147483647.0 || twd > 2147483647.0 || thd > 2147483647.0)
        return 0;
    *ox = (int)(oxd + 0.5);
    *oy = (int)(oyd + 0.5);
    *tw = (int)(twd + 0.5);
    *th = (int)(thd + 0.5);
    if (*ox < 0 || *oy < 0 || *tw < 1 || *th < 1)
        return 0;
    if ((uint32_t)*ox > canvas_w || (uint32_t)*oy > canvas_h)
        return 0;
    if ((uint32_t)(*ox + *tw) > canvas_w)
        *tw = (int)canvas_w - *ox;
    if ((uint32_t)(*oy + *th) > canvas_h)
        *th = (int)canvas_h - *oy;
    return *tw >= 1 && *th >= 1;
}

void custom_tiler_default_tiles(uint32_t n, CustomTile *tiles)
{
    if (!tiles || n == 0)
        return;
    if (n >= 1) {
        tiles[0].sourceId = 0;
        tiles[0].x = 0.00f;
        tiles[0].y = 0.00f;
        tiles[0].width = (n >= 3 ? 0.66f : 1.0f);
        tiles[0].height = 1.00f;
    }
    if (n >= 2) {
        tiles[1].sourceId = 1;
        tiles[1].x = (n >= 3 ? 0.66f : 0.00f);
        tiles[1].y = 0.00f;
        tiles[1].width = (n >= 3 ? 0.34f : 1.0f - tiles[0].x);
        tiles[1].height = (n >= 3 ? 0.50f : 1.0f);
    }
    if (n >= 3) {
        tiles[2].sourceId = 2;
        tiles[2].x = 0.66f;
        tiles[2].y = 0.50f;
        tiles[2].width = 0.34f;
        tiles[2].height = 0.50f;
    }
    if (n >= 4) {
        tiles[3].sourceId = 3;
        tiles[3].x = 0.33f;
        tiles[3].y = 0.33f;
        tiles[3].width = 0.33f;
        tiles[3].height = 0.33f;
    }
}

static void set_err(char *err, size_t err_len, const char *msg)
{
    if (!err || err_len == 0)
        return;
    snprintf(err, err_len, "%s", msg);
}

int custom_tiler_parse_gap(const char *spec, uint32_t num_sources, uint32_t canvas_w,
                           uint32_t canvas_h, CustomTile **out, uint32_t *out_n, char *err,
                           size_t err_len)
{
    gchar **parts;
    uint32_t n = 0, i;
    CustomTile *tiles;
    size_t cells;
    uint8_t *mask;
    uint32_t uncovered = 0;
    if (out)
        *out = NULL;
    if (out_n)
        *out_n = 0;
    if (!spec || !spec[0] || !out || !out_n || num_sources < 1 || canvas_w < 1 || canvas_h < 1) {
        set_err(err, err_len, "tiles spec is empty");
        return 1;
    }
    if (canvas_h != 0 && canvas_w > (SIZE_MAX / canvas_h)) {
        set_err(err, err_len, "canvas size overflows");
        return 1;
    }
    parts = g_strsplit(spec, ",", -1);
    if (!parts || !parts[0] || !parts[0][0]) {
        g_strfreev(parts);
        set_err(err, err_len, "tiles spec is empty");
        return 1;
    }
    for (gchar **p = parts; *p; p++) {
        if (!(*p)[0]) {
            g_strfreev(parts);
            set_err(err, err_len, "empty tile token");
            return 1;
        }
        n++;
    }
    if (n > num_sources) {
        g_strfreev(parts);
        set_err(err, err_len, "more tiles than sources");
        return 1;
    }
    tiles = g_new0(CustomTile, n);
    for (i = 0; i < n; i++) {
        char *end = NULL;
        unsigned long id;
        float x, y, w, h;
        int ox, oy, tw, th;
        const char *tok = parts[i];
        id = strtoul(tok, &end, 10);
        if (end == tok || *end != ':')
            goto bad_token;
        x = strtof(end + 1, &end);
        if (*end != ':')
            goto bad_token;
        y = strtof(end + 1, &end);
        if (*end != ':')
            goto bad_token;
        w = strtof(end + 1, &end);
        if (*end != ':')
            goto bad_token;
        h = strtof(end + 1, &end);
        if (end == tok || *end != '\0')
            goto bad_token;
        tiles[i].sourceId = (uint32_t)id;
        tiles[i].x = x;
        tiles[i].y = y;
        tiles[i].width = w;
        tiles[i].height = h;
        if (id >= num_sources) {
            g_free(tiles);
            g_strfreev(parts);
            set_err(err, err_len, "source id is not in the pipeline");
            return 1;
        }
        for (uint32_t j = 0; j < i; j++) {
            if (tiles[j].sourceId == tiles[i].sourceId) {
                g_free(tiles);
                g_strfreev(parts);
                set_err(err, err_len, "duplicate source id");
                return 1;
            }
        }
        if (!custom_tiler_tile_pixels(&tiles[i], canvas_w, canvas_h, &ox, &oy, &tw, &th)) {
            g_free(tiles);
            g_strfreev(parts);
            set_err(err, err_len, "tile is out of range or has zero area");
            return 1;
        }
        continue;
    bad_token:
        g_free(tiles);
        g_strfreev(parts);
        set_err(err, err_len, "tile token must be id:x:y:w:h");
        return 1;
    }
    g_strfreev(parts);
    cells = (size_t)canvas_w * (size_t)canvas_h;
    mask = (uint8_t *)g_malloc0(cells);
    for (i = 0; i < n; i++) {
        int ox, oy, tw, th, yy, xx;
        if (!custom_tiler_tile_pixels(&tiles[i], canvas_w, canvas_h, &ox, &oy, &tw, &th)) {
            g_free(mask);
            g_free(tiles);
            set_err(err, err_len, "tile is out of range or has zero area");
            return 1;
        }
        for (yy = oy; yy < oy + th; yy++) {
            for (xx = ox; xx < ox + tw; xx++) {
                size_t at = (size_t)yy * canvas_w + (size_t)xx;
                if (mask[at]) {
                    g_free(mask);
                    g_free(tiles);
                    set_err(err, err_len, "tiles overlap");
                    return 1;
                }
                mask[at] = 1;
            }
        }
    }
    for (size_t c = 0; c < cells; c++) {
        if (!mask[c])
            uncovered++;
    }
    g_free(mask);
    if (uncovered == 0) {
        g_free(tiles);
        set_err(err, err_len, "layout covers the canvas");
        return 1;
    }
    *out = tiles;
    *out_n = n;
    set_err(err, err_len, "");
    return 0;
}
