/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host-side contract of the HIP OSD wrapper (osd_gpu.h) that holds with or
 * without a device: argument checks, empty work, text rejected before any
 * frame transfer, and failure leaving the frame unchanged so nvdsosd can fall
 * back to the CPU. Does not SKIP; device-only checks live in test_osd_gpu_text.
 */
#include "osd_gpu.h"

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

enum { W = 16, H = 8, STRIDE = W * 4 + 8 };

static int zero_stats(void)
{
    OsdGpuXferStats s;
    memset(&s, 0xff, sizeof(s));
    osd_gpu_xfer_stats(&s);
    return s.atlas_h2d_bytes == 0 && s.frame_h2d_bytes == 0 && s.frame_d2h_bytes == 0 &&
           s.atlas_uploads == 0;
}

int main(void)
{
    unsigned char buf[H * STRIDE];
    unsigned char saved[H * STRIDE];
    OsdGpuRect rect;
    OsdGpuText text;
    memset(buf, 7, sizeof(buf));
    memcpy(saved, buf, sizeof(buf));
    memset(&rect, 0, sizeof(rect));
    rect.x0 = 2;
    rect.y0 = 2;
    rect.x1 = 10;
    rect.y1 = 6;
    rect.border_width = 1;
    rect.r = 255;
    rect.a = 1.f;
    memset(&text, 0, sizeof(text));
    text.text = "ok";
    text.font_size = 8;
    text.a = 1.f;

    osd_gpu_xfer_reset();
    CHECK(zero_stats(), "reset clears transfer stats");
    osd_gpu_xfer_stats(NULL);

    CHECK(osd_gpu_draw_rgba(NULL, W, H, STRIDE, 0, &rect, 1, NULL, 0) == -1, "NULL frame");
    CHECK(osd_gpu_draw_rgba(buf, 0, H, STRIDE, 0, &rect, 1, NULL, 0) == -1, "zero width");
    CHECK(osd_gpu_draw_rgba(buf, W, -1, STRIDE, 0, &rect, 1, NULL, 0) == -1, "negative height");
    CHECK(osd_gpu_draw_rgba(buf, W, H, STRIDE, 0, NULL, 0, NULL, 0) == 0, "nothing to draw");
    CHECK(osd_gpu_draw_rgba(buf, W, H, STRIDE, 0, NULL, 3, NULL, -2) == 0,
          "no rect array and negative text count is nothing");
    CHECK(osd_gpu_draw_rgba(buf, W, H, STRIDE, 0, &rect, -1, &text, 0) == 0,
          "negative rect count is nothing");

    text.text = "\xC3\xA9";
    CHECK(osd_gpu_draw_rgba(buf, W, H, STRIDE, 0, &rect, 1, &text, 1) == -1, "non-ASCII text");
    text.text = NULL;
    CHECK(osd_gpu_draw_rgba(buf, W, H, STRIDE, 0, NULL, 0, &text, 1) == -1, "NULL text");
    CHECK(osd_gpu_draw_rgba(buf, W, H, STRIDE, 0, &rect, 1, NULL, 1) == -1,
          "text count without a text array");
    CHECK(memcmp(buf, saved, sizeof(buf)) == 0, "rejected draws leave the frame");
    CHECK(zero_stats(), "rejected draws transfer nothing");

    CHECK(osd_gpu_draw_rgba_device(NULL, W, H, W * 4, 0, &rect, 1, NULL, 0) == -1,
          "device: NULL frame");
    CHECK(osd_gpu_draw_rgba_device(buf, W, 0, W * 4, 0, &rect, 1, NULL, 0) == -1,
          "device: zero height");
    CHECK(osd_gpu_draw_rgba_device(buf, W, H, W * 4 - 4, 0, &rect, 1, NULL, 0) == -1,
          "device: pitch below a row");
    CHECK(osd_gpu_draw_rgba_device(buf, W, H, W * 4 + 2, 0, &rect, 1, NULL, 0) == -1,
          "device: pitch not whole pixels");
    CHECK(osd_gpu_draw_rgba_device(buf, W, H, W * 4, 0, NULL, -1, NULL, -1) == 0,
          "device: nothing to draw");
    text.text = "\x01";
    CHECK(osd_gpu_draw_rgba_device(buf, W, H, W * 4, 0, NULL, 0, &text, 1) == -1,
          "device: control character text");
    CHECK(memcmp(buf, saved, sizeof(buf)) == 0, "device rejections leave the buffer");

    if (!osd_gpu_available()) {
        text.text = "ok";
        CHECK(osd_gpu_draw_rgba(buf, W, H, STRIDE, 0, &rect, 1, &text, 1) == -1,
              "no device: draw reports failure");
        CHECK(memcmp(buf, saved, sizeof(buf)) == 0, "no device: frame unchanged for CPU fallback");
        CHECK(osd_gpu_draw_rgba(buf, W, H, W * 4, 0, &rect, 1, NULL, 0) == -1,
              "no device: packed frame also fails");
        CHECK(osd_gpu_draw_rgba_device(buf, W, H, W * 4, 0, &rect, 1, NULL, 0) == -1,
              "no device: device draw fails");
        CHECK(memcmp(buf, saved, sizeof(buf)) == 0, "no device: nothing written");
        CHECK(zero_stats(), "no device: nothing transferred");
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("osd_gpu_host: all checks passed\n");
    return 0;
}
