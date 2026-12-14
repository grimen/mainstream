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
#include "nvds_analytics_meta_fill.h"
#include "nvds_analytics_overcrowding.h"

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

/* The public config's time-threshold delays an OC event while the per-frame
 * membership count remains available. A drop below object-threshold resets
 * the continuous interval for the next crowd. PTS is in nanoseconds. */
static void test_overcrowding_time_threshold(void)
{
    StreamInfo s{};
    s.config_width = 640;
    s.config_height = 480;
    OverCrowdingInfo oc{};
    oc.enable = true;
    oc.oc_label = "crowd";
    oc.stream_id = 0;
    oc.time_threshold_in_ms = 2000;
    oc.object_threshold = 2;
    oc.roi_pts = {{0, 0}, {400, 0}, {400, 400}, {0, 400}};
    s.overcrowding_info.push_back(oc);
    auto ctx = NvDsAnalyticCtx::create(s, 0, 640, 480, 0, 8000, 10);
    NvDsOvercrowdingGate gate;

    auto frame = [&](uint64_t pts, int count) {
        NvDsAnalyticProcessParams p;
        p.frmPts = pts;
        p.srcId = 0;
        for (int i = 0; i < count; ++i)
            p.objList.push_back(make_obj(i + 1, 40 + i * 20, 40, 10, 10, 0));
        ctx->processSource(p);
        gate.apply(s, p);
        NvDsAnalyticsFrameMeta meta{};
        nvds_analytics_fill_frame_meta(s, p, 1, meta);
        CHECK(meta.objInROIcnt["crowd"] == p.ocStatus["crowd"].overCrowdingCount,
              "frame meta retains current crowd count");
        CHECK(meta.ocStatus["crowd"] == p.ocStatus["crowd"].overCrowding,
              "frame meta carries delayed event");
        return p.ocStatus["crowd"];
    };

    auto a = frame(1000000000ULL, 2);
    CHECK(a.overCrowdingCount == 2 && !a.overCrowding, "threshold starts with false event");
    auto b = frame(2999000000ULL, 2);
    CHECK(b.overCrowdingCount == 2 && !b.overCrowding, "event waits for full 2000 ms");
    auto c = frame(3000000000ULL, 2);
    CHECK(c.overCrowdingCount == 2 && c.overCrowding, "event fires at 2000 ms");
    auto d = frame(4000000000ULL, 1);
    CHECK(d.overCrowdingCount == 1 && !d.overCrowding, "count drop clears event");
    CHECK(!frame(5000000000ULL, 2).overCrowding, "new crowd starts a new interval");
    CHECK(frame(7000000000ULL, 2).overCrowding, "new interval can mature");
    CHECK(!frame(6000000000ULL, 2).overCrowding, "PTS rewind starts a new interval");
    CHECK(frame(8000000000ULL, 2).overCrowding, "rewound interval can mature");
    CHECK(!frame(9000000000ULL, 0).overCrowding, "empty frame clears event");
    /* GST_CLOCK_TIME_NONE (UINT64_MAX) cannot establish a duration. */
    CHECK(!frame(UINT64_MAX, 2).overCrowding, "UINT64_MAX PTS clears event");

    s.overcrowding_info[0].time_threshold_in_ms = 0;
    gate.reset();
    CHECK(frame(10000000000ULL, 2).overCrowding, "zero threshold is immediate");
}

