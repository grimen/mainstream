/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "osd_gpu_shapes.h"
#include "osd_shape_geometry.h"

#include <math.h>

__device__ static void blend_shape(unsigned char *px, OsdGpuColor color)
{
    unsigned a = color.a;
    const unsigned src[] = {color.r, color.g, color.b, 255};
    for (unsigned i = 0; i < 4; i++)
        px[i] = (unsigned char)((px[i] * (255 - a) + src[i] * a) / 255);
}

__global__ static void draw_shape(unsigned char *dev, int pitch, int x0, int y0, int x1, int y1,
                                  OsdGpuShape shape, OsdStroke stroke)
{
    int x = x0 + blockIdx.x * blockDim.x + threadIdx.x;
    int y = y0 + blockIdx.y * blockDim.y + threadIdx.y;
    if (x > x1 || y > y1)
        return;
    unsigned char *px = dev + (size_t)y * (size_t)pitch + (size_t)x * 4;
    if (shape.is_circle) {
        const auto &circle = shape.geometry.circle;
        double dx = x - circle.x, dy = y - circle.y;
        double distance = sqrt(dx * dx + dy * dy);
        if (fabs(distance - circle.radius) <= circle.width / 2.0)
            blend_shape(px, shape.color);
        if (shape.fill.a && distance <= circle.radius - 1.0)
            blend_shape(px, shape.fill);
    }
    else if (osd_stroke_covers(stroke, x, y)) {
        blend_shape(px, shape.color);
    }
}

hipError_t osd_gpu_draw_shape(unsigned char *dev, int w, int h, int pitch, const OsdGpuShape *shape,
                              hipStream_t stream)
{
    double left, top, right, bottom;
    OsdStroke stroke{};
    if (shape->is_circle) {
        const auto &circle = shape->geometry.circle;
        double reach = circle.radius + circle.width / 2.0;
        left = circle.x - reach;
        top = circle.y - reach;
        right = circle.x + reach;
        bottom = circle.y + reach;
    }
    else {
        const auto &segment = shape->geometry.segment;
        stroke = osd_stroke(segment.x0, segment.y0, segment.x1, segment.y1, segment.width);
        if (segment.width <= 0 || stroke.length_squared <= 0)
            return hipSuccess;
        double half = segment.width / 2.0;
        left = fmin(segment.x0, segment.x1) - half;
        top = fmin(segment.y0, segment.y1) - half;
        right = fmax(segment.x0, segment.x1) + half;
        bottom = fmax(segment.y0, segment.y1) + half;
    }
    if (right < 0 || bottom < 0 || left >= w || top >= h)
        return hipSuccess;
    int x0 = (int)fmax(0, floor(left)), y0 = (int)fmax(0, floor(top));
    int x1 = (int)fmin(w - 1, ceil(right)), y1 = (int)fmin(h - 1, ceil(bottom));
    dim3 block(16, 16);
    dim3 grid((unsigned)(x1 - x0 + 16) / 16, (unsigned)(y1 - y0 + 16) / 16);
    draw_shape<<<grid, block, 0, stream>>>(dev, pitch, x0, y0, x1, y1, *shape, stroke);
    return hipGetLastError();
}

__global__ static void sample_blur(const unsigned char *dev, int w, int h, int pitch,
                                   const OsdGpuBlur blur, float width, float height, uint32_t *out)
{
    __shared__ uchar4 samples[OSD_BLUR_GRID][OSD_BLUR_GRID];
    int lane = threadIdx.x;
    for (int i = lane; i < OSD_BLUR_GRID * OSD_BLUR_GRID; i += blockDim.x) {
        int x = i % OSD_BLUR_GRID, y = i / OSD_BLUR_GRID;
        int sx = (int)fminf(w - 1, fmaxf(0, x * (width / OSD_BLUR_GRID) + 0.5f + blur.left));
        int sy = (int)fminf(h - 1, fmaxf(0, y * (height / OSD_BLUR_GRID) + 0.5f + blur.top));
        samples[y][x] = reinterpret_cast<const uchar4 *>(dev + (size_t)sy * pitch)[sx];
    }
    __syncthreads();
    for (int i = lane; i < OSD_BLUR_GRID * OSD_BLUR_GRID; i += blockDim.x) {
        int x = i % OSD_BLUR_GRID, y = i / OSD_BLUR_GRID;
        unsigned r = 0, g = 0, b = 0, n = 0;
        for (int iy = max(0, y - OSD_BLUR_KERNEL / 2);
             iy <= min(OSD_BLUR_GRID - 1, y + OSD_BLUR_KERNEL / 2); iy++) {
            for (int ix = max(0, x - OSD_BLUR_KERNEL / 2);
                 ix <= min(OSD_BLUR_GRID - 1, x + OSD_BLUR_KERNEL / 2); ix++) {
                uchar4 pixel = samples[iy][ix];
                r += pixel.x;
                g += pixel.y;
                b += pixel.z;
                n++;
            }
        }
        out[i] = (r / n) | ((g / n) << 8) | ((b / n) << 16) | (UINT32_C(255) << 24);
    }
}

__global__ static void apply_blur(unsigned char *dev, int pitch, const OsdGpuBlur blur, float width,
                                  float height, const uint32_t *grid, int x0, int y0, int x1,
                                  int y1)
{
    int x = x0 + blockIdx.x * blockDim.x + threadIdx.x;
    int y = y0 + blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= x1 || y >= y1)
        return;
    int gx = (int)(((float)x - (float)blur.left) / width * OSD_BLUR_GRID);
    int gy = (int)(((float)y - (float)blur.top) / height * OSD_BLUR_GRID);
    if (gx >= OSD_BLUR_GRID || gy >= OSD_BLUR_GRID)
        return;
    if (blur.mask_rows[gy] & (UINT32_C(1) << gx)) {
        uint32_t pixel = grid[gy * OSD_BLUR_GRID + gx];
        reinterpret_cast<uchar4 *>(dev + (size_t)y * pitch)[x] =
            make_uchar4(pixel, pixel >> 8, pixel >> 16, 255);
    }
}

hipError_t osd_gpu_draw_blur(unsigned char *dev, int w, int h, int pitch, const OsdGpuBlur *blur,
                             uint32_t *scratch, hipStream_t stream)
{
    int x0 = max(0, blur->left), y0 = max(0, blur->top);
    int x1 = min(w, blur->right), y1 = min(h, blur->bottom);
    float width = (float)((int64_t)blur->right - blur->left);
    float height = (float)((int64_t)blur->bottom - blur->top);
    if (x0 >= x1 || y0 >= y1 || width < 3 || height < 3)
        return hipSuccess;
    sample_blur<<<1, 256, 0, stream>>>(dev, w, h, pitch, *blur, width, height, scratch);
    hipError_t rc = hipGetLastError();
    if (rc != hipSuccess)
        return rc;
    dim3 block(16, 16);
    dim3 grid((unsigned)(x1 - x0 + 15) / 16, (unsigned)(y1 - y0 + 15) / 16);
    apply_blur<<<grid, block, 0, stream>>>(dev, pitch, *blur, width, height, scratch, x0, y0, x1,
                                           y1);
    return hipGetLastError();
}
