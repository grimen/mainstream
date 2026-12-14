/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvds_inferutils — DBSCAN object clustering (clean-room).
 * Contract: includes/nvdsinfer_dbscan.h. Inputs: that header, NvDsInferObjectDetectionInfo,
 * Apache call sites (per-class Cluster then NMS for Hybrid), public DBSCAN + overlapping-box
 * distance. TLT (NvDsInferCudaEngineGetFromTltModel) is not implemented: it requires TensorRT.
 *
 * Neighborhood: same classId and (1 - IoU) <= eps.
 * minBoxes / minScore apply to the neighborhood (count and sum of confidences).
 * ATHR = sqrt(clusterArea) / nObjectsInCluster; clusterArea is the mean box area.
 * Cluster emits the arithmetic mean of each surviving cluster.
 * ClusterHybrid keeps original members (no mean-norm) for a later NMS stage.
 */
#include "nvdsinfer_dbscan.h"

#include <stdlib.h>
#include <string.h>

struct NvDsInferDBScan {
    int unused;
};

enum { LABEL_UNSET = -1, LABEL_NOISE = -2 };

NvDsInferDBScanHandle NvDsInferDBScanCreate(void)
{
    return (NvDsInferDBScanHandle)calloc(1, sizeof(struct NvDsInferDBScan));
}

void NvDsInferDBScanDestroy(NvDsInferDBScanHandle handle)
{
    free(handle);
}

static float box_iou(const NvDsInferObjectDetectionInfo *a, const NvDsInferObjectDetectionInfo *b)
{
    float aw = a->width > 0.f ? a->width : 0.f;
    float ah = a->height > 0.f ? a->height : 0.f;
    float bw = b->width > 0.f ? b->width : 0.f;
    float bh = b->height > 0.f ? b->height : 0.f;
    float ax2 = a->left + aw;
    float ay2 = a->top + ah;
    float bx2 = b->left + bw;
    float by2 = b->top + bh;
    float ix1 = a->left > b->left ? a->left : b->left;
    float iy1 = a->top > b->top ? a->top : b->top;
    float ix2 = ax2 < bx2 ? ax2 : bx2;
    float iy2 = ay2 < by2 ? ay2 : by2;
    float iw = ix2 > ix1 ? ix2 - ix1 : 0.f;
    float ih = iy2 > iy1 ? iy2 - iy1 : 0.f;
    float inter = iw * ih;
    float uni = aw * ah + bw * bh - inter;
    if (uni <= 0.f)
        return 0.f;
    return inter / uni;
}

static int is_neighbor(const NvDsInferObjectDetectionInfo *a, const NvDsInferObjectDetectionInfo *b,
                       float eps)
{
    if (a->classId != b->classId)
        return 0;
    return (1.f - box_iou(a, b)) <= eps;
}

static int region_query(const NvDsInferObjectDetectionInfo *objects, size_t n, size_t idx,
                        float eps, int *neigh)
{
    int count = 0;
    size_t j;
    for (j = 0; j < n; j++) {
        if (is_neighbor(&objects[idx], &objects[j], eps))
            neigh[count++] = (int)j;
    }
    return count;
}

static float neigh_score(const NvDsInferObjectDetectionInfo *objects, const int *neigh, int nneigh)
{
    float sum = 0.f;
    int i;
    for (i = 0; i < nneigh; i++)
        sum += objects[neigh[i]].detectionConfidence;
    return sum;
}

static int is_core(int nneigh, float score, const NvDsInferDBScanClusteringParams *params)
{
    if (nneigh < 0 || (uint32_t)nneigh < params->minBoxes)
        return 0;
    return score >= params->minScore;
}

static void mean_add(NvDsInferObjectDetectionInfo *acc, const NvDsInferObjectDetectionInfo *src)
{
    acc->left += src->left;
    acc->top += src->top;
    acc->width += src->width;
    acc->height += src->height;
    acc->detectionConfidence += src->detectionConfidence;
    acc->rotation_angle += src->rotation_angle;
}

static void mean_div(NvDsInferObjectDetectionInfo *acc, int count)
{
    /* Caller only divides clusters with counts[i] >= 1. */
    float inv = 1.f / (float)count;
    acc->left *= inv;
    acc->top *= inv;
    acc->width *= inv;
    acc->height *= inv;
    acc->detectionConfidence *= inv;
    acc->rotation_angle *= inv;
}

static int athr_drop(const NvDsInferObjectDetectionInfo *mean, int count,
                     const NvDsInferDBScanClusteringParams *params)
{
    float area, lim, w, h;
    if (!params->enableATHRFilter || count <= 0)
        return 0;
    w = mean->width > 0.f ? mean->width : 0.f;
    h = mean->height > 0.f ? mean->height : 0.f;
    area = w * h;
    /* ATHR = sqrt(area) / count > threshold  <=>  area > (threshold * count)^2 */
    lim = params->thresholdATHR * (float)count;
    return area > lim * lim;
}

