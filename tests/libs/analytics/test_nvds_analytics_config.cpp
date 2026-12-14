/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for ROI / overcrowding / LC / DIR nvdsanalytics config.
 *
 * Sources, all Apache-2.0 or public:
 *  - src/apps/sample_apps/deepstream-nvdsanalytics-test/config_nvdsanalytics.txt
 *    (key names, "line-crossing-<label>=dir x1;y1;x2;y2;line x1;y1;x2;y2",
 *    "direction-<label>=x1;y1;x2;y2", modes loose/balanced/strict, extended)
 *  - src/gst-plugins/gst-nvdsanalytics/nvdsanalytics_property_parser.cpp
 *    (defaults: group enable=0, LC mode loose, DIR mode balanced, extended=1;
 *    an unknown mode falls back to the default; a repeated label replaces the
 *    earlier one; negative coordinates are an error; ROI and OC groups each
 *    require at least one polygon; [property] with enable,
 *    config-width and config-height is required; a group with no
 *    line-crossing-* / direction-* key is an error)
 */
#include <cstdio>
#include <string>
#include <vector>

#include "nvds_analytics_config.h"

#ifndef DS_SAMPLE_ANALYTICS_CFG
#define DS_SAMPLE_ANALYTICS_CFG ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef std::vector<std::pair<int, int>> Pts;

static const char *PROP = "[property]\nenable=1\nconfig-width=640\nconfig-height=480\n\n";

static bool parse(const std::string &body, NvDsAnalyticsConfig &cfg, std::string *err = nullptr)
{
    std::string all = std::string(PROP) + body;
    return nvds_analytics_parse_config_data(all.c_str(), cfg, err);
}

static const LineCrossingInfo *find_lc(const StreamInfo &s, const char *label)
{
    for (auto &lc : s.linecrossing_info)
        if (lc.lc_label == label)
            return &lc;
    return nullptr;
}

static const DirectionInfo *find_dir(const StreamInfo &s, const char *label)
{
    for (auto &d : s.direction_info)
        if (d.dir_label == label)
            return &d;
    return nullptr;
}

