#include "custom_tiler_layout.h"

#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;

static void expect(int cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", msg);
        g_fail++;
    }
}

static int near(float a, float b)
{
    return fabsf(a - b) < 0.0001f;
}

static void expect_default(uint32_t n, uint32_t id, float x, float y, float w, float h)
{
    CustomTile tiles[4];
    char msg[128];
    memset(tiles, 0, sizeof(tiles));
    custom_tiler_default_tiles(n, tiles);
    snprintf(msg, sizeof(msg), "default n=%u id=%u", n, id);
    expect(tiles[id].sourceId == id, msg);
    expect(near(tiles[id].x, x) && near(tiles[id].y, y) && near(tiles[id].width, w) &&
               near(tiles[id].height, h),
           msg);
}

static void expect_reject(const char *spec, uint32_t nsrc, const char *needle)
{
    CustomTile *tiles = NULL;
    uint32_t len = 99;
    char err[256];
    int st = custom_tiler_parse_gap(spec, nsrc, 1280, 720, &tiles, &len, err, sizeof(err));
    expect(st != 0 && tiles == NULL && len == 0, spec);
    expect(strstr(err, needle) != NULL, err[0] ? err : spec);
}

static void expect_ok(const char *spec, uint32_t nsrc)
{
    CustomTile *tiles = NULL;
    uint32_t len = 0;
    char err[256];
    int st = custom_tiler_parse_gap(spec, nsrc, 1280, 720, &tiles, &len, err, sizeof(err));
    expect(st == 0 && tiles != NULL && len >= 1, spec);
    g_free(tiles);
}

int main(void)
{
    int ox, oy, tw, th;
    CustomTile quarter = {.sourceId = 0, .x = 0.f, .y = 0.f, .width = 0.5f, .height = 0.5f};
    expect(custom_tiler_tile_pixels(&quarter, 1280, 720, &ox, &oy, &tw, &th), "quarter pixels");
    expect(ox == 0 && oy == 0 && tw == 640 && th == 360, "quarter 640x360");

    expect_default(1, 0, 0.f, 0.f, 1.f, 1.f);
    expect_default(2, 0, 0.f, 0.f, 1.f, 1.f);
    expect_default(2, 1, 0.f, 0.f, 1.f, 1.f);
    expect_default(3, 0, 0.f, 0.f, 0.66f, 1.f);
    expect_default(3, 1, 0.66f, 0.f, 0.34f, 0.50f);
    expect_default(3, 2, 0.66f, 0.50f, 0.34f, 0.50f);
    expect_default(4, 3, 0.33f, 0.33f, 0.33f, 0.33f);

    expect_ok("0:0:0:0.5:0.5", 1);
    expect_ok("0:0:0:0.5:1,1:0.5:0:0.5:0.5", 2);
    expect_reject("", 1, "empty");
    expect_reject("nope", 1, "id:x:y:w:h");
    expect_reject("0:0:0:0:1", 1, "zero");
    expect_reject("0:-0.1:0:0.5:0.5", 1, "out of range");
    expect_reject("0:0:0:1.2:0.5", 1, "out of range");
    expect_reject("0:0:0:1:1", 1, "covers");
    expect_reject("9:0:0:0.2:0.2", 1, "not in the pipeline");
    expect_reject("0:0:0:0.2:0.2,0:0.5:0:0.2:0.2", 2, "duplicate");
    expect_reject("0:0:0:0.6:0.6,1:0.2:0.2:0.6:0.6", 2, "overlap");
    expect_reject("0:0:0:0.5:0.5,1:0.5:0:0.5:0.5", 1, "more tiles");
    expect_reject("0:nan:0:0.5:0.5", 1, "out of range");

    if (g_fail) {
        fprintf(stderr, "LAYOUT_FAIL %d\n", g_fail);
        return 1;
    }
    printf("LAYOUT_TESTS_OK\n");
    return 0;
}
