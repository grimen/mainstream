/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Conformance for libnvds_inferutils. Derived from includes/nvdsinfer_dbscan.h
 * (+ NvDsInferObjectDetectionInfo in nvdsinfer.h) BEFORE implementation.
 *
 * Contract points:
 *   - Create returns a handle; Destroy releases it (NULL destroy is safe)
 *   - Cluster merges overlapping same-class boxes in place; numObjects shrinks
 *   - Cluster mean-normalizes proposals in a cluster (header: Cluster vs Hybrid)
 *   - ClusterHybrid does not mean-normalize; outputs stay as proposals for NMS
 *   - enableATHRFilter drops clusters with sqrt(clusterArea)/n > thresholdATHR
 *   - minBoxes / minScore drop neighborhoods that fail the documented thresholds
 *   - Different classId never merge; empty array and bad args are no-ops
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "nvdsinfer_dbscan.h"

static int g_fail;
static int g_fail_malloc_at = 0;
static int g_fail_calloc_at = 0;

void *__real_malloc(size_t sz);
void *__wrap_malloc(size_t sz)
{
    if (g_fail_malloc_at > 0 && --g_fail_malloc_at == 0)
        return NULL;
    return __real_malloc(sz);
}

void *__real_calloc(size_t nm, size_t sz);
void *__wrap_calloc(size_t nm, size_t sz)
{
    if (g_fail_calloc_at > 0 && --g_fail_calloc_at == 0)
        return NULL;
    return __real_calloc(nm, sz);
}
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

_Static_assert(offsetof(NvDsInferDBScanClusteringParams, eps) == 0, "eps first");
_Static_assert(offsetof(NvDsInferObjectDetectionInfo, classId) == 0, "classId first");
_Static_assert(offsetof(NvDsInferObjectDetectionInfo, left) == sizeof(unsigned int),
               "left after id");

static int near(float a, float b)
{
    float d = a > b ? a - b : b - a;
    return d <= 1e-4f;
}

static NvDsInferObjectDetectionInfo make_box(unsigned int class_id, float left, float top,
                                             float width, float height, float conf)
{
    NvDsInferObjectDetectionInfo o;
    memset(&o, 0, sizeof o);
    o.classId = class_id;
    o.left = left;
    o.top = top;
    o.width = width;
    o.height = height;
    o.detectionConfidence = conf;
    o.rotation_angle = 0.f;
    return o;
}

static NvDsInferDBScanClusteringParams params_base(void)
{
    NvDsInferDBScanClusteringParams p;
    memset(&p, 0, sizeof p);
    p.eps = 0.5f;
    p.minBoxes = 1;
    p.enableATHRFilter = 0;
    p.thresholdATHR = 60.f;
    p.minScore = 0.f;
    return p;
}

static int boxes_equal(const NvDsInferObjectDetectionInfo *a, const NvDsInferObjectDetectionInfo *b)
{
    return a->classId == b->classId && near(a->left, b->left) && near(a->top, b->top) &&
           near(a->width, b->width) && near(a->height, b->height) &&
           near(a->detectionConfidence, b->detectionConfidence) &&
           near(a->rotation_angle, b->rotation_angle);
}

static int array_contains(const NvDsInferObjectDetectionInfo *hay, size_t n,
                          const NvDsInferObjectDetectionInfo *needle)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (boxes_equal(&hay[i], needle))
            return 1;
    }
    return 0;
}

static void test_create_destroy(void)
{
    NvDsInferDBScanHandle h = NvDsInferDBScanCreate();
    CHECK(h != NULL, "Create returns a handle");
    NvDsInferDBScanDestroy(h);
    NvDsInferDBScanDestroy(NULL);
}

