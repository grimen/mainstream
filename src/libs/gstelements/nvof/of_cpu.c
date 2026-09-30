/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * CPU optical flow: block-match (FAST/MEDIUM) and Farneback polynomial
 * expansion (SLOW) on a 1×1, 2×2, or 4×4 grid. OpenCV-less.
 * Flow packed as DS S10.5 (×32).
 */
#include "of_cpu.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int iabs_int(int v)
{
    return v < 0 ? -v : v;
}

static int clampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static short pack_s105(float v)
{
    int s = (int)(v * OF_S105_SCALE + (v >= 0.f ? 0.5f : -0.5f));
    if (s > 32767)
        s = 32767;
    if (s < -32768)
        s = -32768;
    return (short)s;
}

void of_gray_rgba(const uint8_t *rgba, int w, int h, int pitch, uint8_t *gray, int gpitch)
{
    int x, y;
    if (!rgba || !gray || w <= 0 || h <= 0)
        return;
    for (y = 0; y < h; y++) {
        const uint8_t *row = rgba + y * pitch;
        uint8_t *grow = gray + y * gpitch;
        for (x = 0; x < w; x++) {
            const uint8_t *p = row + x * 4;
            grow[x] = (uint8_t)((77u * p[0] + 150u * p[1] + 29u * p[2]) >> 8);
        }
    }
}

void of_gray_nv12(const uint8_t *y, int w, int h, int ypitch, uint8_t *gray, int gpitch)
{
    int r;
    if (!y || !gray || w <= 0 || h <= 0)
        return;
    for (r = 0; r < h; r++)
        memcpy(gray + r * gpitch, y + r * ypitch, (size_t)w);
}

static uint8_t at0(const uint8_t *g, int w, int h, int pitch, int x, int y)
{
    if (x < 0 || y < 0 || x >= w || y >= h)
        return 0;
    return g[y * pitch + x];
}

static uint8_t atc(const uint8_t *g, int w, int h, int pitch, int x, int y)
{
    return g[clampi(y, 0, h - 1) * pitch + clampi(x, 0, w - 1)];
}

static int bm_radius(int preset)
{
    if (preset >= 2)
        return 24;
    if (preset == 1)
        return 16;
    return 12;
}

static void block_match(const uint8_t *prev, const uint8_t *curr, int w, int h, int pitch,
                        int radius, NvOFFlowVector *mv, unsigned int *cost, unsigned rows,
                        unsigned cols, int grid_px)
{
    unsigned gx, gy;
    int dx, dy, i, j;
    for (gy = 0; gy < rows; gy++) {
        for (gx = 0; gx < cols; gx++) {
            int x0 = (int)gx * grid_px;
            int y0 = (int)gy * grid_px;
            int best = 0x7fffffff;
            int bdx = 0, bdy = 0, bl1 = 0;
            unsigned idx = gy * cols + gx;
            for (dy = -radius; dy <= radius; dy++) {
                for (dx = -radius; dx <= radius; dx++) {
                    int sad = 0;
                    int l1;
                    for (j = 0; j < grid_px; j++) {
                        for (i = 0; i < grid_px; i++) {
                            int cx = x0 + i, cy = y0 + j;
                            int px = cx - dx, py = cy - dy;
                            int d = (int)at0(curr, w, h, pitch, cx, cy) -
                                    (int)at0(prev, w, h, pitch, px, py);
                            sad += d < 0 ? -d : d;
                        }
                    }
                    l1 = iabs_int(dx) + iabs_int(dy);
                    if (sad < best || (sad == best && l1 < bl1)) {
                        best = sad;
                        bdx = dx;
                        bdy = dy;
                        bl1 = l1;
                    }
                }
            }
            mv[idx].flowx = pack_s105((float)bdx);
            mv[idx].flowy = pack_s105((float)bdy);
            if (cost)
                cost[idx] = (unsigned int)(best < 0 ? 0 : best);
        }
    }
}

static int invert6(double a[6][6], double inv[6][6])
{
    double m[6][12];
    int i, j, k;
    for (i = 0; i < 6; i++) {
        for (j = 0; j < 6; j++) {
            m[i][j] = a[i][j];
            m[i][j + 6] = (i == j) ? 1.0 : 0.0;
        }
    }
    for (i = 0; i < 6; i++) {
        int piv = i;
        double mag = fabs(m[i][i]);
        double d;
        for (k = i + 1; k < 6; k++) {
            if (fabs(m[k][i]) > mag) {
                mag = fabs(m[k][i]);
                piv = k;
            }
        }
        if (mag < 1e-12)
            return 0;
        if (piv != i) {
            for (j = 0; j < 12; j++) {
                double t = m[i][j];
                m[i][j] = m[piv][j];
                m[piv][j] = t;
            }
        }
        d = m[i][i];
        for (j = 0; j < 12; j++)
            m[i][j] /= d;
        for (k = 0; k < 6; k++) {
            double f;
            if (k == i)
                continue;
            f = m[k][i];
            for (j = 0; j < 12; j++)
                m[k][j] -= f * m[i][j];
        }
    }
    for (i = 0; i < 6; i++)
        for (j = 0; j < 6; j++)
            inv[i][j] = m[i][j + 6];
    return 1;
}

