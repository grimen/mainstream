/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Clean-room inverse remap. Public camera models (pinhole, equidistant
 * fisheye, equirectangular, cylindrical) plus DS 9.1 Gst-nvdewarper docs
 * (Brown/fisheye distortion polynomials, control=0 → perspective). Not
 * derived from NVIDIA dewarper kernels.
 */
#ifndef DEWARPER_PROJ_H
#define DEWARPER_PROJ_H

#include <math.h>
#include <stdint.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#if defined(__HIPCC__)
#define DEWARP_HD __host__ __device__
#else
#define DEWARP_HD
#endif

enum {
    DEWARP_MODEL_PERSPECTIVE = 0,
    DEWARP_MODEL_FISHEYE = 1,
    DEWARP_MODEL_EQUIRECT = 2,
    DEWARP_MODEL_CYLINDER = 3,
    DEWARP_MODEL_VERTCYL = 4,
    DEWARP_MODEL_PANINI = 5,
    DEWARP_MODEL_PUSHBROOM = 6,
    DEWARP_MODEL_STEREOGRAPHIC = 7
};

typedef struct DewarpJob {
    int src_w, src_h, src_pitch;
    int dst_w, dst_h, dst_pitch;
    int src_model, dst_model;
    int address_mode;
    float src_fx, src_fy, src_cx, src_cy;
    float dst_fx, dst_fy, dst_cx, dst_cy;
    float dist[5];
    float R[9];
    float control;
} DewarpJob;

DEWARP_HD static inline float dewarp_fdiv(float n, float d)
{
    return n / (d != 0.f ? d : 1.f);
}

DEWARP_HD static inline int dewarp_effective_model(int model, float control)
{
    if (model == DEWARP_MODEL_PANINI || model == DEWARP_MODEL_PUSHBROOM ||
        model == DEWARP_MODEL_STEREOGRAPHIC) {
        if (control <= 1e-6f)
            return DEWARP_MODEL_PERSPECTIVE;
    }
    return model;
}

DEWARP_HD static inline void dewarp_unproject(int model, float px, float py, float fx, float fy,
                                              float cx, float cy, int w, int h, float control,
                                              float *ox, float *oy, float *oz)
{
    float xn = dewarp_fdiv(px - cx, fx);
    float yn = dewarp_fdiv(py - cy, fy);
    model = dewarp_effective_model(model, control);
    switch (model) {
        case DEWARP_MODEL_FISHEYE: {
            float r = sqrtf(xn * xn + yn * yn);
            if (r < 1e-8f) {
                *ox = 0.f;
                *oy = 0.f;
                *oz = 1.f;
            }
            else {
                float s = sinf(r) / r;
                *ox = xn * s;
                *oy = yn * s;
                *oz = cosf(r);
            }
            break;
        }
        case DEWARP_MODEL_EQUIRECT: {
            float lon = (w > 0) ? (px / (float)w) * (float)(2.0 * M_PI) - (float)M_PI : 0.f;
            float lat = (h > 0) ? (float)(M_PI * 0.5) - (py / (float)h) * (float)M_PI : 0.f;
            float cl = cosf(lat);
            *ox = cl * sinf(lon);
            *oy = -sinf(lat);
            *oz = cl * cosf(lon);
            break;
        }
        case DEWARP_MODEL_CYLINDER:
        case DEWARP_MODEL_PUSHBROOM: {
            *ox = sinf(xn);
            *oy = yn;
            *oz = cosf(xn);
            break;
        }
        case DEWARP_MODEL_VERTCYL: {
            *ox = xn;
            *oy = sinf(yn);
            *oz = cosf(yn);
            break;
        }
        case DEWARP_MODEL_PANINI: {
            float d = control;
            float A = d + 1.f;
            float C = xn * d;
            float R = sqrtf(A * A + xn * xn);
            float lon = 0.f;
            if (R > 1e-8f) {
                float arg = C / R;
                if (arg > 1.f)
                    arg = 1.f;
                if (arg < -1.f)
                    arg = -1.f;
                lon = asinf(arg) - atan2f(-xn, A);
            }
            *ox = sinf(lon);
            *oy = yn * (d + cosf(lon)) / (d + 1.f);
            *oz = cosf(lon);
            break;
        }
        case DEWARP_MODEL_STEREOGRAPHIC: {
            float r = sqrtf(xn * xn + yn * yn);
            float k = control > 1e-6f ? control : 1.f;
            float theta = 2.f * atanf(dewarp_fdiv(r, 2.f * k));
            if (r < 1e-8f) {
                *ox = 0.f;
                *oy = 0.f;
                *oz = 1.f;
            }
            else {
                float s = sinf(theta) / r;
                *ox = xn * s;
                *oy = yn * s;
                *oz = cosf(theta);
            }
            break;
        }
        default:
            *ox = xn;
            *oy = yn;
            *oz = 1.f;
            break;
    }
}

