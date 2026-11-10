/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Line-crossing / direction contract tests: NvDsAnalyticCtx results and how
 * they map onto the public meta in includes/nvds_analytics_meta.h.
 *
 * Contract sources (Apache-2.0 / public only):
 *  - includes/nvds_analytics_meta.h: lcStatus = "line crossing labels which
 *    object has crossed", dirStatus = "direction string", objLCCurrCnt =
 *    "count of line crossing in current frame", objLCCumCnt = "cumulative
 *    count", unique_id on both structs.
 *  - sample config_nvdsanalytics.txt: line-crossing-<label> is a direction
 *    (x1;y1 -> x2;y2) plus a line; extended=0 only counts crossings on the
 *    configured segment, extended=1 counts the whole (infinite) line; class-id.
 *  - Apache gstnvdsanalytics.cpp: every enabled line is written into the
 *    frame meta counts (lines nobody crossed read 0); the obj meta is only
 *    attached when the object has a status string or an OC membership.
 */
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "nvds_analytics.h"
#include "nvds_analytics_meta_fill.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef std::vector<std::pair<int, int>> Pts;

static const uint64_t FRAME_NS = 33333333ull;

/* nvdsanalytics creates each per-stream ctx with (win, 300 ms, win), win=50 by default. */
static NvDsAnalyticCtxUptr make_ctx(StreamInfo &s, int w = 640, int h = 480)
{
    return NvDsAnalyticCtx::create(s, 0, w, h, 50, 300, 50);
}

static LineCrossingInfo make_lc(const char *label, const Pts &pts, bool extended, eMode mode)
{
    LineCrossingInfo lc{};
    lc.enable = true;
    lc.extended = extended;
    lc.lc_label = label;
    lc.stream_id = 0;
    lc.mode = mode;
    lc.mode_dir = eModeDir::use_dir;
    lc.lcdir_pts = pts;
    return lc;
}

static DirectionInfo make_dir(const char *label, std::pair<int, int> a, std::pair<int, int> b)
{
    DirectionInfo d{};
    d.enable = true;
    d.dir_label = label;
    d.x1y1 = a;
    d.x2y2 = b;
    d.stream_id = 0;
    d.mode = eMode::balanced;
    return d;
}

static StreamInfo base_stream(int w = 640, int h = 480)
{
    StreamInfo s;
    s.config_width = w;
    s.config_height = h;
    return s;
}

static ObjInf make_obj(uint64_t id, uint32_t l, uint32_t t, int32_t cls)
{
    ObjInf o{};
    o.left = l;
    o.top = t;
    o.width = 40;
    o.height = 40;
    o.object_id = id;
    o.class_id = cls;
    return o;
}

/* Horizontal line y=240, x 100..540; counted direction: downwards. */
static const Pts DOWN_LINE = {{320, 100}, {320, 400}, {100, 240}, {540, 240}};

struct Run {
    int frames_with_lc = 0;   /* frames where the object's lcStatus had the label */
    int frames_with_curr = 0; /* frames where objLCCurrCnt[label] > 0 */
    uint64_t curr_sum = 0;    /* sum of objLCCurrCnt[label] over the run */
    uint64_t last_cum = 0;    /* objLCCumCnt[label] on the last frame */
    int first_lc_frame = -1;
    bool dir_seen = false; /* dirStatus contained dir_label at some frame */
    bool other_dir_seen = false;
    bool status_has_lc = false; /* objStatus text contained "LC:<label>" */
};

