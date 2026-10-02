/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "osd_gpu_text.h"

#include <stdint.h>

__global__ void osd_blit_glyphs_kernel(uchar4 *dst, int dw, int dh, int stride,
                                       const uint8_t *atlas, int aw, int ah,
                                       const OsdTextBlit *blits, int n)
{
    int i = (int)blockIdx.z;
    if (i < 0 || i >= n)
        return;
    OsdTextBlit b = blits[i];
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= b.dst_w || y >= b.dst_h)
        return;
    int dx = b.dst_x + x;
    int dy = b.dst_y + y;
    if (dx < 0 || dy < 0 || dx >= dw || dy >= dh)
        return;
    int sx = b.src_x;
    int sy = b.src_y;
    if (b.dst_w > 0)
        sx += x * b.src_w / b.dst_w;
    if (b.dst_h > 0)
        sy += y * b.src_h / b.dst_h;
    if (sx < 0 || sy < 0 || sx >= aw || sy >= ah)
        return;
    uint8_t cov = atlas[sy * aw + sx];
    if (cov == 0)
        return;
    float fa = b.a * ((float)cov / 255.0f);
    float ia = 1.0f - fa;
    uchar4 *px = &dst[dy * stride + dx];
    px->x = (unsigned char)((float)px->x * ia + (float)b.r * fa);
    px->y = (unsigned char)((float)px->y * ia + (float)b.g * fa);
    px->z = (unsigned char)((float)px->z * ia + (float)b.b * fa);
}

void osd_gpu_blit_glyphs(unsigned char *dev_rgba, int w, int h, int pitch,
                         const unsigned char *dev_atlas, int atlas_w, int atlas_h,
                         const OsdTextBlit *dev_blits, int nblits, int max_dst_w, int max_dst_h,
                         hipStream_t stream)
{
    if (!dev_rgba || !dev_atlas || !dev_blits || nblits <= 0 || w <= 0 || h <= 0)
        return;
    if (max_dst_w < 1)
        max_dst_w = 1;
    if (max_dst_h < 1)
        max_dst_h = 1;
    dim3 block(16, 16, 1);
    dim3 grid((unsigned)(max_dst_w + 15) / 16, (unsigned)(max_dst_h + 15) / 16, (unsigned)nblits);
    osd_blit_glyphs_kernel<<<grid, block, 0, stream>>>(
        (uchar4 *)dev_rgba, w, h, pitch / (int)sizeof(uchar4), (const uint8_t *)dev_atlas, atlas_w,
        atlas_h, dev_blits, nblits);
}
