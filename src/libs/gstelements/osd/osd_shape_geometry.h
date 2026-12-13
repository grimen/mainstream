/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_SHAPE_GEOMETRY_H
#define OSD_SHAPE_GEOMETRY_H

#define OSD_BLUR_GRID 32
#define OSD_BLUR_KERNEL 7

#ifdef __HIPCC__
#define OSD_SHAPE_INLINE static __host__ __device__ inline
#else
#define OSD_SHAPE_INLINE static inline
#endif

typedef struct {
    double x, y;
    double vx, vy;
    double length_squared;
    double max_cross_squared;
} OsdStroke;

OSD_SHAPE_INLINE OsdStroke osd_stroke(double x0, double y0, double x1, double y1, double width)
{
    double vx = x1 - x0;
    double vy = y1 - y0;
    double length_squared = vx * vx + vy * vy;
    double half = width / 2.0;
    OsdStroke stroke = {x0, y0, vx, vy, length_squared, half * half * length_squared};
    return stroke;
}

OSD_SHAPE_INLINE int osd_stroke_covers(OsdStroke stroke, double x, double y)
{
    double px = x - stroke.x, py = y - stroke.y;
    double t = px * stroke.vx + py * stroke.vy;
    double cross = px * stroke.vy - py * stroke.vx;
    return t >= 0 && t <= stroke.length_squared && cross * cross <= stroke.max_cross_squared;
}

#undef OSD_SHAPE_INLINE
#endif