/* One object of @cls moving by @step px/frame in y from @top at x=@left. */
static Run run_vertical(StreamInfo s, const char *label, uint32_t left, int top, int step,
                        int32_t cls = 0, int frames = 60, const char *dir_label = nullptr,
                        const char *other_dir = nullptr, int w = 640, int h = 480)
{
    Run r;
    auto ctx = make_ctx(s, w, h);
    for (int f = 0; f < frames; f++) {
        NvDsAnalyticProcessParams p;
        p.frmPts = (uint64_t)f * FRAME_NS;
        p.objList.push_back(make_obj(1, left, (uint32_t)(top + f * step), cls));
        ctx->processSource(p);
        const ObjInf &o = p.objList[0];
        for (auto &l : o.lcStatus) {
            if (l == label) {
                r.frames_with_lc++;
                if (r.first_lc_frame < 0)
                    r.first_lc_frame = f;
            }
        }
        if (o.str_obj_status.find(std::string("LC:") + label) != std::string::npos)
            r.status_has_lc = true;
        auto c = p.objLCCurrCnt.find(label);
        if (c != p.objLCCurrCnt.end() && c->second > 0) {
            r.frames_with_curr++;
            r.curr_sum += c->second;
        }
        auto cum = p.objLCCumCnt.find(label);
        r.last_cum = cum == p.objLCCumCnt.end() ? 0 : cum->second;
        if (dir_label && o.dirStatus.find(dir_label) != std::string::npos)
            r.dir_seen = true;
        if (other_dir && o.dirStatus.find(other_dir) != std::string::npos)
            r.other_dir_seen = true;
    }
    return r;
}

static void test_cross_once_per_object(void)
{
    const eMode modes[] = {eMode::loose, eMode::balanced, eMode::strict};
    for (eMode m : modes) {
        StreamInfo s = base_stream();
        s.linecrossing_info.push_back(make_lc("Exit", DOWN_LINE, false, m));
        Run r = run_vertical(s, "Exit", 300, 20, 8);
        CHECK(r.frames_with_lc == 1, "lcStatus carries the label on exactly one frame");
        CHECK(r.frames_with_curr == 1 && r.curr_sum == 1, "objLCCurrCnt is 1 on that frame only");
        CHECK(r.last_cum == 1, "objLCCumCnt stays 1 after the crossing");
        CHECK(r.status_has_lc, "objStatus text has LC:<label>");
        /* the bottom-centre reaches y=240 at frame 22.5: the crossing is reported after it */
        CHECK(r.first_lc_frame >= 22 && r.first_lc_frame <= 40,
              "crossing reported after it happens");
    }
}

static void test_cumulative_over_objects(void)
{
    StreamInfo s = base_stream();
    s.linecrossing_info.push_back(make_lc("Exit", DOWN_LINE, false, eMode::balanced));
    auto ctx = make_ctx(s);
    uint64_t cum = 0, curr_total = 0;
    for (int f = 0; f < 90; f++) {
        NvDsAnalyticProcessParams p;
        p.frmPts = (uint64_t)f * FRAME_NS;
        p.objList.push_back(make_obj(1, 200, (uint32_t)(20 + f * 8), 0));
        if (f >= 30)
            p.objList.push_back(make_obj(2, 400, (uint32_t)(20 + (f - 30) * 8), 0));
        ctx->processSource(p);
        curr_total += p.objLCCurrCnt["Exit"];
        CHECK(p.objLCCumCnt["Exit"] >= cum, "cumulative count never decreases");
        cum = p.objLCCumCnt["Exit"];
    }
    CHECK(cum == 2, "two objects crossed -> cumulative 2");
    CHECK(curr_total == 2, "per-frame counts add up to the cumulative count");
}

static void test_against_direction_not_counted(void)
{
    StreamInfo s = base_stream();
    s.linecrossing_info.push_back(make_lc("Exit", DOWN_LINE, false, eMode::balanced));
    Run r = run_vertical(s, "Exit", 300, 440, -8);
    CHECK(r.frames_with_lc == 0 && r.last_cum == 0, "moving up across a 'down' line: no count");
}

static void test_extended(void)
{
    /* x=600 crosses y=240 outside the 100..540 segment */
    StreamInfo s0 = base_stream();
    s0.linecrossing_info.push_back(make_lc("Exit", DOWN_LINE, false, eMode::balanced));
    Run r0 = run_vertical(s0, "Exit", 580, 20, 8);
    CHECK(r0.last_cum == 0, "extended=0: crossing off the segment is not counted");

    StreamInfo s1 = base_stream();
    s1.linecrossing_info.push_back(make_lc("Exit", DOWN_LINE, true, eMode::balanced));
    Run r1 = run_vertical(s1, "Exit", 580, 20, 8);
    CHECK(r1.last_cum == 1, "extended=1: crossing the extended line is counted");
}

