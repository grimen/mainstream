/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for NvDsAnalyticCtx — from includes/nvds_analytics_meta.h
 * and src/utils/nvds_analytics/README (ROI in/out, overcrowding, objCnt)
 * written BEFORE wiring the gst element.
 */
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "nvds_analytics.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static StreamInfo make_roi_stream(const char *label, bool inverse)
{
    StreamInfo s;
    s.config_width = 640;
    s.config_height = 480;
    ROIInfo r;
    r.enable = true;
    r.roi_label = label;
    r.inverse_roi = inverse;
    r.stream_id = 0;
    r.roi_pts = {{50, 50}, {250, 50}, {250, 250}, {50, 250}};
    s.roi_info.push_back(r);
    return s;
}

static ObjInf make_obj(uint64_t id, uint32_t l, uint32_t t, uint32_t w, uint32_t h, int32_t cls)
{
    ObjInf o;
    o.left = l;
    o.top = t;
    o.width = w;
    o.height = h;
    o.object_id = id;
    o.class_id = cls;
    return o;
}

static void test_roi_inside_outside(void)
{
    StreamInfo stream = make_roi_stream("zoneA", false);
    auto ctx = NvDsAnalyticCtx::create(stream, 0, 640, 480, 1000, 8000, 10);
    CHECK(ctx != nullptr, "create");

    NvDsAnalyticProcessParams p;
    p.srcId = 0;
    p.frmPts = 33000000;
    p.objList.push_back(make_obj(1, 140, 140, 20, 20, 0)); /* center ~150,150 in rect */
    ctx->processSource(p);
    CHECK(!p.objList[0].roiStatus.empty(), "inside ROI has label");
    CHECK(p.objList[0].roiStatus[0] == "zoneA", "label zoneA");
    CHECK(p.objInROIcnt["zoneA"] >= 1, "objInROIcnt");
    CHECK(p.objCnt[0] >= 1, "objCnt class 0");

    NvDsAnalyticProcessParams q;
    q.srcId = 0;
    q.frmPts = 66000000;
    q.objList.push_back(make_obj(2, 0, 0, 8, 8, 0)); /* far outside */
    ctx->processSource(q);
    CHECK(q.objList[0].roiStatus.empty(), "outside ROI empty");
}

static void test_inverse_roi(void)
{
    StreamInfo stream = make_roi_stream("outA", true);
    auto ctx = NvDsAnalyticCtx::create(stream, 0, 640, 480, 1000, 8000, 10);
    NvDsAnalyticProcessParams p;
    p.srcId = 0;
    p.frmPts = 1000000;
    p.objList.push_back(make_obj(7, 0, 0, 8, 8, 0));
    ctx->processSource(p);
    CHECK(!p.objList[0].roiStatus.empty(), "inverse: outside counts as in");
}

static void test_overcrowding(void)
{
    StreamInfo s;
    s.config_width = 640;
    s.config_height = 480;
    OverCrowdingInfo oc;
    oc.enable = true;
    oc.oc_label = "crowd";
    oc.stream_id = 0;
    oc.time_threshold_in_ms = 0;
    oc.object_threshold = 2;
    oc.roi_pts = {{0, 0}, {400, 0}, {400, 400}, {0, 400}};
    s.overcrowding_info.push_back(oc);
    auto ctx = NvDsAnalyticCtx::create(s, 0, 640, 480, 1000, 8000, 10);
    NvDsAnalyticProcessParams p;
    p.srcId = 0;
    p.frmPts = 2000000;
    p.objList.push_back(make_obj(1, 40, 40, 10, 10, 0));
    p.objList.push_back(make_obj(2, 80, 80, 10, 10, 0));
    ctx->processSource(p);
    CHECK(p.ocStatus["crowd"].overCrowdingCount >= 2, "oc count");
    CHECK(p.ocStatus["crowd"].overCrowding == true, "oc flag");
    CHECK(!p.objList[0].ocStatus.empty(), "obj ocStatus");
}

int main(void)
{
    test_roi_inside_outside();
    test_inverse_roi();
    test_overcrowding();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_analytics: ok\n");
    return 0;
}