/* The shipped DS sample config: 1920x1080, LC "Exit" and DIR South/North on stream 0. */
static void test_ds_sample_file(void)
{
    NvDsAnalyticsConfig cfg;
    std::string err;
    bool ok = nvds_analytics_parse_config_file(DS_SAMPLE_ANALYTICS_CFG, cfg, &err);
    CHECK(ok, "DS sample config_nvdsanalytics.txt parses");
    if (!ok) {
        fprintf(stderr, "  err: %s\n", err.c_str());
        return;
    }
    CHECK(cfg.enable, "[property] enable=1");
    CHECK(cfg.config_width == 1920 && cfg.config_height == 1080, "config-width/height");
    CHECK(cfg.stream_info.count(0) == 1, "stream 0 present");
    const StreamInfo &s0 = cfg.stream_info[0];
    CHECK(s0.config_width == 1920 && s0.config_height == 1080, "stream carries config size");
    CHECK(s0.linecrossing_info.size() == 1, "one line on stream 0 (Entry is commented out)");
    const LineCrossingInfo *lc = find_lc(s0, "Exit");
    CHECK(lc != nullptr, "line-crossing-Exit label");
    if (lc) {
        Pts want = {{789, 672}, {1084, 900}, {851, 773}, {1203, 732}};
        CHECK(lc->lcdir_pts == want, "Exit: direction pts then line pts");
        CHECK(lc->enable, "Exit enabled");
        CHECK(lc->extended == false, "extended=0");
        CHECK(lc->mode == eMode::loose, "mode=loose");
        CHECK(lc->operate_on_class == std::vector<int>{0}, "class-id=0");
        CHECK(lc->stream_id == 0, "lc stream_id");
    }
    CHECK(s0.direction_info.size() == 2, "two directions (trailing ';' tolerated)");
    const DirectionInfo *south = find_dir(s0, "South");
    const DirectionInfo *north = find_dir(s0, "North");
    CHECK(south && north, "direction-South / direction-North labels");
    if (south) {
        CHECK(south->x1y1 == std::make_pair(284, 840), "South x1y1");
        CHECK(south->x2y2 == std::make_pair(360, 662), "South x2y2");
        CHECK(south->enable, "South enabled");
        CHECK(south->mode == eMode::balanced, "DIR default mode balanced");
        CHECK(south->operate_on_class == std::vector<int>{0}, "South class-id=0");
    }
    if (north) {
        CHECK(north->x1y1 == std::make_pair(1106, 622), "North x1y1");
        CHECK(north->x2y2 == std::make_pair(1312, 701), "North x2y2");
    }
    /* The shipped config also has an ROI on streams 0/2 and OC on stream 1. */
    CHECK(s0.roi_info.size() == 1, "stream 0 has shipped ROI");
    if (s0.roi_info.size() == 1) {
        const ROIInfo &rf = s0.roi_info[0];
        CHECK(rf.roi_label == "RF" && rf.enable && !rf.inverse_roi, "stream-0 RF enabled");
        CHECK(rf.roi_pts == (Pts{{295, 643}, {579, 634}, {642, 913}, {56, 828}}),
              "stream-0 RF polygon");
        CHECK(rf.operate_on_class == std::vector<int>{-1}, "stream-0 RF all classes");
    }
    CHECK(cfg.stream_info.count(1) == 1, "OC-only stream 1 is present");
    if (cfg.stream_info.count(1)) {
        const StreamInfo &s1 = cfg.stream_info[1];
        CHECK(s1.overcrowding_info.size() == 1, "stream 1 has shipped OC");
        if (s1.overcrowding_info.size() == 1) {
            const OverCrowdingInfo &oc = s1.overcrowding_info[0];
            CHECK(oc.oc_label == "OC" && oc.enable, "stream-1 OC enabled");
            CHECK(oc.object_threshold == 3 && oc.time_threshold_in_ms == 2000,
                  "OC shipped threshold and default time");
            CHECK(oc.operate_on_class == std::vector<int>{-1}, "stream-1 OC all classes");
        }
    }
    CHECK(cfg.stream_info.count(2) == 1, "inverse-ROI-only stream 2 is present");
    if (cfg.stream_info.count(2)) {
        const auto &r = cfg.stream_info[2].roi_info;
        CHECK(r.size() == 1 && r[0].inverse_roi && r[0].operate_on_class == std::vector<int>{0},
              "stream-2 inverse ROI for class 0");
    }
    /* stream-1 / stream-2 only have ROI / overcrowding groups: no LC/DIR there. */
    for (auto &kv : cfg.stream_info) {
        if (kv.first != 0) {
            CHECK(kv.second.linecrossing_info.empty(), "no LC on other streams");
            CHECK(kv.second.direction_info.empty(), "no DIR on other streams");
        }
    }
}

