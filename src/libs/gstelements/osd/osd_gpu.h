/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_GPU_H
#define OSD_GPU_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OsdGpuRect {
    int x0, y0, x1, y1;
    unsigned border_width;
    unsigned r, g, b;
    float a;
    int has_fill;
    unsigned fr, fg, fb;
    float fa;
    float rotation_angle;
} OsdGpuRect;

typedef struct OsdGpuText {
    int x, y;
    const char *text;
    unsigned font_size;
    unsigned r, g, b;
    float a;
    int has_bg;
    unsigned br, bg, bb;
    float ba;
} OsdGpuText;

int osd_gpu_available(void);
/* Packed or strided RGBA8888 host buffer. Returns 0 on success.
 * rects/n may be empty when only texts are drawn. */
int osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                      const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt);

#ifdef __cplusplus
}
#endif
#endif