static void test_cluster_merges_overlapping_same_class(void)
{
    NvDsInferDBScanHandle h = NvDsInferDBScanCreate();
    NvDsInferDBScanClusteringParams p = params_base();
    NvDsInferObjectDetectionInfo objects[2];
    size_t n = 2;
    float mean_left, mean_top, mean_conf;

    objects[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    objects[1] = make_box(0, 12.f, 12.f, 20.f, 20.f, 0.5f);
    mean_left = (10.f + 12.f) / 2.f;
    mean_top = (10.f + 12.f) / 2.f;
    mean_conf = (0.9f + 0.5f) / 2.f;

    NvDsInferDBScanCluster(h, &p, objects, &n);
    CHECK(n == 1, "overlapping same-class boxes merge; numObjects shrinks");
    CHECK(objects[0].classId == 0, "class preserved");
    CHECK(near(objects[0].left, mean_left), "Cluster mean-normalizes left");
    CHECK(near(objects[0].top, mean_top), "Cluster mean-normalizes top");
    CHECK(near(objects[0].width, 20.f), "Cluster mean-normalizes width");
    CHECK(near(objects[0].height, 20.f), "Cluster mean-normalizes height");
    CHECK(near(objects[0].detectionConfidence, mean_conf), "Cluster mean-normalizes confidence");
    NvDsInferDBScanDestroy(h);
}

static void test_cluster_keeps_far_and_other_class(void)
{
    NvDsInferDBScanHandle h = NvDsInferDBScanCreate();
    NvDsInferDBScanClusteringParams p = params_base();
    NvDsInferObjectDetectionInfo far_boxes[2];
    NvDsInferObjectDetectionInfo mixed[2];
    size_t n;

    far_boxes[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    far_boxes[1] = make_box(0, 200.f, 200.f, 20.f, 20.f, 0.8f);
    n = 2;
    NvDsInferDBScanCluster(h, &p, far_boxes, &n);
    CHECK(n == 2, "non-overlapping same-class boxes stay separate");

    mixed[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    mixed[1] = make_box(1, 11.f, 11.f, 20.f, 20.f, 0.8f);
    n = 2;
    NvDsInferDBScanCluster(h, &p, mixed, &n);
    CHECK(n == 2, "overlapping different-class boxes do not merge");
    NvDsInferDBScanDestroy(h);
}

static void test_hybrid_does_not_mean_normalize(void)
{
    NvDsInferDBScanHandle h = NvDsInferDBScanCreate();
    NvDsInferDBScanClusteringParams p = params_base();
    NvDsInferObjectDetectionInfo cluster_in[2];
    NvDsInferObjectDetectionInfo hybrid_in[2];
    NvDsInferObjectDetectionInfo orig[2];
    size_t n_cluster = 2;
    size_t n_hybrid = 2;
    float mean_left = (10.f + 12.f) / 2.f;
    float mean_top = (10.f + 12.f) / 2.f;
    size_t i;
    int hybrid_is_mean;

    orig[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    orig[1] = make_box(0, 12.f, 12.f, 20.f, 20.f, 0.5f);
    cluster_in[0] = orig[0];
    cluster_in[1] = orig[1];
    hybrid_in[0] = orig[0];
    hybrid_in[1] = orig[1];

    NvDsInferDBScanCluster(h, &p, cluster_in, &n_cluster);
    NvDsInferDBScanClusterHybrid(h, &p, hybrid_in, &n_hybrid);

    CHECK(n_cluster == 1, "Cluster collapses the neighborhood");
    CHECK(near(cluster_in[0].left, mean_left) && near(cluster_in[0].top, mean_top),
          "Cluster output is the mean of the cluster");

    /* Header: Hybrid merges close neighbors only; mean normalization is not performed. */
    hybrid_is_mean = 0;
    if (n_hybrid == 1 && near(hybrid_in[0].left, mean_left) && near(hybrid_in[0].top, mean_top) &&
        near(hybrid_in[0].detectionConfidence, (0.9f + 0.5f) / 2.f)) {
        hybrid_is_mean = 1;
    }
    CHECK(!hybrid_is_mean, "Hybrid does not mean-normalize the way Cluster does");
    CHECK(n_hybrid >= 1, "Hybrid keeps at least the clustered proposals");
    for (i = 0; i < n_hybrid; i++) {
        CHECK(array_contains(orig, 2, &hybrid_in[i]),
              "Hybrid outputs original proposals, not the cluster mean");
    }
    NvDsInferDBScanDestroy(h);
}

static void test_athr_filter(void)
{
    NvDsInferDBScanHandle h = NvDsInferDBScanCreate();
    NvDsInferDBScanClusteringParams p = params_base();
    NvDsInferObjectDetectionInfo kept[3];
    NvDsInferObjectDetectionInfo dropped[3];
    size_t n;

    /* Tight 20x20 cluster: sqrt(area)/3 ≈ 6.7, below the Apache 60 threshold. */
    p.enableATHRFilter = 1;
    p.thresholdATHR = 60.f;
    p.minBoxes = 1;
    kept[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    kept[1] = make_box(0, 11.f, 11.f, 20.f, 20.f, 0.8f);
    kept[2] = make_box(0, 12.f, 12.f, 20.f, 20.f, 0.7f);
    n = 3;
    NvDsInferDBScanCluster(h, &p, kept, &n);
    CHECK(n == 1, "ATHR keeps a compact cluster (sqrt(area)/n below threshold)");

    /* Three large overlapping boxes: sqrt(400*400)/3 ≈ 133 > 60. */
    dropped[0] = make_box(0, 0.f, 0.f, 400.f, 400.f, 0.9f);
    dropped[1] = make_box(0, 20.f, 20.f, 400.f, 400.f, 0.8f);
    dropped[2] = make_box(0, 40.f, 40.f, 400.f, 400.f, 0.7f);
    n = 3;
    NvDsInferDBScanCluster(h, &p, dropped, &n);
    CHECK(n == 0, "ATHR drops a large-area cluster when enableATHRFilter is set");

    p.enableATHRFilter = 0;
    dropped[0] = make_box(0, 0.f, 0.f, 400.f, 400.f, 0.9f);
    dropped[1] = make_box(0, 20.f, 20.f, 400.f, 400.f, 0.8f);
    dropped[2] = make_box(0, 40.f, 40.f, 400.f, 400.f, 0.7f);
    n = 3;
    NvDsInferDBScanCluster(h, &p, dropped, &n);
    CHECK(n == 1, "same large cluster is kept when ATHR filter is off");
    NvDsInferDBScanDestroy(h);
}

static void test_min_boxes_and_score(void)
{
    NvDsInferDBScanHandle h = NvDsInferDBScanCreate();
    NvDsInferDBScanClusteringParams p = params_base();
    NvDsInferObjectDetectionInfo objects[3];
    NvDsInferObjectDetectionInfo hybrid[3];
    size_t n;

    p.minBoxes = 3;
    objects[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    objects[1] = make_box(0, 200.f, 200.f, 20.f, 20.f, 0.8f);
    n = 2;
    NvDsInferDBScanCluster(h, &p, objects, &n);
    CHECK(n == 0, "minBoxes=3 treats isolated boxes as noise");

    objects[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    objects[1] = make_box(0, 11.f, 11.f, 20.f, 20.f, 0.8f);
    objects[2] = make_box(0, 12.f, 12.f, 20.f, 20.f, 0.7f);
    n = 3;
    NvDsInferDBScanCluster(h, &p, objects, &n);
    CHECK(n == 1, "minBoxes=3 keeps a 3-box neighborhood");

    hybrid[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    hybrid[1] = make_box(0, 11.f, 11.f, 20.f, 20.f, 0.8f);
    hybrid[2] = make_box(0, 12.f, 12.f, 20.f, 20.f, 0.7f);
    n = 3;
    NvDsInferDBScanClusterHybrid(h, &p, hybrid, &n);
    CHECK(n == 3, "Hybrid keeps the three original proposals (no mean collapse)");

    p.minBoxes = 1;
    p.minScore = 0.5f;
    objects[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.1f);
    objects[1] = make_box(0, 11.f, 11.f, 20.f, 20.f, 0.1f);
    objects[2] = make_box(0, 12.f, 12.f, 20.f, 20.f, 0.1f);
    n = 3;
    NvDsInferDBScanCluster(h, &p, objects, &n);
    CHECK(n == 0, "minScore drops a neighborhood whose confidence sum is below threshold");
    NvDsInferDBScanDestroy(h);
}

static void test_empty_and_bad_args(void)
{
    NvDsInferDBScanHandle h = NvDsInferDBScanCreate();
    NvDsInferDBScanClusteringParams p = params_base();
    NvDsInferObjectDetectionInfo objects[2];
    NvDsInferObjectDetectionInfo orig[2];
    size_t n = 0;
    size_t n2;

    NvDsInferDBScanCluster(h, &p, NULL, &n);
    CHECK(n == 0, "Cluster empty array (NULL objects) is a no-op");
    NvDsInferDBScanClusterHybrid(h, &p, NULL, &n);
    CHECK(n == 0, "ClusterHybrid empty array is a no-op");

    objects[0] = make_box(0, 10.f, 10.f, 20.f, 20.f, 0.9f);
    objects[1] = make_box(0, 12.f, 12.f, 20.f, 20.f, 0.5f);
    orig[0] = objects[0];
    orig[1] = objects[1];
    n = 0;
    NvDsInferDBScanCluster(h, &p, objects, &n);
    CHECK(n == 0, "zero-length array stays empty");

    n2 = 2;
    NvDsInferDBScanCluster(NULL, &p, objects, &n2);
    CHECK(n2 == 2 && boxes_equal(&objects[0], &orig[0]) && boxes_equal(&objects[1], &orig[1]),
          "NULL handle does not mutate the array");
    NvDsInferDBScanCluster(h, NULL, objects, &n2);
    CHECK(n2 == 2 && boxes_equal(&objects[0], &orig[0]), "NULL params does not mutate the array");
    NvDsInferDBScanCluster(h, &p, NULL, &n2);
    CHECK(n2 == 2, "NULL objects with numObjects>0 is a no-op");
    NvDsInferDBScanCluster(h, &p, objects, NULL);
    CHECK(boxes_equal(&objects[0], &orig[0]) && boxes_equal(&objects[1], &orig[1]),
          "NULL numObjects does not mutate the array");
    NvDsInferDBScanClusterHybrid(NULL, &p, objects, &n2);
    NvDsInferDBScanClusterHybrid(h, NULL, objects, &n2);
    NvDsInferDBScanClusterHybrid(h, &p, NULL, &n2);
    NvDsInferDBScanClusterHybrid(h, &p, objects, NULL);
    CHECK(n2 == 2 && boxes_equal(&objects[0], &orig[0]), "Hybrid bad-args are no-ops");
    NvDsInferDBScanDestroy(h);
}

static void test_edges_chain_and_oom(void)
{
    NvDsInferDBScanHandle h = NvDsInferDBScanCreate();
    NvDsInferDBScanClusteringParams p = params_base();
    size_t n;

    /* minBoxes == 0 is a no-op. */
    p.minBoxes = 0;
    NvDsInferObjectDetectionInfo b0 = make_box(0, 0.f, 0.f, 10.f, 10.f, 0.9f);
    n = 1;
    NvDsInferDBScanCluster(h, &p, &b0, &n);
    CHECK(n == 1, "minBoxes==0 leaves array unchanged");

    /* Zero-area boxes -> box_iou union <= 0 returns 0. */
    p = params_base();
    p.minBoxes = 1;
    p.eps = 0.5f;
    NvDsInferObjectDetectionInfo zeros[2] = {make_box(0, 0.f, 0.f, 0.f, 0.f, 0.9f),
                                             make_box(0, 0.f, 0.f, 0.f, 0.f, 0.9f)};
    n = 2;
    NvDsInferDBScanCluster(h, &p, zeros, &n);
    CHECK(n == 0, "zero-area boxes never form a self-overlapping cluster");

    /* Transitive DBSCAN chain A--B--C (A overlaps B, B overlaps C, A disjoint C) plus far noise
     * box D: exercises transitive queue expansion and noise skipping in Cluster & ClusterHybrid. */
    p = params_base();
    p.minBoxes = 2;
    p.eps = 0.75f;
    p.minScore = 0.1f;
    NvDsInferObjectDetectionInfo chain[4] = {
        make_box(0, 0.f, 0.f, 20.f, 20.f, 0.9f), make_box(0, 10.f, 0.f, 20.f, 20.f, 0.9f),
        make_box(0, 20.f, 0.f, 20.f, 20.f, 0.9f), make_box(0, 500.f, 500.f, 10.f, 10.f, 0.9f)};
    NvDsInferObjectDetectionInfo chain_copy[4];
    memcpy(chain_copy, chain, sizeof chain);
    n = 4;
    NvDsInferDBScanCluster(h, &p, chain, &n);
    CHECK(n == 1, "Cluster merges transitive chain A-B-C and drops noise D");

    n = 4;
    NvDsInferDBScanClusterHybrid(h, &p, chain_copy, &n);
    CHECK(n == 3, "ClusterHybrid keeps A, B, C and drops noise D");

    /* OOM in stage-1 workspace allocation and stage-2 cluster summary allocation. */
    memcpy(chain_copy, chain, sizeof chain);
    n = 4;
    g_fail_malloc_at = 1;
    NvDsInferDBScanCluster(h, &p, chain_copy, &n);
    g_fail_malloc_at = 0;
    CHECK(n == 4, "stage-1 malloc OOM aborts without mutating count");

    n = 4;
    g_fail_calloc_at = 2;
    NvDsInferDBScanCluster(h, &p, chain_copy, &n);
    g_fail_calloc_at = 0;
    CHECK(n == 4, "stage-2 calloc OOM aborts without mutating count");

    NvDsInferDBScanDestroy(h);
}

int main(void)
{
    test_create_destroy();
    test_cluster_merges_overlapping_same_class();
    test_cluster_keeps_far_and_other_class();
    test_hybrid_does_not_mean_normalize();
    test_athr_filter();
    test_min_boxes_and_score();
    test_empty_and_bad_args();
    test_edges_chain_and_oom();
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all inferutils conformance tests passed\n");
    return 0;
}