DEWARP_HD static inline int dewarp_project(int model, float x, float y, float z, float fx, float fy,
                                           float cx, float cy, int w, int h, float control,
                                           float *px, float *py)
{
    model = dewarp_effective_model(model, control);
    switch (model) {
        case DEWARP_MODEL_FISHEYE: {
            float rxy = sqrtf(x * x + y * y);
            float theta = atan2f(rxy, z);
            if (rxy < 1e-8f) {
                *px = cx;
                *py = cy;
            }
            else {
                *px = fx * theta * x / rxy + cx;
                *py = fy * theta * y / rxy + cy;
            }
            return 1;
        }
        case DEWARP_MODEL_EQUIRECT: {
            float lon = atan2f(x, z);
            float hyp = sqrtf(x * x + y * y + z * z);
            float lat = (hyp > 1e-8f) ? asinf(fmaxf(-1.f, fminf(1.f, -y / hyp))) : 0.f;
            *px = (lon + (float)M_PI) / (float)(2.0 * M_PI) * (float)w;
            *py = ((float)(M_PI * 0.5) - lat) / (float)M_PI * (float)h;
            return 1;
        }
        case DEWARP_MODEL_CYLINDER:
        case DEWARP_MODEL_PUSHBROOM: {
            float lon = atan2f(x, z);
            float n = sqrtf(x * x + z * z);
            *px = fx * lon + cx;
            *py = fy * dewarp_fdiv(y, n) + cy;
            return 1;
        }
        case DEWARP_MODEL_VERTCYL: {
            float lat = atan2f(y, z);
            float n = sqrtf(y * y + z * z);
            *px = fx * dewarp_fdiv(x, n) + cx;
            *py = fy * lat + cy;
            return 1;
        }
        case DEWARP_MODEL_PANINI: {
            float d = control;
            float lon = atan2f(x, z);
            float n = sqrtf(x * x + z * z);
            float S = dewarp_fdiv(d + 1.f, d + cosf(lon));
            *px = fx * S * sinf(lon) + cx;
            *py = fy * S * dewarp_fdiv(y, n) + cy;
            return 1;
        }
        case DEWARP_MODEL_STEREOGRAPHIC: {
            float rxy = sqrtf(x * x + y * y);
            float theta = atan2f(rxy, z);
            float k = control > 1e-6f ? control : 1.f;
            float r = 2.f * k * tanf(theta * 0.5f);
            if (rxy < 1e-8f) {
                *px = cx;
                *py = cy;
            }
            else {
                *px = fx * r * x / rxy + cx;
                *py = fy * r * y / rxy + cy;
            }
            return 1;
        }
        default:
            /* Forward hemisphere only. A limb ray is z≈0; host and device
             * cosf() can flip that sign and clamp to opposite corners. */
            if (!(z > 1e-4f))
                return 0;
            *px = fx * x / z + cx;
            *py = fy * y / z + cy;
            return 1;
    }
}

DEWARP_HD static inline void dewarp_distort(int src_model, float *px, float *py, float fx, float fy,
                                            float cx, float cy, const float *k)
{
    float x, y, r2;
    if (!k)
        return;
    if (k[0] == 0.f && k[1] == 0.f && k[2] == 0.f && k[3] == 0.f && k[4] == 0.f)
        return;
    x = dewarp_fdiv(*px - cx, fx);
    y = dewarp_fdiv(*py - cy, fy);
    r2 = x * x + y * y;
    if (src_model == DEWARP_MODEL_FISHEYE) {
        float s = 1.f + k[0] * r2 + k[1] * r2 * r2 + k[2] * r2 * r2 * r2 + k[3] * r2 * r2 * r2 * r2;
        x *= s;
        y *= s;
    }
    else {
        float radial = 1.f + k[0] * r2 + k[1] * r2 * r2 + k[2] * r2 * r2 * r2;
        float x2 = x * radial + 2.f * k[3] * x * y + k[4] * (r2 + 2.f * x * x);
        float y2 = y * radial + k[3] * (r2 + 2.f * y * y) + 2.f * k[4] * x * y;
        x = x2;
        y = y2;
    }
    *px = fx * x + cx;
    *py = fy * y + cy;
}

