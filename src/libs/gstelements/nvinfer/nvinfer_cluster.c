/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer cluster-mode dispatch. DBSCAN via libnvds_inferutils
 * (includes/nvdsinfer_dbscan.h). cluster-mode=0 is GREEN groupRectangles
 * (OpenCV SimilarRects + partition; no OpenCV link).
 */
#include "nvinfer_cluster.h"

#include "nvdsinfer_dbscan.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static float iou_of(const NvDsInferObjectDetectionInfo *a, const NvDsInferObjectDetectionInfo *b)
{
    float x1 = a->left > b->left ? a->left : b->left;
    float y1 = a->top > b->top ? a->top : b->top;
    float ar = a->left + a->width;
    float br = b->left + b->width;
    float ab = a->top + a->height;
    float bb = b->top + b->height;
    float x2 = ar < br ? ar : br;
    float y2 = ab < bb ? ab : bb;
    float iw = x2 > x1 ? x2 - x1 : 0.f;
    float ih = y2 > y1 ? y2 - y1 : 0.f;
    float inter = iw * ih;
    float ua = a->width * a->height + b->width * b->height - inter;
    return ua > 0.f ? inter / ua : 0.f;
}

static int conf_cmp(const void *x, const void *y)
{
    float d = ((const NvDsInferObjectDetectionInfo *)y)->detectionConfidence -
              ((const NvDsInferObjectDetectionInfo *)x)->detectionConfidence;
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

static int uf_find(int *p, int x)
{
    while (p[x] != x) {
        p[x] = p[p[x]];
        x = p[x];
    }
    return x;
}

static void uf_union(int *p, int *rank, int a, int b)
{
    a = uf_find(p, a);
    b = uf_find(p, b);
    if (a == b)
        return;
    if (rank[a] < rank[b])
        p[a] = b;
    else if (rank[a] > rank[b])
        p[b] = a;
    else {
        p[b] = a;
        rank[a]++;
    }
}

/* OpenCV SimilarRects: relative side difference vs eps. */
static int similar_rects(const NvDsInferObjectDetectionInfo *a,
                         const NvDsInferObjectDetectionInfo *b, float eps)
{
    float minw = a->width < b->width ? a->width : b->width;
    float minh = a->height < b->height ? a->height : b->height;
    float delta = eps * (minw + minh) * 0.5f;
    float ar = a->left + a->width;
    float br = b->left + b->width;
    float ab = a->top + a->height;
    float bb = b->top + b->height;
    return fabsf(a->left - b->left) <= delta && fabsf(a->top - b->top) <= delta &&
           fabsf(ar - br) <= delta && fabsf(ab - bb) <= delta;
}

/* OpenCV groupRectangles: partition → mean box; keep groups with size > T.
 * group-threshold <= 0 disables (DS / OpenCV). */
static int group_rect(const NvInferCfg *cfg, NvDsInferObjectDetectionInfo *objs, int n)
{
    int *parent, *rank, *cnt, *cand_n;
    float *sl, *st, *sw, *sh, *sc;
    NvDsInferObjectDetectionInfo *cand;
    int i, j, ngrp, keep, thresh;
    float eps;

    thresh = cfg->group_threshold;
    if (thresh <= 0)
        return n;

    parent = (int *)malloc((size_t)n * sizeof(int));
    rank = (int *)calloc((size_t)n, sizeof(int));
    cnt = (int *)calloc((size_t)n, sizeof(int));
    sl = (float *)calloc((size_t)n, sizeof(float));
    st = (float *)calloc((size_t)n, sizeof(float));
    sw = (float *)calloc((size_t)n, sizeof(float));
    sh = (float *)calloc((size_t)n, sizeof(float));
    sc = (float *)calloc((size_t)n, sizeof(float));
    cand = (NvDsInferObjectDetectionInfo *)calloc((size_t)n, sizeof *cand);
    cand_n = (int *)calloc((size_t)n, sizeof(int));
    if (!parent || !rank || !cnt || !sl || !st || !sw || !sh || !sc || !cand || !cand_n) {
        free(parent);
        free(rank);
        free(cnt);
        free(sl);
        free(st);
        free(sw);
        free(sh);
        free(sc);
        free(cand);
        free(cand_n);
        return n;
    }

    for (i = 0; i < n; i++)
        parent[i] = i;

    eps = cfg->eps;
    for (i = 0; i < n; i++) {
        for (j = i + 1; j < n; j++) {
            if (objs[i].classId != objs[j].classId)
                continue;
            if (similar_rects(&objs[i], &objs[j], eps))
                uf_union(parent, rank, i, j);
        }
    }

    for (i = 0; i < n; i++) {
        int r = uf_find(parent, i);
        sl[r] += objs[i].left;
        st[r] += objs[i].top;
        sw[r] += objs[i].width;
        sh[r] += objs[i].height;
        sc[r] += objs[i].detectionConfidence;
        cnt[r]++;
    }

    ngrp = 0;
    for (i = 0; i < n; i++) {
        float s;
        if (uf_find(parent, i) != i)
            continue;
        if (cnt[i] <= thresh)
            continue;
        s = 1.f / (float)cnt[i];
        cand[ngrp] = objs[i];
        cand[ngrp].left = sl[i] * s;
        cand[ngrp].top = st[i] * s;
        cand[ngrp].width = sw[i] * s;
        cand[ngrp].height = sh[i] * s;
        cand[ngrp].detectionConfidence = sc[i] * s;
        cand_n[ngrp] = cnt[i];
        ngrp++;
    }

    keep = 0;
    for (i = 0; i < ngrp; i++) {
        NvDsInferObjectDetectionInfo r1 = cand[i];
        int n1 = cand_n[i];
        int eaten = 0;
        for (j = 0; j < ngrp; j++) {
            NvDsInferObjectDetectionInfo r2;
            int n2, mx;
            float dx, dy;
            if (i == j)
                continue;
            n2 = cand_n[j];
            r2 = cand[j];
            if (r1.classId != r2.classId)
                continue;
            dx = r2.width * eps;
            dy = r2.height * eps;
            mx = n1 > 3 ? n1 : 3;
            if (r1.left >= r2.left - dx && r1.top >= r2.top - dy &&
                r1.left + r1.width <= r2.left + r2.width + dx &&
                r1.top + r1.height <= r2.top + r2.height + dy && (n2 > mx || n1 < 3)) {
                eaten = 1;
                break;
            }
        }
        if (!eaten)
            objs[keep++] = cand[i];
    }

    free(parent);
    free(rank);
    free(cnt);
    free(sl);
    free(st);
    free(sw);
    free(sh);
    free(sc);
    free(cand);
    free(cand_n);
    return keep;
}

static int nms_keep(const NvInferCfg *cfg, NvDsInferObjectDetectionInfo *objs, int n)
{
    char *killed;
    int i, j, keep = 0;
    if (n <= 0)
        return 0;
    qsort(objs, (size_t)n, sizeof *objs, conf_cmp);
    killed = (char *)calloc((size_t)n, 1);
    if (!killed)
        return n;
    for (i = 0; i < n; i++) {
        if (killed[i])
            continue;
        if (keep != i)
            objs[keep] = objs[i];
        for (j = i + 1; j < n; j++) {
            if (killed[j] || objs[j].classId != objs[i].classId)
                continue;
            if (iou_of(&objs[i], &objs[j]) > cfg->nms_iou)
                killed[j] = 1;
        }
        keep++;
    }
    free(killed);
    return keep;
}

static void dbscan_params(const NvInferCfg *cfg, NvDsInferDBScanClusteringParams *p)
{
    memset(p, 0, sizeof *p);
    p->eps = cfg->eps > 0.f ? cfg->eps : 0.7f;
    p->minBoxes = cfg && cfg->min_boxes >= 0 ? (unsigned)cfg->min_boxes : 1u;
    p->enableATHRFilter = 0;
    p->thresholdATHR = 0.f;
    p->minScore = cfg->dbscan_min_score;
}

static int dbscan_run(const NvInferCfg *cfg, NvDsInferObjectDetectionInfo *objs, int n, int hybrid)
{
    NvDsInferDBScanHandle h;
    NvDsInferDBScanClusteringParams p;
    size_t num = (size_t)n;
    if (n <= 0)
        return 0;
    h = NvDsInferDBScanCreate();
    if (!h)
        return n;
    dbscan_params(cfg, &p);
    if (hybrid)
        NvDsInferDBScanClusterHybrid(h, &p, objs, &num);
    else
        NvDsInferDBScanCluster(h, &p, objs, &num);
    NvDsInferDBScanDestroy(h);
    return (int)num;
}

static int cluster_single(const NvInferCfg *cfg, NvDsInferObjectDetectionInfo *objs, int n)
{
    int out;
    if (!cfg || !objs || n <= 0)
        return n < 0 ? 0 : n;
    switch (cfg->cluster_mode) {
        case 0:
            out = group_rect(cfg, objs, n);
            break;
        case 1:
            out = dbscan_run(cfg, objs, n, 0);
            break;
        case 2:
            out = nms_keep(cfg, objs, n);
            break;
        case 3:
            out = dbscan_run(cfg, objs, n, 1);
            out = nms_keep(cfg, objs, out);
            break;
        case 4:
            out = n;
            break;
        default:
            out = nms_keep(cfg, objs, n);
            break;
    }
    if (out > 1)
        qsort(objs, (size_t)out, sizeof *objs, conf_cmp);
    if (cfg->topk > 0 && out > cfg->topk)
        out = cfg->topk;
    return out;
}

int nvinfer_cluster_objects(const NvInferCfg *cfg, NvDsInferObjectDetectionInfo *objs, int n)
{
    const guint cluster_mask = NVINFER_CLASS_NMS_IOU | NVINFER_CLASS_TOPK | NVINFER_CLASS_EPS |
                               NVINFER_CLASS_DBSCAN_SCORE | NVINFER_CLASS_GROUP_THRESHOLD |
                               NVINFER_CLASS_MIN_BOXES;
    gboolean per_class = FALSE;
    if (!cfg || !objs || n <= 0)
        return n < 0 ? 0 : n;
    for (guint c = 0; c < NVINFER_CFG_MAX_CLASS_IDS; c++) {
        if (cfg->class_attrs[c].mask & cluster_mask) {
            per_class = TRUE;
            break;
        }
    }
    if (!per_class)
        return cluster_single(cfg, objs, n);

    NvDsInferObjectDetectionInfo *work = malloc((size_t)n * sizeof *work);
    NvDsInferObjectDetectionInfo *input = malloc((size_t)n * sizeof *input);
    gboolean *done = calloc((size_t)n, sizeof *done);
    if (!work || !input || !done) {
        free(work);
        free(input);
        free(done);
        return cluster_single(cfg, objs, n);
    }
    memcpy(input, objs, (size_t)n * sizeof *input);
    int out = 0;
    for (int i = 0; i < n; i++) {
        if (done[i])
            continue;
        guint class_id = input[i].classId;
        int count = 0;
        for (int j = i; j < n; j++) {
            if (!done[j] && input[j].classId == class_id) {
                work[count++] = input[j];
                done[j] = TRUE;
            }
        }
        NvInferCfg local = *cfg;
        if (class_id < NVINFER_CFG_MAX_CLASS_IDS) {
            const NvInferClassAttrs *a = &cfg->class_attrs[class_id];
            if (a->mask & NVINFER_CLASS_NMS_IOU)
                local.nms_iou = a->nms_iou;
            if (a->mask & NVINFER_CLASS_TOPK)
                local.topk = a->topk;
            if (a->mask & NVINFER_CLASS_EPS)
                local.eps = a->eps;
            if (a->mask & NVINFER_CLASS_DBSCAN_SCORE)
                local.dbscan_min_score = a->dbscan_min_score;
            if (a->mask & NVINFER_CLASS_GROUP_THRESHOLD)
                local.group_threshold = a->group_threshold;
            if (a->mask & NVINFER_CLASS_MIN_BOXES)
                local.min_boxes = a->min_boxes;
        }
        int kept = cluster_single(&local, work, count);
        memcpy(objs + out, work, (size_t)kept * sizeof *work);
        out += kept;
    }
    if (out > 1)
        qsort(objs, (size_t)out, sizeof *objs, conf_cmp);
    free(work);
    free(input);
    free(done);
    return out;
}
