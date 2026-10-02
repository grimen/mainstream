/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Independent landmark oracle for nvdewarper (#353).
 *
 * Public inputs: NvDsSurfaceType names in nvds_dewarper_meta.h (source model
 * to destination model) and the standard camera projections those names
 * denote. Sample location is the integer destination pixel, the same
 * convention the perspective identity fixture documents (dst(x,y) samples
 * src(x,y) when both sides are pinhole with equal intrinsics).
 *
 * Intrinsics locked by the proj fixtures: 64x48, fx=fy=16, principal point
 * (31.5, 23.5), no rotation, no distortion, control=1 (pushbroom/cylinder
 * stay on the cylindrical model rather than collapsing at control 0).
 * This header does not call the dewarper implementation.
 */
#ifndef DEWARPER_ORACLE_H
#define DEWARPER_ORACLE_H

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nvds_dewarper_meta.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define GEO_W 64
#define GEO_H 48
#define GEO_FX 16.0
#define GEO_FY 16.0
#define GEO_CX 31.5
#define GEO_CY 23.5
/* Rounded 8-bit coordinate field: |round(sx) - sx| <= 0.5. */
#define GEO_TOL 0.75
/* Per-channel agreement of the CPU bilinear path and the HIP kernel. */
#define GEO_CPU_HIP_TOL 3

enum {
    GEO_PERSP = 1,
    GEO_FISH,
    GEO_EQUI,
    GEO_CYL,
    GEO_VCYL
};

typedef struct DewarpGeoCase {
    const char *name;
    const char *fixture;
    int projection;
    int x;
    int y;
    double min_delta;
} DewarpGeoCase;

static const DewarpGeoCase DEWARP_GEO_CASES[] = {
    {"PERSPECTIVE", "config_dewarper_proj_perspective.txt",
     NVDS_META_SURFACE_PERSPECTIVE_PERSPECTIVE, 8, 24, 0.0},
    {"FISHEYE", "config_dewarper_proj_fisheye.txt", NVDS_META_SURFACE_FISH_PERSPECTIVE, 8, 24, 3.0},
    {"PUSHBROOM", "config_dewarper_proj_pushbroom.txt", NVDS_META_SURFACE_FISH_PUSHBROOM, 8, 8, 3.0},
    {"VERTCYL", "config_dewarper_proj_vertcyl.txt", NVDS_META_SURFACE_FISH_VERTCYL, 8, 40, 3.0},
    {"EQUIRECT", "config_dewarper_proj_equirect.txt", NVDS_META_SURFACE_PERSPECTIVE_EQUIRECT, 40,
     24, 3.0},
    {"CYLINDRICAL", "config_dewarper_proj_cylindrical.txt", NVDS_META_SURFACE_FISH_CYL, 10, 36, 3.0},
};

#define DEWARP_GEO_NCASE ((int)(sizeof(DEWARP_GEO_CASES) / sizeof(DEWARP_GEO_CASES[0])))

static int geo_pair(int proj, int *src, int *dst)
{
    switch (proj) {
        case NVDS_META_SURFACE_FISH_PUSHBROOM:
            *src = GEO_FISH;
            *dst = GEO_CYL;
            return 1;
        case NVDS_META_SURFACE_FISH_VERTCYL:
            *src = GEO_FISH;
            *dst = GEO_VCYL;
            return 1;
        case NVDS_META_SURFACE_PERSPECTIVE_PERSPECTIVE:
            *src = GEO_PERSP;
            *dst = GEO_PERSP;
            return 1;
        case NVDS_META_SURFACE_FISH_PERSPECTIVE:
            *src = GEO_FISH;
            *dst = GEO_PERSP;
            return 1;
        case NVDS_META_SURFACE_FISH_CYL:
            *src = GEO_FISH;
            *dst = GEO_CYL;
            return 1;
        case NVDS_META_SURFACE_PERSPECTIVE_EQUIRECT:
            *src = GEO_PERSP;
            *dst = GEO_EQUI;
            return 1;
        default:
            return 0;
    }
}

static int geo_unproject(int model, double px, double py, double *ox, double *oy, double *oz)
{
    double xn = (px - GEO_CX) / GEO_FX;
    double yn = (py - GEO_CY) / GEO_FY;
    if (model == GEO_FISH) {
        double r = hypot(xn, yn);
        if (r < 1e-12) {
            *ox = 0;
            *oy = 0;
            *oz = 1;
        }
        else {
            double s = sin(r) / r;
            *ox = xn * s;
            *oy = yn * s;
            *oz = cos(r);
        }
        return 1;
    }
    if (model == GEO_EQUI) {
        double lon = (px / (double)GEO_W) * (2.0 * M_PI) - M_PI;
        double lat = (M_PI * 0.5) - (py / (double)GEO_H) * M_PI;
        double cl = cos(lat);
        *ox = cl * sin(lon);
        *oy = -sin(lat);
        *oz = cl * cos(lon);
        return 1;
    }
    if (model == GEO_CYL) {
        *ox = sin(xn);
        *oy = yn;
        *oz = cos(xn);
        return 1;
    }
    if (model == GEO_VCYL) {
        *ox = xn;
        *oy = sin(yn);
        *oz = cos(yn);
        return 1;
    }
    *ox = xn;
    *oy = yn;
    *oz = 1;
    return 1;
}

static int geo_project(int model, double x, double y, double z, double *px, double *py)
{
    if (model == GEO_FISH) {
        double rxy = hypot(x, y);
        double theta = atan2(rxy, z);
        if (rxy < 1e-12) {
            *px = GEO_CX;
            *py = GEO_CY;
        }
        else {
            *px = GEO_FX * theta * x / rxy + GEO_CX;
            *py = GEO_FY * theta * y / rxy + GEO_CY;
        }
        return 1;
    }
    if (model == GEO_EQUI) {
        double lon = atan2(x, z);
        double hyp = sqrt(x * x + y * y + z * z);
        double lat = (hyp > 1e-12) ? asin(fmax(-1.0, fmin(1.0, -y / hyp))) : 0.0;
        *px = (lon + M_PI) / (2.0 * M_PI) * (double)GEO_W;
        *py = ((M_PI * 0.5) - lat) / M_PI * (double)GEO_H;
        return 1;
    }
    if (model == GEO_CYL) {
        double n = hypot(x, z);
        if (n < 1e-12)
            return 0;
        *px = GEO_FX * atan2(x, z) + GEO_CX;
        *py = GEO_FY * (y / n) + GEO_CY;
        return 1;
    }
    if (model == GEO_VCYL) {
        double n = hypot(y, z);
        if (n < 1e-12)
            return 0;
        *px = GEO_FX * (x / n) + GEO_CX;
        *py = GEO_FY * atan2(y, z) + GEO_CY;
        return 1;
    }
    if (fabs(z) < 1e-12)
        return 0;
    *px = GEO_FX * x / z + GEO_CX;
    *py = GEO_FY * y / z + GEO_CY;
    return 1;
}

static int geo_expected(int proj, int dx, int dy, double *sx, double *sy)
{
    int sm, dm;
    double x, y, z;
    if (!geo_pair(proj, &sm, &dm))
        return 0;
    if (!geo_unproject(dm, (double)dx, (double)dy, &x, &y, &z))
        return 0;
    return geo_project(sm, x, y, z, sx, sy);
}

/* px[0], px[1] are the source coordinates recovered from a linear RGBA field. */
static int geo_pixel_ok(const DewarpGeoCase *c, const unsigned char px[4], char *err, size_t n)
{
    double esx, esy, delta;
    if (!geo_expected(c->projection, c->x, c->y, &esx, &esy)) {
        snprintf(err, n, "%s: no oracle", c->name);
        return 0;
    }
    if (fabs((double)px[0] - esx) > GEO_TOL || fabs((double)px[1] - esy) > GEO_TOL) {
        snprintf(err, n, "%s: sampled (%u,%u) != oracle (%.3f,%.3f) tol %.2f", c->name, px[0],
                 px[1], esx, esy, GEO_TOL);
        return 0;
    }
    if (px[2] < 15 || px[3] < 250) {
        snprintf(err, n, "%s: coordinate field sentinel lost B=%u A=%u", c->name, px[2], px[3]);
        return 0;
    }
    delta = hypot((double)px[0] - (double)c->x, (double)px[1] - (double)c->y);
    if (c->min_delta <= 0.0) {
        if (delta > GEO_TOL) {
            snprintf(err, n, "%s: identity moved %.3f px", c->name, delta);
            return 0;
        }
    }
    else if (delta < c->min_delta) {
        snprintf(err, n, "%s: delta %.3f < %.1f (passthrough)", c->name, delta, c->min_delta);
        return 0;
    }
    return 1;
}

static void geo_report(const DewarpGeoCase *c, int sx, int sy)
{
    double delta = hypot((double)sx - (double)c->x, (double)sy - (double)c->y);
    if (c->min_delta > 0.0) {
        printf("geometry changed: proj=%s source_landmark=(%d,%d) output=(%d,%d) delta=%.2f\n",
               c->name, sx, sy, c->x, c->y, delta);
    }
    else {
        printf("geometry identity: proj=%s source_landmark=(%d,%d) output=(%d,%d) delta=%.2f\n",
               c->name, sx, sy, c->x, c->y, delta);
    }
}

#endif
