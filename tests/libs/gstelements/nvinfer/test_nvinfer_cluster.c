/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer clustering. Contract: includes/nvdsinfer_dbscan.h + DS cluster-mode
 * table (0 groupRectangles, 1 DBSCAN mean, 2 NMS, 3 hybrid then NMS, 4 none)
 * + OpenCV groupRectangles / Gst-nvinfer class-attrs (group-threshold=0
 * disables; size > groupThreshold survives; SimilarRects via eps). Written
 * from those docs + nvinfer-config-keys.txt, not from nvinfer_cluster.c.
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
          "nms-iou-threshold=0.5\ntopk=20\ngroup-threshold=1\n",
          f);
    fclose(f);

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    CHECK(cfg.group_threshold == 0, "group-threshold default 0");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, NULL), "parse");
    CHECK(cfg.cluster_mode == 1, "cluster-mode=1");
    CHECK(cfg.eps > 0.39f && cfg.eps < 0.41f, "eps");
    CHECK(cfg.dbscan_min_score > 0.24f && cfg.dbscan_min_score < 0.26f, "dbscan-min-score");
    CHECK(cfg.group_threshold == 1, "group-threshold=1");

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

    /* cluster-mode=0: OpenCV groupRectangles. groupThreshold is min extra
     * neighbors (group of size > T survives). DS: group-threshold=0 disables.
     * Mean box, not NMS winner. */
    two_overlap(&o[0], &o[1]);
    cfg.cluster_mode = 0;
    cfg.group_threshold = 1;
    cfg.eps = 0.2f;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 1, "mode 0 merges overlap");
    CHECK(o[0].left > 0.4f && o[0].left < 0.6f, "mode 0 mean left (not NMS 0)");
    CHECK(o[0].top > 0.4f && o[0].top < 0.6f, "mode 0 mean top (not NMS 0)");
    CHECK(o[0].width > 9.5f && o[0].width < 10.5f, "mode 0 mean width");
    CHECK(o[0].classId == 0, "mode 0 keeps classId");

    o[0] = box(0, 0.f, 0.f, 10.f, 10.f, 0.9f);
    o[1] = box(0, 1.f, 1.f, 10.f, 10.f, 0.8f);
    o[2] = box(1, 0.f, 0.f, 10.f, 10.f, 0.7f);
    o[3] = box(1, 1.f, 1.f, 10.f, 10.f, 0.6f);
    CHECK(nvinfer_cluster_objects(&cfg, o, 4) == 2, "mode 0 different classId never merge");
    {
        int saw0 = 0, saw1 = 0, k;
        for (k = 0; k < 2; k++) {
            if (o[k].classId == 0)
                saw0 = 1;
            if (o[k].classId == 1)
                saw1 = 1;
        }
        CHECK(saw0 && saw1, "mode 0 both classes survive");
    }

    two_overlap(&o[0], &o[1]);
    cfg.group_threshold = 0;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 2, "mode 0 group-threshold=0 disables");

    o[0] = box(0, 0.f, 0.f, 10.f, 10.f, 0.9f);
    o[1] = box(0, 50.f, 50.f, 10.f, 10.f, 0.8f);
    cfg.group_threshold = 1;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 0, "mode 0 drops singleton groups");

    two_overlap(&o[0], &o[1]);
    cfg.cluster_mode = 2;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 1, "mode 2 still NMS");
    CHECK(o[0].left < 0.01f && o[0].top < 0.01f, "mode 2 keeps winner coords");
    CHECK(o[0].detectionConfidence > 0.85f, "mode 2 keeps higher conf");

    /* class-attrs-N topk and IoU apply within each class, as in A2 fixture
     * 139; an override for class 0 must leave class 1's NMS policy intact. */
    cfg.cluster_mode = 4;
    cfg.topk = 20;
    cfg.class_attrs[0].mask = NVINFER_CLASS_TOPK;
    cfg.class_attrs[0].topk = 1;
    o[0] = box(0, 0, 0, 10, 10, 0.9f);
    o[1] = box(0, 50, 50, 10, 10, 0.8f);
    o[2] = box(1, 0, 0, 10, 10, 0.7f);
    o[3] = box(1, 50, 50, 10, 10, 0.6f);
    CHECK(nvinfer_cluster_objects(&cfg, o, 4) == 3, "per-class topk retains class 1 pair");
    cfg.cluster_mode = 2;
    cfg.class_attrs[0].mask = NVINFER_CLASS_NMS_IOU;
    cfg.class_attrs[0].nms_iou = 0.9f;
    o[0] = box(0, 0, 0, 10, 10, 0.9f);
    o[1] = box(0, 1, 1, 10, 10, 0.8f);
    o[2] = box(1, 0, 0, 10, 10, 0.7f);
    o[3] = box(1, 1, 1, 10, 10, 0.6f);
    CHECK(nvinfer_cluster_objects(&cfg, o, 4) == 3,
          "per-class NMS threshold overrides only class 0");
    cfg.class_attrs[0].mask = 0;

    /* group_rect nested-box suppression: a small inner cluster with fewer boxes is eaten by
     * a larger enclosing cluster of the same class. */
    NvDsInferObjectDetectionInfo nested[8];
    for (int i = 0; i < 4; i++)
        nested[i] = box(0, 10.f + (float)i * 0.5f, 10.f, 100.f, 100.f, 0.9f);
    for (int i = 0; i < 2; i++)
        nested[4 + i] = box(0, 30.f + (float)i * 0.2f, 30.f, 20.f, 20.f, 0.8f);
    cfg.cluster_mode = 0;
    cfg.group_threshold = 1;
    cfg.eps = 0.2f;
    CHECK(nvinfer_cluster_objects(&cfg, nested, 6) == 1,
          "group_rect eats smaller nested cluster inside larger cluster");

    /* Unknown cluster_mode falls back to NMS. */
    two_overlap(&o[0], &o[1]);
    cfg.cluster_mode = 99;
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 1, "unknown cluster_mode falls back to NMS");

    /* Per-class eps, dbscan_min_score, and group_threshold overrides are applied cleanly. */
    cfg.cluster_mode = 0;
    cfg.class_attrs[0].mask =
        NVINFER_CLASS_EPS | NVINFER_CLASS_DBSCAN_SCORE | NVINFER_CLASS_GROUP_THRESHOLD;
    cfg.class_attrs[0].eps = 0.2f;
    cfg.class_attrs[0].dbscan_min_score = 0.1f;
    cfg.class_attrs[0].group_threshold = 1;
    two_overlap(&o[0], &o[1]);
    CHECK(nvinfer_cluster_objects(&cfg, o, 2) == 1,
          "per-class eps/dbscan_min_score/group_threshold overrides apply");
    cfg.class_attrs[0].mask = 0;

    nvinfer_cfg_clear(&cfg);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvinfer cluster: ok\n");
    return 0;
}