static void test_roi_oc_groups(void)
{
    NvDsAnalyticsConfig cfg;
    bool ok = parse("[roi-filtering-stream-4]\n"
                    "enable=1\n"
                    "roi-A=0;0;100;0;100;100;0;100\n"
                    "roi-B=120;0;220;0;220;100;120;100\n"
                    "inverse-roi=1\n"
                    "class-id=0;2\n"
                    "[overcrowding-stream-4]\n"
                    "enable=1\n"
                    "roi-OC=0;0;100;0;100;100;0;100\n"
                    "roi-Dense=120;0;220;0;220;100;120;100\n"
                    "object-threshold=4\n"
                    "time-threshold=50\n"
                    "class-id=-1\n",
                    cfg);
    CHECK(ok, "ROI and OC groups parse together");
    if (!ok)
        return;
    const StreamInfo &s = cfg.stream_info[4];
    CHECK(s.roi_info.size() == 2, "two named ROIs retained");
    CHECK(s.overcrowding_info.size() == 2, "two named overcrowding polygons retained");
    if (s.roi_info.size() == 2) {
        CHECK(s.roi_info[0].roi_label == "A" && s.roi_info[1].roi_label == "B",
              "ROI names preserved");
        CHECK(s.roi_info[0].enable && s.roi_info[0].inverse_roi &&
                  s.roi_info[0].operate_on_class == std::vector<int>({0, 2}),
              "group settings apply to each ROI even when listed after polygons");
    }
    if (s.overcrowding_info.size() == 2) {
        CHECK(s.overcrowding_info[0].oc_label == "OC" && s.overcrowding_info[1].oc_label == "Dense",
              "OC names preserved");
        CHECK(s.overcrowding_info[0].enable && s.overcrowding_info[0].object_threshold == 4 &&
                  s.overcrowding_info[0].time_threshold_in_ms == 50 &&
                  s.overcrowding_info[0].operate_on_class == std::vector<int>{-1},
              "OC settings apply to each polygon");
    }

    NvDsAnalyticsConfig bad;
    CHECK(!parse("[roi-filtering-stream-0]\nenable=1\n", bad),
          "enabled ROI group requires polygon");
    CHECK(!parse("[overcrowding-stream-0]\nenable=1\n", bad), "enabled OC group requires polygon");
    CHECK(!parse("[roi-filtering-stream-0]\nenable=1\nroi-X=\n", bad), "empty polygon rejected");
    CHECK(!parse("[roi-filtering-stream-0]\nenable=1\nroi-X=0;0;10;0;10\n", bad),
          "odd coordinate list rejected");
    CHECK(!parse("[overcrowding-stream-0]\nenable=1\nroi-X=0;0;10;0;10;-1\n", bad),
          "negative coordinate rejected");
    CHECK(!parse("[overcrowding-stream-0]\nenable=1\nroi-X=0;0;10;0;10;10\n"
                 "object-threshold=0\n",
                 bad),
          "zero object threshold rejected");
}

static ObjInf sample_obj(uint64_t id, uint32_t left, uint32_t top)
{
    ObjInf o{};
    o.object_id = id;
    o.class_id = 2;
    o.left = left;
    o.top = top;
    o.width = 40;
    o.height = 40;
    return o;
}

static void test_parsed_sample_runtime(void)
{
    NvDsAnalyticsConfig cfg;
    CHECK(nvds_analytics_parse_config_file(DS_SAMPLE_ANALYTICS_CFG, cfg),
          "shipped config loads for runtime");
    if (!cfg.stream_info.count(0) || !cfg.stream_info.count(1))
        return;
    StreamInfo roi_info = cfg.stream_info[0];
    auto roi_ctx = NvDsAnalyticCtx::create(roi_info, 0, 1920, 1080, 50, 300, 50);
    NvDsAnalyticProcessParams rf;
    rf.srcId = 0;
    rf.frmPts = 33333333;
    rf.objList.push_back(sample_obj(1, 270, 700));
    roi_ctx->processSource(rf);
    CHECK(rf.objInROIcnt["RF"] == 1, "shipped RF counts in-polygon object");
    CHECK(rf.objList[0].roiStatus == std::vector<std::string>{"RF"},
          "shipped RF attaches object status");

    StreamInfo oc_info = cfg.stream_info[1];
    auto oc_ctx = NvDsAnalyticCtx::create(oc_info, 1, 1920, 1080, 50, 300, 50);
    NvDsAnalyticProcessParams crowded;
    crowded.srcId = 1;
    crowded.frmPts = 33333333;
    for (unsigned i = 0; i < 4; ++i)
        crowded.objList.push_back(sample_obj(i + 1, 230 + i * 80, 700));
    oc_ctx->processSource(crowded);
    CHECK(crowded.ocStatus["OC"].overCrowdingCount == 4 && crowded.ocStatus["OC"].overCrowding,
          "shipped OC polygon reaches threshold");
    NvDsAnalyticProcessParams clear;
    clear.srcId = 1;
    clear.frmPts = 66666666;
    oc_ctx->processSource(clear);
    CHECK(!clear.ocStatus["OC"].overCrowding, "OC clears after objects depart");
}