DEWARP_HD static inline int dewarp_map_src(const DewarpJob *j, int dx, int dy, float *sx, float *sy)
{
    float x, y, z, rx, ry, rz;
    dewarp_unproject(j->dst_model, (float)dx, (float)dy, j->dst_fx, j->dst_fy, j->dst_cx, j->dst_cy,
                     j->dst_w, j->dst_h, j->control, &x, &y, &z);
    rx = j->R[0] * x + j->R[1] * y + j->R[2] * z;
    ry = j->R[3] * x + j->R[4] * y + j->R[5] * z;
    rz = j->R[6] * x + j->R[7] * y + j->R[8] * z;
    if (!dewarp_project(j->src_model, rx, ry, rz, j->src_fx, j->src_fy, j->src_cx, j->src_cy,
                        j->src_w, j->src_h, j->control, sx, sy))
        return 0;
    dewarp_distort(j->src_model, sx, sy, j->src_fx, j->src_fy, j->src_cx, j->src_cy, j->dist);
    return 1;
}

DEWARP_HD static inline void dewarp_bilinear(const uint8_t *src, int pitch, int w, int h, float sx,
                                             float sy, int address_mode, uint8_t out[4])
{
    int x0, y0, x1, y1;
    float fx, fy, w00, w10, w01, w11;
    const uint8_t *p00, *p10, *p01, *p11;
    int c;
    if (address_mode == 1 && (sx < 0.f || sy < 0.f || sx > (float)(w - 1) || sy > (float)(h - 1))) {
        out[0] = out[1] = out[2] = out[3] = 0;
        return;
    }
    if (sx < 0.f)
        sx = 0.f;
    if (sy < 0.f)
        sy = 0.f;
    if (sx > (float)(w - 1))
        sx = (float)(w - 1);
    if (sy > (float)(h - 1))
        sy = (float)(h - 1);
    x0 = (int)floorf(sx);
    y0 = (int)floorf(sy);
    x1 = x0 + 1;
    y1 = y0 + 1;
    if (x1 > w - 1)
        x1 = w - 1;
    if (y1 > h - 1)
        y1 = h - 1;
    fx = sx - (float)x0;
    fy = sy - (float)y0;
    w00 = (1.f - fx) * (1.f - fy);
    w10 = fx * (1.f - fy);
    w01 = (1.f - fx) * fy;
    w11 = fx * fy;
    p00 = src + y0 * pitch + x0 * 4;
    p10 = src + y0 * pitch + x1 * 4;
    p01 = src + y1 * pitch + x0 * 4;
    p11 = src + y1 * pitch + x1 * 4;
    for (c = 0; c < 4; c++) {
        float v =
            w00 * (float)p00[c] + w10 * (float)p10[c] + w01 * (float)p01[c] + w11 * (float)p11[c];
        int iv = (int)(v + 0.5f);
        if (iv < 0)
            iv = 0;
        if (iv > 255)
            iv = 255;
        out[c] = (uint8_t)iv;
    }
}

DEWARP_HD static inline void dewarp_pixel(const uint8_t *src, uint8_t *dst, const DewarpJob *j,
                                          int x, int y)
{
    float sx, sy;
    uint8_t px[4];
    if (!dewarp_map_src(j, x, y, &sx, &sy)) {
        dst[0] = dst[1] = dst[2] = dst[3] = 0;
        return;
    }
    dewarp_bilinear(src, j->src_pitch, j->src_w, j->src_h, sx, sy, j->address_mode, px);
    dst[0] = px[0];
    dst[1] = px[1];
    dst[2] = px[2];
    dst[3] = px[3];
}

#endif