static void test_class_filter(void)
{
    StreamInfo s = base_stream();
    LineCrossingInfo lc = make_lc("Exit", DOWN_LINE, false, eMode::balanced);
    lc.operate_on_class = {0};
    s.linecrossing_info.push_back(lc);
    Run other = run_vertical(s, "Exit", 300, 20, 8, 2);
    CHECK(other.last_cum == 0 && other.frames_with_lc == 0, "class 2 ignored by class-id=0");
    Run same = run_vertical(s, "Exit", 300, 20, 8, 0);
    CHECK(same.last_cum == 1, "class 0 counted by class-id=0");

    StreamInfo any = base_stream();
    lc.operate_on_class = {-1};
    any.linecrossing_info.push_back(lc);
    Run all = run_vertical(any, "Exit", 300, 20, 8, 7);
    CHECK(all.last_cum == 1, "class-id=-1 counts every class");
}

static void test_disabled_line(void)
{
    StreamInfo s = base_stream();
    LineCrossingInfo lc = make_lc("Exit", DOWN_LINE, false, eMode::balanced);
    lc.enable = false;
    s.linecrossing_info.push_back(lc);
    Run r = run_vertical(s, "Exit", 300, 20, 8);
    CHECK(r.last_cum == 0 && r.frames_with_lc == 0, "enable=0 line never counts");
}

static void test_config_space_scaling(void)
{
    /* Configured for 320x240, running at 640x480: the line lands on y=240. */
    StreamInfo s = base_stream(320, 240);
    s.linecrossing_info.push_back(
        make_lc("Exit", {{160, 50}, {160, 200}, {50, 120}, {270, 120}}, false, eMode::balanced));
    Run r = run_vertical(s, "Exit", 300, 20, 8, 0, 60, nullptr, nullptr, 640, 480);
    CHECK(r.last_cum == 1, "config coordinates are scaled to the frame size");
    CHECK(r.first_lc_frame >= 22, "not counted before the scaled line is reached");
}

static void test_diagonal_stock_line(void)
{
    StreamInfo s = base_stream(1920, 1080);
    s.linecrossing_info.push_back(
        make_lc("Exit", {{789, 672}, {1084, 900}, {851, 773}, {1203, 732}}, false, eMode::loose));
    Run r = run_vertical(s, "Exit", 930, 500, 18, 0, 24, nullptr, nullptr, 1920, 1080);
    CHECK(r.last_cum == 1, "stock diagonal Exit line counts the downward vehicle crossing");
}

static void test_direction(void)
{
    StreamInfo s = base_stream();
    s.direction_info.push_back(make_dir("South", {320, 100}, {320, 400}));
    s.direction_info.push_back(make_dir("North", {320, 400}, {320, 100}));
    Run down = run_vertical(s, "none", 300, 20, 8, 0, 60, "South", "North");
    CHECK(down.dir_seen, "moving down -> dirStatus has South");
    CHECK(!down.other_dir_seen, "moving down -> never North");
    Run up = run_vertical(s, "none", 300, 440, -8, 0, 60, "North", "South");
    CHECK(up.dir_seen, "moving up -> dirStatus has North");
    CHECK(!up.other_dir_seen, "moving up -> never South");

    StreamInfo f = base_stream();
    DirectionInfo d = make_dir("South", {320, 100}, {320, 400});
    d.operate_on_class = {0};
    f.direction_info.push_back(d);
    Run cls = run_vertical(f, "none", 300, 20, 8, 3, 60, "South");
    CHECK(!cls.dir_seen, "direction class-id filter");
}

