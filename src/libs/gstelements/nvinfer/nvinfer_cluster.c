/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer cluster-mode dispatch. DBSCAN via libnvds_inferutils
 * (includes/nvdsinfer_dbscan.h). cluster-mode=0 has no OpenCV groupRectangles
 * here; it uses NMS like mode 2.
 */
#include "nvinfer_cluster.h"

#include "nvdsinfer_dbscan.h"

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
    p->minBoxes = 1;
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

int nvinfer_cluster_objects(const NvInferCfg *cfg, NvDsInferObjectDetectionInfo *objs, int n)
{
    int out;
    if (!cfg || !objs || n <= 0)
        return n < 0 ? 0 : n;
    switch (cfg->cluster_mode) {
        case 1:
            out = dbscan_run(cfg, objs, n, 0);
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
