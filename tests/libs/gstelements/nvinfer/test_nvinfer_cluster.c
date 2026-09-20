/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer clustering. Contract: includes/nvdsinfer_dbscan.h + DS cluster-mode
 * table (0/2 NMS, 1 DBSCAN mean, 3 hybrid then NMS, 4 none). Written before
 * nvinfer_cluster.c.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "nvinfer_cfg.h"
#include "nvinfer_cluster.h"

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static NvDsInferObjectDetectionInfo box(unsigned id, float l, float t, float w, float h, float c)
{
    NvDsInferObjectDetectionInfo o;
    memset(&o, 0, sizeof o);
    o.classId = id;
    o.left = l;
    o.top = t;
    o.width = w;
    o.height = h;
    o.detectionConfidence = c;
    return o;
}

static void two_overlap(NvDsInferObjectDetectionInfo *a, NvDsInferObjectDetectionInfo *b)
{
    /* IoU ≈ 0.68 — neighbors at eps=0.5, NMS at nms_iou=0.5 */
    *a = box(0, 0.f, 0.f, 10.f, 10.f, 0.9f);
    *b = box(0, 1.f, 1.f, 10.f, 10.f, 0.8f);
}

int main(void)
{
    char dir[] = "/tmp/nvinfer-dbscan-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256];
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "ini");
    fputs("[property]\ncluster-mode=1\n[class-attrs-all]\neps=0.4\ndbscan-min-score=0.25\n"
          "nms-iou-threshold=0.5\ntopk=20\n",
          f);
    fclose(f);

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, NULL), "parse");
    CHECK(cfg.cluster_mode == 1, "cluster-mode=1");
    CHECK(cfg.eps > 0.39f && cfg.eps < 0.41f, "eps");
    CHECK(cfg.dbscan_min_score > 0.24f && cfg.dbscan_min_score < 0.26f, "dbscan-min-score");

    NvDsInferObjectDetectionInfo o[4];
    two_overlap(&o[0], &o[1]);
    cfg.cluster_mode = 4;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 2, "mode 4 keeps both");

    two_overlap(&o[0], &o[1]);
    cfg.cluster_mode = 2;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 1, "mode 2 NMS drops overlap");
    CHECK(o[0].detectionConfidence > 0.85f, "NMS keeps higher conf");

    two_overlap(&o[0], &o[1]);
    cfg.cluster_mode = 1;
    cfg.eps = 0.5f;
    cfg.dbscan_min_score = 0.f;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 1, "mode 1 DBSCAN merges overlap");

    o[0] = box(0, 0.f, 0.f, 10.f, 10.f, 0.9f);
    o[1] = box(0, 50.f, 50.f, 10.f, 10.f, 0.8f);
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 2, "mode 1 keeps far boxes");

    two_overlap(&o[0], &o[1]);
    o[1].classId = 1;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 2, "different classId never merge");

    two_overlap(&o[0], &o[1]);
    cfg.cluster_mode = 3;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 1, "mode 3 hybrid+NMS");

    nvinfer_cfg_clear(&cfg);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvinfer cluster: ok\n");
    return 0;
}