static void test_fill_frame_meta(void)
{
    StreamInfo s = base_stream();
    s.linecrossing_info.push_back(make_lc("Exit", DOWN_LINE, false, eMode::balanced));
    s.linecrossing_info.push_back(
        make_lc("Idle", {{10, 10}, {10, 50}, {0, 30}, {20, 30}}, false, eMode::balanced));
    LineCrossingInfo off =
        make_lc("Off", {{10, 10}, {10, 50}, {0, 30}, {20, 30}}, false, eMode::balanced);
    off.enable = false;
    s.linecrossing_info.push_back(off);
    auto ctx = make_ctx(s);

    bool saw_crossing_frame = false;
    for (int f = 0; f < 60; f++) {
        NvDsAnalyticProcessParams p;
        p.frmPts = (uint64_t)f * FRAME_NS;
        p.objList.push_back(make_obj(1, 300, (uint32_t)(20 + f * 8), 0));
        ctx->processSource(p);

        NvDsAnalyticsFrameMeta fm;
        fm.unique_id = 0;
        nvds_analytics_fill_frame_meta(s, p, 9, fm);
        CHECK(fm.unique_id == 9, "frame meta unique_id");
        CHECK(fm.objLCCumCnt.count("Exit") && fm.objLCCurrCnt.count("Exit"),
              "enabled line always present in frame meta");
        CHECK(fm.objLCCumCnt.count("Idle") && fm.objLCCumCnt.at("Idle") == 0,
              "enabled, never-crossed line reads 0");
        CHECK(fm.objLCCurrCnt.count("Idle") && fm.objLCCurrCnt.at("Idle") == 0,
              "enabled, never-crossed line: current 0");
        CHECK(!fm.objLCCumCnt.count("Off") && !fm.objLCCurrCnt.count("Off"),
              "disabled line absent");
        CHECK(fm.objCnt.count(0) == 1, "objCnt copied from ctx");
        if (f == 0)
            CHECK(fm.objLCCumCnt.at("Exit") == 0, "Exit starts at 0");
        if (fm.objLCCurrCnt.at("Exit") == 1) {
            saw_crossing_frame = true;
            CHECK(fm.objLCCumCnt.at("Exit") == 1, "cum 1 on the crossing frame");
        }
        if (f == 59)
            CHECK(fm.objLCCumCnt.at("Exit") == 1 && fm.objLCCurrCnt.at("Exit") == 0,
                  "after crossing: cum 1, current 0");
    }
    CHECK(saw_crossing_frame, "a frame with objLCCurrCnt[Exit]=1");
}

static void test_fill_obj_info(void)
{
    ObjInf plain = make_obj(1, 0, 0, 0);
    CHECK(!nvds_analytics_obj_has_meta(plain), "no status -> no obj meta");

    ObjInf lc = plain;
    lc.lcStatus = {"Exit"};
    lc.dirStatus = " DIR:South ";
    lc.str_obj_status = " DIR:South  LC:Exit ";
    CHECK(nvds_analytics_obj_has_meta(lc), "LC/DIR status -> obj meta");
    NvDsAnalyticsObjInfo oi;
    oi.unique_id = 0;
    nvds_analytics_fill_obj_info(lc, 4, oi);
    CHECK(oi.lcStatus == std::vector<std::string>{"Exit"}, "lcStatus copied");
    CHECK(oi.dirStatus == lc.dirStatus, "dirStatus copied");
    CHECK(oi.objStatus == lc.str_obj_status, "objStatus = status text");
    CHECK(oi.unique_id == 4, "obj meta unique_id");
    CHECK(oi.roiStatus.empty() && oi.ocStatus.empty(), "no roi/oc status");

    ObjInf oc = plain;
    oc.ocStatus = {"crowd"};
    CHECK(nvds_analytics_obj_has_meta(oc), "OC membership alone -> obj meta");
}

int main(void)
{
    test_cross_once_per_object();
    test_cumulative_over_objects();
    test_against_direction_not_counted();
    test_extended();
    test_class_filter();
    test_disabled_line();
    test_config_space_scaling();
    test_diagonal_stock_line();
    test_direction();
    test_fill_frame_meta();
    test_fill_obj_info();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_analytics_lc: ok\n");
    return 0;
}