static void test_lc_defaults_and_modes(void)
{
    NvDsAnalyticsConfig cfg;
    bool ok = parse("[line-crossing-stream-3]\n"
                    "enable=1\n"
                    "line-crossing-A=10;20;10;200;0;100;300;100\n",
                    cfg);
    CHECK(ok, "minimal LC group");
    const LineCrossingInfo *a = ok ? find_lc(cfg.stream_info[3], "A") : nullptr;
    CHECK(a != nullptr, "stream key from group suffix (stream-3)");
    if (a) {
        CHECK(a->mode == eMode::loose, "LC default mode loose");
        CHECK(a->extended == true, "LC default extended=1");
        CHECK(a->operate_on_class.empty(), "no class-id -> all classes");
        CHECK(a->stream_id == 3, "stream_id 3");
        CHECK(cfg.stream_info[3].config_width == 640, "config size on stream 3");
    }

    const char *modes[] = {"strict", "balanced", "loose", "bogus"};
    eMode want[] = {eMode::strict, eMode::balanced, eMode::loose, eMode::loose};
    for (int i = 0; i < 4; i++) {
        NvDsAnalyticsConfig c;
        std::string body = "[line-crossing-stream-0]\nenable=1\nmode=";
        body += modes[i];
        body += "\nline-crossing-L=0;0;0;10;0;5;10;5\n";
        CHECK(parse(body, c), "LC mode group parses");
        const LineCrossingInfo *l = find_lc(c.stream_info[0], "L");
        CHECK(l && l->mode == want[i], "LC mode value (unknown -> loose)");
    }
}

static void test_lc_group_keys(void)
{
    NvDsAnalyticsConfig cfg;
    bool ok = parse("[line-crossing-stream-0]\n"
                    "enable=1\n"
                    "line-crossing-In=1;2;3;4;5;6;7;8\n"
                    "line-crossing-Out=8;7;6;5;4;3;2;1\n"
                    "line-crossing-In=10;20;30;40;50;60;70;80\n"
                    "class-id=-1;2\n"
                    "extended=0\n"
                    "mode=strict\n",
                    cfg);
    CHECK(ok, "multi-line group parses");
    if (!ok)
        return;
    const StreamInfo &s = cfg.stream_info[0];
    CHECK(s.linecrossing_info.size() == 2, "repeated label replaces, not appends");
    const LineCrossingInfo *in = find_lc(s, "In");
    const LineCrossingInfo *out = find_lc(s, "Out");
    CHECK(in && out, "both labels");
    if (in) {
        Pts want = {{10, 20}, {30, 40}, {50, 60}, {70, 80}};
        CHECK(in->lcdir_pts == want, "last In wins");
    }
    /* group-wide keys apply to every line, whatever their position in the group */
    for (auto &lc : s.linecrossing_info) {
        CHECK(lc.extended == false, "extended applies to all lines");
        CHECK(lc.mode == eMode::strict, "mode applies to all lines");
        CHECK((lc.operate_on_class == std::vector<int>{-1, 2}), "class-id list");
        CHECK(lc.enable, "enable applies to all lines");
    }
}