static void test_analytics_edges_and_osd_disabled(void)
{
    /* Exercise NvDsAnalyticCtx::processSource / destroy via raw pointer, untracked object_id
     * disabling direction & line-crossing, zero-length direction/LC vectors, parallel LC
     * direction, LC starting on the crossing line (mag1==0 -> mag2 branches), parallel object
     * motion with non-extended LC, and disabled dir/lc OSD skipping. */
    StreamInfo s{};
    s.config_width = 640;
    s.config_height = 480;

    DirectionInfo d_zero{};
    d_zero.enable = true;
    d_zero.dir_label = "zero";
    d_zero.x1y1 = {100, 100};
    d_zero.x2y2 = {100, 100};
    d_zero.operate_on_class = {-1};
    s.direction_info.push_back(d_zero);

    DirectionInfo d_off{};
    d_off.enable = false;
    d_off.dir_label = "off";
    d_off.x1y1 = {10, 10};
    d_off.x2y2 = {20, 10};
    s.direction_info.push_back(d_off);

    /* LC 1: zero-length direction vector + parallel to crossing line (det==0 -> 365, 220). */
    LineCrossingInfo lc_par{};
    lc_par.enable = true;
    lc_par.lc_label = "par";
    lc_par.extended = true;
    lc_par.mode = eMode::loose;
    lc_par.operate_on_class = {-1};
    lc_par.lcdir_pts = {{100, 100}, {200, 100}, {100, 200}, {200, 200}};
    s.linecrossing_info.push_back(lc_par);

    /* LC 2: identical direction endpoints (326). */
    LineCrossingInfo lc_zero{};
    lc_zero.enable = true;
    lc_zero.lc_label = "lczero";
    lc_zero.extended = true;
    lc_zero.mode = eMode::loose;
    lc_zero.operate_on_class = {-1};
    lc_zero.lcdir_pts = {{150, 150}, {150, 150}, {100, 200}, {200, 200}};
    s.linecrossing_info.push_back(lc_zero);

    /* LC 3 & 4: xd1,yd1 lies ON the crossing line (mag1==0 -> exercises mag2 pos_to_neg &
     * neg_to_pos at 358-361 and get_dir_vec zero-length at 186). */
    LineCrossingInfo lc_on1{};
    lc_on1.enable = true;
    lc_on1.lc_label = "on1";
    lc_on1.extended = false;
    lc_on1.mode = eMode::loose;
    lc_on1.operate_on_class = {-1};
    lc_on1.lcdir_pts = {{150, 200}, {150, 260}, {100, 200}, {200, 200}};
    s.linecrossing_info.push_back(lc_on1);

    LineCrossingInfo lc_on2{};
    lc_on2.enable = true;
    lc_on2.lc_label = "on2";
    lc_on2.extended = false;
    lc_on2.mode = eMode::loose;
    lc_on2.operate_on_class = {-1};
    lc_on2.lcdir_pts = {{150, 200}, {150, 140}, {100, 200}, {200, 200}};
    s.linecrossing_info.push_back(lc_on2);

    /* LC 5: crosses from positive side to negative side (355). */
    LineCrossingInfo lc_p2n{};
    lc_p2n.enable = true;
    lc_p2n.lc_label = "p2n";
    lc_p2n.extended = false;
    lc_p2n.mode = eMode::loose;
    lc_p2n.operate_on_class = {-1};
    lc_p2n.lcdir_pts = {{150, 260}, {150, 140}, {100, 200}, {200, 200}};
    s.linecrossing_info.push_back(lc_p2n);

    /* Disabled LC for meta_fill OSD skip (line 200). */
    LineCrossingInfo lc_off{};
    lc_off.enable = false;
    lc_off.lc_label = "lcoff";
    lc_off.lcdir_pts = {{10, 10}, {20, 10}, {10, 20}, {20, 20}};
    s.linecrossing_info.push_back(lc_off);

    auto uptr = NvDsAnalyticCtx::create(s, 0, 640, 480, 0, 8000, 10);
    NvDsAnalyticCtx *raw = uptr.release();

    /* Untracked object triggers 685-686 and 758-759. */
    NvDsAnalyticProcessParams p;
    p.srcId = 0;
    p.frmPts = 1000000;
    p.objList.push_back(make_obj(0xFFFFFFFFFFFFFFFFULL, 140, 180, 20, 20, 0));
    raw->NvDsAnalyticCtx::processSource(p);

    /* OSD fill skips disabled direction & disabled line-crossing. */
    NvDsAnalyticsOsdParams osdp{};
    osdp.osd_mode = 2;
    osdp.font_size = 12;
    osdp.display_obj_cnt = true;
    NvDsAnalyticsOsd osd_out{};
    nvds_analytics_fill_frame_osd(s, p, osdp, osd_out);
    CHECK(!osd_out.labels.empty(), "OSD produced count/label entries");

    raw->destroy();

    /* Parallel / near-parallel trajectory against non-extended horizontal LC y=200:
     * huge dx with dy=1 produces |det| < 1e-5 in get_intersection_point -> hits 246. */
    StreamInfo s2{};
    s2.config_width = 640;
    s2.config_height = 480;
    ROIInfo roi_off{};
    roi_off.enable = false;
    roi_off.roi_label = "r_off";
    roi_off.roi_pts = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    s2.roi_info.push_back(roi_off);
    ROIInfo roi_on = roi_off;
    roi_on.enable = true;
    roi_on.roi_label = "r_on";
    roi_on.operate_on_class = {-1};
    s2.roi_info.push_back(roi_on);
    OverCrowdingInfo oc_off{};
    oc_off.enable = false;
    oc_off.oc_label = "oc_off";
    oc_off.roi_pts = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    s2.overcrowding_info.push_back(oc_off);
    DirectionInfo dir_on{};
    dir_on.enable = true;
    dir_on.dir_label = "down";
    dir_on.operate_on_class = {-1};
    dir_on.x1y1 = {100, 100};
    dir_on.x2y2 = {100, 200};
    s2.direction_info.push_back(dir_on);
    LineCrossingInfo lc_horiz{};
    lc_horiz.enable = true;
    lc_horiz.lc_label = "h";
    lc_horiz.extended = false;
    lc_horiz.mode = eMode::loose;
    lc_horiz.operate_on_class = {-1};
    lc_horiz.lcdir_pts = {{150, 150}, {150, 250}, {100, 200}, {200, 200}};
    s2.linecrossing_info.push_back(lc_horiz);
    auto ctx2 = NvDsAnalyticCtx::create(s2, 0, 640, 480, 0, 8000, 15);
    /* Object 99: 4 frames at (10, 194, w=10, h=10) -> bottom-center (15, 199), then frame 4 jumps
     * to (200010, 195, w=10, h=10) -> bottom-center (200015, 200): dx=200000, dy=1 -> |det|<1e-5.
     */
    for (int f = 0; f < 5; ++f) {
        NvDsAnalyticProcessParams pp;
        pp.srcId = 0;
        pp.frmPts = (uint64_t)(f + 1) * 33000000ULL;
        uint32_t lx = (f < 4) ? 10u : 200010u;
        uint32_t ty = (f < 4) ? 194u : 195u;
        pp.objList.push_back(make_obj(99, lx, ty, 10, 10, 0));
        ctx2->processSource(pp);
        if (f == 4) {
            NvDsAnalyticsFrameMeta fm{};
            nvds_analytics_fill_frame_meta(s2, pp, 1, fm);
            CHECK(fm.objInROIcnt.count("r_on") == 1, "frame meta filled enabled ROI");
        }
    }
    /* Object 100: stationary for 18 frames (> hist=15) -> hits STOPPED (690-691).
     * Object 101: same center (curr_x==prev_x, curr_y==prev_y) while height jumps by 160 on frame
     * 11 (10 < frmCnt=12 <= hist=15) so max_disp > 3000 while CheckDirection sees cx==px && cy==py
     * -> hits 870! */
    for (int f = 0; f < 18; ++f) {
        NvDsAnalyticProcessParams pp;
        pp.srcId = 0;
        pp.frmPts = (uint64_t)(f + 20) * 33000000ULL;
        pp.objList.push_back(make_obj(100, 50, 50, 20, 20, 0));
        uint32_t h101 = (f < 11) ? 20u : 180u;
        uint32_t top101 = 200u - h101 / 2u; /* keeps center curr_y = top + h/2 == 200 constant! */
        pp.objList.push_back(make_obj(101, 300, top101, 20, h101, 0));
        ctx2->processSource(pp);
    }
}

int main(void)
{
    test_roi_inside_outside();
    test_inverse_roi();
    test_overcrowding();
    test_overcrowding_time_threshold();
    test_analytics_edges_and_osd_disabled();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_analytics: ok\n");
    return 0;
}
