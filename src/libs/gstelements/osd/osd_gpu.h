/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_GPU_H
#define OSD_GPU_H

#include <stdint.h>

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
    /* NULL or "builtin" selects the scaled bitmap atlas. */
    const char *font_name;
} OsdGpuText;

typedef struct OsdGpuXferStats {
    uint64_t atlas_h2d_bytes;
    uint64_t frame_h2d_bytes;
    uint64_t frame_d2h_bytes;
    uint64_t atlas_uploads;
} OsdGpuXferStats;

int osd_gpu_available(void);
/* Packed or strided RGBA8888 host buffer. Returns 0 on success.
 * rects/n may be empty when only texts are drawn.
 * Copies the whole frame to the device and back; those bytes land in
 * frame_h2d_bytes / frame_d2h_bytes. */
int osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                      const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt);
/* RGBA is already on device. pitch is the byte stride (multiple of 4).
 * Does not H2D or D2H the frame. Uploads a glyph atlas once per font/size/device. */
int osd_gpu_draw_rgba_device(unsigned char *dev_rgba, int w, int h, int pitch, int gpu_id,
                             const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt);
void osd_gpu_xfer_stats(OsdGpuXferStats *out);
/* Zeros transfer counters and drops device-resident atlases. */
void osd_gpu_xfer_reset(void);

#ifdef __cplusplus
}
#endif
#endif