static void test_lc_disabled_and_errors(void)
{
    NvDsAnalyticsConfig cfg;
    CHECK(parse("[line-crossing-stream-0]\nline-crossing-A=0;0;0;10;0;5;10;5\n", cfg),
          "group without enable parses");
    const LineCrossingInfo *a = find_lc(cfg.stream_info[0], "A");
    CHECK(a && a->enable == false, "group enable defaults to 0");

    NvDsAnalyticsConfig c1;
    CHECK(parse("[line-crossing-stream-0]\nenable=1\nline-crossing-A=0;0;0;10;0;5;10;5\n"
                "enable=0\n",
                c1),
          "enable=0 group parses");
    a = find_lc(c1.stream_info[0], "A");
    CHECK(a && a->enable == false, "enable=0 keeps the line but disabled");

    NvDsAnalyticsConfig c2;
    std::string err;
    CHECK(!parse("[line-crossing-stream-0]\nenable=1\nclass-id=0\n", c2, &err),
          "LC group without a line is an error");
    CHECK(!err.empty(), "error message set");
    CHECK(!parse("[line-crossing-stream-0]\nenable=1\nline-crossing-A=0;0;0;10;0;-5;10;5\n", c2),
          "negative coordinate is an error");
    CHECK(!parse("[line-crossing-stream-0]\nenable=1\nline-crossing-A=0;0;0;10;0;5\n", c2),
          "line with 6 values is an error");
    CHECK(!parse("[line-crossing-stream-0]\nenable=1\nline-crossing-A=0;0;x;10;0;5;10;5\n", c2),
          "non-integer value is an error");
}

static void test_direction_group(void)
{
    NvDsAnalyticsConfig cfg;
    bool ok = parse("[direction-detection-stream-1]\n"
                    "enable=1\n"
                    "direction-East=0;10;100;10\n"
                    "direction-West=100;10;0;10\n"
                    "direction-East=0;20;200;20\n"
                    "class-id=1;3\n"
                    "mode=strict\n",
                    cfg);
    CHECK(ok, "direction group parses");
    if (!ok)
        return;
    const StreamInfo &s = cfg.stream_info[1];
    CHECK(s.direction_info.size() == 2, "repeated direction label replaces");
    const DirectionInfo *e = find_dir(s, "East");
    CHECK(e && e->x1y1 == std::make_pair(0, 20) && e->x2y2 == std::make_pair(200, 20),
          "last East wins");
    for (auto &d : s.direction_info) {
        CHECK(d.enable, "dir enable");
        CHECK((d.operate_on_class == std::vector<int>{1, 3}), "dir class-id list");
        CHECK(d.stream_id == 1, "dir stream_id");
        CHECK(d.mode == eMode::strict, "dir mode=strict");
    }

    NvDsAnalyticsConfig c1;
    CHECK(parse("[direction-detection-stream-0]\nenable=1\nmode=bogus\ndirection-N=5;9;5;1\n", c1),
          "dir unknown mode parses");
    const DirectionInfo *n = find_dir(c1.stream_info[0], "N");
    CHECK(n && n->mode == eMode::balanced, "dir unknown mode -> balanced");

    NvDsAnalyticsConfig c2;
    CHECK(!parse("[direction-detection-stream-0]\nenable=1\n", c2), "no direction-* is an error");
    CHECK(!parse("[direction-detection-stream-0]\nenable=1\ndirection-N=5;-9;5;1\n", c2),
          "negative direction coordinate is an error");
    CHECK(!parse("[direction-detection-stream-0]\nenable=1\ndirection-N=5;9;5\n", c2),
          "direction with 3 values is an error");
}

static void test_property_group(void)
{
    NvDsAnalyticsConfig cfg;
    std::string err;
    CHECK(!nvds_analytics_parse_config_data("[line-crossing-stream-0]\nenable=1\n"
                                            "line-crossing-A=0;0;0;10;0;5;10;5\n",
                                            cfg, &err),
          "missing [property] is an error");
    CHECK(!nvds_analytics_parse_config_data("[property]\nenable=1\nconfig-width=640\n", cfg),
          "missing config-height is an error");
    CHECK(!nvds_analytics_parse_config_data("[property]\nenable=1\nconfig-width=-4\n"
                                            "config-height=480\n",
                                            cfg),
          "negative config-width is an error");
    CHECK(!nvds_analytics_parse_config_data("not a key file ][", cfg), "garbage is an error");
    CHECK(!nvds_analytics_parse_config_file("/nonexistent/analytics.txt", cfg),
          "missing file is an error");

    NvDsAnalyticsConfig c1;
    CHECK(nvds_analytics_parse_config_data("[property]\nenable=0\nconfig-width=320\n"
                                           "config-height=240\nosd-mode=0\n"
                                           "display-font-size=12\nobj-cnt-win-in-ms=250\n"
                                           "[roi-filtering-stream-0]\nenable=1\n"
                                           "roi-RF=0;0;10;0;10;10;0;10\n"
                                           "[some-other-group]\nfoo=1\n",
                                           c1),
          "[property] with display keys + ROI and unknown groups parses");
    CHECK(c1.enable == false, "[property] enable=0");
    CHECK(c1.config_width == 320 && c1.config_height == 240, "config size");
    CHECK(c1.obj_cnt_win_in_ms == 250, "obj-cnt-win-in-ms");

    /* A failed parse must not clobber an earlier good config. */
    NvDsAnalyticsConfig keep;
    CHECK(parse("[line-crossing-stream-0]\nenable=1\nline-crossing-A=0;0;0;10;0;5;10;5\n", keep),
          "good parse");
    CHECK(!parse("[line-crossing-stream-0]\nenable=1\n", keep), "bad parse");
    CHECK(find_lc(keep.stream_info[0], "A") != nullptr, "cfg unchanged after failed parse");
}