static void farneback_expand(const uint8_t *g, int w, int h, int pitch, float *a)
{
    static int ready;
    static double ginv[6][6];
    static double wgt[5][5];
    static double basis[5][5][6];
    int x, y, i, j, p, q;
    if (!ready) {
        double G[6][6];
        double sigma = 1.1;
        memset(G, 0, sizeof(G));
        for (j = 0; j < 5; j++) {
            for (i = 0; i < 5; i++) {
                int ox = i - 2, oy = j - 2;
                double ww = exp(-(ox * ox + oy * oy) / (2.0 * sigma * sigma));
                double b[6];
                wgt[j][i] = ww;
                b[0] = 1.0;
                b[1] = (double)ox;
                b[2] = (double)oy;
                b[3] = (double)(ox * ox);
                b[4] = (double)(oy * oy);
                b[5] = (double)(ox * oy);
                for (p = 0; p < 6; p++)
                    basis[j][i][p] = b[p];
                for (p = 0; p < 6; p++)
                    for (q = 0; q < 6; q++)
                        G[p][q] += ww * b[p] * b[q];
            }
        }
        for (i = 0; i < 6; i++)
            G[i][i] += 1e-6;
        if (!invert6(G, ginv))
            memset(ginv, 0, sizeof(ginv));
        ready = 1;
    }
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            double rhs[6];
            float *out = a + ((size_t)y * (size_t)w + (size_t)x) * 6;
            memset(rhs, 0, sizeof(rhs));
            for (j = 0; j < 5; j++) {
                for (i = 0; i < 5; i++) {
                    double I = (double)atc(g, w, h, pitch, x + i - 2, y + j - 2);
                    double ww = wgt[j][i];
                    for (p = 0; p < 6; p++)
                        rhs[p] += ww * I * basis[j][i][p];
                }
            }
            for (p = 0; p < 6; p++) {
                double s = 0.0;
                for (q = 0; q < 6; q++)
                    s += ginv[p][q] * rhs[q];
                out[p] = (float)s;
            }
        }
    }
}

static void farneback_grid(const uint8_t *prev, const uint8_t *curr, int w, int h, int pitch,
                           NvOFFlowVector *mv, unsigned int *cost, unsigned rows, unsigned cols,
                           int grid_px)
{
    float *ap, *ac;
    unsigned gx, gy;
    const int win = 3;
    size_t n = (size_t)w * (size_t)h;
    ap = (float *)malloc(n * 6u * sizeof(float));
    ac = (float *)malloc(n * 6u * sizeof(float));
    if (!ap || !ac) {
        free(ap);
        free(ac);
        block_match(prev, curr, w, h, pitch, 24, mv, cost, rows, cols, grid_px);
        return;
    }
    farneback_expand(prev, w, h, pitch, ap);
    farneback_expand(curr, w, h, pitch, ac);
    for (gy = 0; gy < rows; gy++) {
        for (gx = 0; gx < cols; gx++) {
            int x0 = (int)gx * grid_px;
            int y0 = (int)gy * grid_px;
            int i, j, ox, oy;
            double sx = 0.0, sy = 0.0;
            int cnt = 0;
            unsigned idx = gy * cols + gx;
            for (j = 0; j < grid_px; j++) {
                for (i = 0; i < grid_px; i++) {
                    int x = x0 + i, y = y0 + j;
                    double A11 = 0, A12 = 0, A22 = 0, b1 = 0, b2 = 0;
                    int nn = 0;
                    float *pp, *cc;
                    double det, dx, dy;
                    if (x >= w || y >= h)
                        continue;
                    for (oy = -win; oy <= win; oy++) {
                        for (ox = -win; ox <= win; ox++) {
                            int xx = clampi(x + ox, 0, w - 1);
                            int yy = clampi(y + oy, 0, h - 1);
                            size_t off = ((size_t)yy * (size_t)w + (size_t)xx) * 6;
                            pp = ap + off;
                            cc = ac + off;
                            A11 += 0.5 * (pp[3] + cc[3]);
                            A22 += 0.5 * (pp[4] + cc[4]);
                            A12 += 0.25 * (pp[5] + cc[5]);
                            b1 += 0.5 * (pp[1] - cc[1]);
                            b2 += 0.5 * (pp[2] - cc[2]);
                            nn++;
                        }
                    }
                    if (nn < 1)
                        continue;
                    A11 /= nn;
                    A12 /= nn;
                    A22 /= nn;
                    b1 /= nn;
                    b2 /= nn;
                    det = A11 * A22 - A12 * A12;
                    if (fabs(det) < 1e-4)
                        continue;
                    dx = (A22 * b1 - A12 * b2) / det;
                    dy = (A11 * b2 - A12 * b1) / det;
                    if (dx > 64.0)
                        dx = 64.0;
                    if (dx < -64.0)
                        dx = -64.0;
                    if (dy > 64.0)
                        dy = 64.0;
                    if (dy < -64.0)
                        dy = -64.0;
                    sx += dx;
                    sy += dy;
                    cnt++;
                }
            }
            if (cnt > 0) {
                mv[idx].flowx = pack_s105((float)(sx / cnt));
                mv[idx].flowy = pack_s105((float)(sy / cnt));
            }
            else {
                mv[idx].flowx = 0;
                mv[idx].flowy = 0;
            }
            if (cost)
                cost[idx] = (unsigned int)cnt;
        }
    }
    free(ap);
    free(ac);
}

void of_flow_cpu(const uint8_t *prev, const uint8_t *curr, int w, int h, int pitch, int preset,
                 NvOFFlowVector *mv, unsigned int *cost, unsigned rows, unsigned cols, int grid_px)
{
    if (!prev || !curr || !mv || w <= 0 || h <= 0 || rows == 0 || cols == 0)
        return;
    if (grid_px < 1)
        grid_px = OF_GRID_PX;
    if (preset >= 2)
        farneback_grid(prev, curr, w, h, pitch, mv, cost, rows, cols, grid_px);
    else
        block_match(prev, curr, w, h, pitch, bm_radius(preset), mv, cost, rows, cols, grid_px);
}