static void cluster_run(NvDsInferDBScanHandle handle, NvDsInferDBScanClusteringParams *params,
                        NvDsInferObjectDetectionInfo *objects, size_t *numObjects, int mean_norm)
{
    size_t n;
    int *labels = NULL;
    int *queue = NULL;
    int *neigh = NULL;
    int *counts = NULL;
    unsigned char *visited = NULL;
    unsigned char *in_q = NULL;
    unsigned char *drop = NULL;
    NvDsInferObjectDetectionInfo *means = NULL;
    size_t i;
    int nclusters = 0;
    size_t out;
    int qh, qt;

    if (!handle || !params || !numObjects)
        return;
    n = *numObjects;
    if (n == 0)
        return;
    if (!objects)
        return;
    if (params->minBoxes == 0)
        return;

    labels = (int *)malloc(n * sizeof(*labels));
    queue = (int *)malloc(n * sizeof(*queue));
    neigh = (int *)malloc(n * sizeof(*neigh));
    visited = (unsigned char *)calloc(n, 1);
    in_q = (unsigned char *)malloc(n);
    if (!labels || !queue || !neigh || !visited || !in_q)
        goto done;

    for (i = 0; i < n; i++)
        labels[i] = LABEL_UNSET;

    for (i = 0; i < n; i++) {
        int nneigh;
        int seed;
        if (visited[i])
            continue;
        visited[i] = 1;
        nneigh = region_query(objects, n, i, params->eps, neigh);
        if (!is_core(nneigh, neigh_score(objects, neigh, nneigh), params)) {
            labels[i] = LABEL_NOISE;
            continue;
        }
        labels[i] = nclusters;
        memset(in_q, 0, n);
        qh = 0;
        qt = 0;
        in_q[i] = 1;
        for (seed = 0; seed < nneigh; seed++) {
            int q = neigh[seed];
            if (in_q[q])
                continue;
            in_q[q] = 1;
            queue[qt++] = q;
        }
        while (qh < qt) {
            int p = queue[qh++];
            int n2, k;
            if (!visited[p]) {
                visited[p] = 1;
                n2 = region_query(objects, n, (size_t)p, params->eps, neigh);
                if (is_core(n2, neigh_score(objects, neigh, n2), params)) {
                    for (k = 0; k < n2; k++) {
                        int q = neigh[k];
                        if (!in_q[q] && labels[q] < 0) {
                            in_q[q] = 1;
                            queue[qt++] = q;
                        }
                    }
                }
            }
            if (labels[p] == LABEL_UNSET || labels[p] == LABEL_NOISE)
                labels[p] = nclusters;
        }
        nclusters++;
    }

    if (nclusters <= 0) {
        *numObjects = 0;
        goto done;
    }

    means = (NvDsInferObjectDetectionInfo *)calloc((size_t)nclusters, sizeof(*means));
    counts = (int *)calloc((size_t)nclusters, sizeof(*counts));
    drop = (unsigned char *)calloc((size_t)nclusters, 1);
    if (!means || !counts || !drop)
        goto done;

    for (i = 0; i < n; i++) {
        int c = labels[i];
        if (c < 0)
            continue;
        if (counts[c] == 0)
            means[c].classId = objects[i].classId;
        mean_add(&means[c], &objects[i]);
        counts[c]++;
    }
    for (i = 0; i < (size_t)nclusters; i++) {
        /* Every cluster id was assigned to at least its seed core point, so counts[i] >= 1. */
        mean_div(&means[i], counts[i]);
        if (athr_drop(&means[i], counts[i], params))
            drop[i] = 1;
    }

    out = 0;
    if (mean_norm) {
        for (i = 0; i < (size_t)nclusters; i++) {
            if (drop[i])
                continue;
            objects[out++] = means[i];
        }
    }
    else {
        for (i = 0; i < n; i++) {
            int c = labels[i];
            if (c < 0 || drop[c])
                continue;
            objects[out++] = objects[i];
        }
    }
    *numObjects = out;

done:
    free(labels);
    free(queue);
    free(neigh);
    free(counts);
    free(visited);
    free(in_q);
    free(drop);
    free(means);
}

void NvDsInferDBScanCluster(NvDsInferDBScanHandle handle, NvDsInferDBScanClusteringParams *params,
                            NvDsInferObjectDetectionInfo *objects, size_t *numObjects)
{
    cluster_run(handle, params, objects, numObjects, 1);
}

void NvDsInferDBScanClusterHybrid(NvDsInferDBScanHandle handle,
                                  NvDsInferDBScanClusteringParams *params,
                                  NvDsInferObjectDetectionInfo *objects, size_t *numObjects)
{
    cluster_run(handle, params, objects, numObjects, 0);
}