int main(void)
{
    test_ds_sample_file();
    test_roi_oc_groups();
    test_parsed_sample_runtime();
    test_lc_defaults_and_modes();
    test_lc_group_keys();
    test_lc_disabled_and_errors();
    test_direction_group();
    test_property_group();
    /* Additional config parser error edges: missing [property] enable, invalid/zero
     * obj-cnt-win-in-ms, empty roi-/oc- labels, bad mode string escape, non-numeric stream
     * index, and unknown group. */
    {
        NvDsAnalyticsConfig cfg;
        std::string err;
        CHECK(!nvds_analytics_parse_config_data("[property]\nconfig-width=640\nconfig-height=480\n",
                                                cfg, &err),
              "missing [property] enable fails");
        CHECK(
            !nvds_analytics_parse_config_data(
                "[property]\nenable=1\nconfig-width=640\nconfig-height=480\nobj-cnt-win-in-ms=x\n",
                cfg, &err),
            "non-integer obj-cnt-win-in-ms fails");
        CHECK(
            !nvds_analytics_parse_config_data(
                "[property]\nenable=1\nconfig-width=640\nconfig-height=480\nobj-cnt-win-in-ms=0\n",
                cfg, &err),
            "zero obj-cnt-win-in-ms fails");
        CHECK(!nvds_analytics_parse_config_data(
                  "[property]\nenable=1\nconfig-width=640\nconfig-height=480\n"
                  "[roi-filtering-stream-0]\nenable=1\nroi-=0;0;10;0;10;10\n",
                  cfg, &err),
              "empty roi label fails");
        CHECK(!nvds_analytics_parse_config_data(
                  "[property]\nenable=1\nconfig-width=640\nconfig-height=480\n"
                  "[overcrowding-stream-0]\nenable=1\nroi-=0;0;10;0;10;10\n",
                  cfg, &err),
              "empty oc label fails");
        CHECK(!nvds_analytics_parse_config_data(
                  "[property]\nenable=1\nconfig-width=640\nconfig-height=480\n"
                  "[line-crossing-stream-0]\nenable=1\nmode=\\z\n"
                  "line-crossing-A=0;0;10;0;0;10;10;10\n",
                  cfg, &err),
              "bad escape in mode fails");
        CHECK(nvds_analytics_parse_config_data(
                  "[property]\nenable=1\nconfig-width=640\nconfig-height=480\n"
                  "[unknown-group]\nfoo=1\n",
                  cfg, &err),
              "unknown group is skipped");
        CHECK(!nvds_analytics_parse_config_data(
                  "[property]\nenable=1\nconfig-width=640\nconfig-height=480\n"
                  "[roi-filtering-stream-notnum]\nenable=1\nroi-A=0;0;10;0;10;10\n",
                  cfg, &err),
              "bad stream suffix fails");
    }
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_analytics_config: ok\n");
    return 0;
}
