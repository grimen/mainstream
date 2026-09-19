/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Shared IOU + Hungarian + constant-velocity Kalman for A11 trackers. */
#ifndef MAINSTREAM_MOT_COMMON_H
#define MAINSTREAM_MOT_COMMON_H

#include "nvdstracker.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

inline float mot_iou(const NvMOTRect &a, const NvMOTRect &b)
{
    float x1 = std::max(a.x, b.x), y1 = std::max(a.y, b.y);
    float x2 = std::min(a.x + a.width, b.x + b.width);
    float y2 = std::min(a.y + a.height, b.y + b.height);
    if (x2 <= x1 || y2 <= y1)
        return 0.f;
    float inter = (x2 - x1) * (y2 - y1);
    return inter / (a.width * a.height + b.width * b.height - inter);
}

/* Maximize IoU: assign each track a unique det. unmatched = -1. */
inline void mot_hungarian_iou(const std::vector<NvMOTRect> &tracks,
                              const std::vector<NvMOTRect> &dets, float min_iou,
                              std::vector<int> *track_to_det)
{
    const int T = (int)tracks.size(), D = (int)dets.size();
    track_to_det->assign(T, -1);
    if (T == 0 || D == 0)
        return;
    /* greedy fallback is wrong per packet (Hungarian). Kuhn-Munkres on cost=1-iou. */
    const float INF = 1e6f;
    int n = std::max(T, D);
    std::vector<std::vector<float>> a(n, std::vector<float>(n, 1.f));
    for (int i = 0; i < T; i++)
        for (int j = 0; j < D; j++) {
            float v = mot_iou(tracks[i], dets[j]);
            a[i][j] = (v >= min_iou) ? (1.f - v) : 1.f;
        }
    std::vector<float> u(n + 1, 0), v(n + 1, 0);
    std::vector<int> p(n + 1, 0), way(n + 1, 0);
    for (int i = 1; i <= n; i++) {
        p[0] = i;
        int j0 = 0;
        std::vector<float> minv(n + 1, INF);
        std::vector<char> used(n + 1, 0);
        do {
            used[j0] = 1;
            int i0 = p[j0], j1 = 0;
            float delta = INF;
            for (int j = 1; j <= n; j++) {
                if (used[j])
                    continue;
                float cur = a[i0 - 1][j - 1] - u[i0] - v[j];
                if (cur < minv[j]) {
                    minv[j] = cur;
                    way[j] = j0;
                }
                if (minv[j] < delta) {
                    delta = minv[j];
                    j1 = j;
                }
            }
            for (int j = 0; j <= n; j++) {
                if (used[j]) {
                    u[p[j]] += delta;
                    v[j] -= delta;
                }
                else
                    minv[j] -= delta;
            }
            j0 = j1;
        } while (p[j0] != 0);
        do {
            int j1 = way[j0];
            p[j0] = p[j1];
            j0 = j1;
        } while (j0);
    }
    for (int j = 1; j <= n; j++) {
        int i = p[j];
        if (i >= 1 && i <= T && j <= D) {
            float iou = mot_iou(tracks[i - 1], dets[j - 1]);
            if (iou >= min_iou)
                (*track_to_det)[i - 1] = j - 1;
        }
    }
}

struct MotKalman {
    float cx, cy, w, h, vx, vy, vw, vh;
    void init(const NvMOTRect &r)
    {
        cx = r.x + r.width * 0.5f;
        cy = r.y + r.height * 0.5f;
        w = r.width;
        h = r.height;
        vx = vy = vw = vh = 0.f;
    }
    void predict()
    {
        cx += vx;
        cy += vy;
        w = std::max(1.f, w + vw);
        h = std::max(1.f, h + vh);
    }
    void update(const NvMOTRect &r)
    {
        float ncx = r.x + r.width * 0.5f, ncy = r.y + r.height * 0.5f;
        vx = ncx - cx;
        vy = ncy - cy;
        vw = r.width - w;
        vh = r.height - h;
        cx = ncx;
        cy = ncy;
        w = r.width;
        h = r.height;
    }
    NvMOTRect rect() const
    {
        NvMOTRect r{};
        r.x = cx - w * 0.5f;
        r.y = cy - h * 0.5f;
        r.width = w;
        r.height = h;
        return r;
    }
};

#endif
