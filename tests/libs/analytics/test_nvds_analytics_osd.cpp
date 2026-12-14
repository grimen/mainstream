/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsanalytics display meta: the [property] display keys and the
 * NvDsDisplayMeta / NvDsObjectMeta text the element produces from them.
 *
 * Contract sources (Apache-2.0 / public only):
 *  - public nvdsanalytics docs + sample config_nvdsanalytics.txt:
 *    osd-mode 0 = no display, 1 = labels and lines/ROIs, 2 = everything
 *    including counts (default 2); display-font-size (default 12);
 *    display-obj-cnt shows the per-class object count.
 *  - Apache nvdsanalytics_property_parser.cpp: osd-mode must be in 0..2;
 *    display-font-size 0 keeps the default.
 *  - Apache gstnvdsanalytics.cpp attach_framemeta_analytics_metadata /
 *    attach_metadata_object: which label text each osd-mode shows, where it
 *    is placed, the colors per feature (ROI yellow, overcrowding orange,
 *    direction red, line crossing green, object count yellow), polygon /
 *    line / arrow-head lines, and the osd-mode=2 object text (status appended
 *    to the object label, box color inverted for ROI / LC hits).
 */
#include <glib.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "nvds_analytics.h"
#include "nvds_analytics_config.h"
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

static bool color_is(const NvOSD_ColorParams &c, double r, double g, double b, double a)
{
    return std::fabs(c.red - r) < 1e-6 && std::fabs(c.green - g) < 1e-6 &&
           std::fabs(c.blue - b) < 1e-6 && std::fabs(c.alpha - a) < 1e-6;
}

static bool parse(const char *text, NvDsAnalyticsConfig &cfg, std::string *err = nullptr)
{
    return nvds_analytics_parse_config_data(text, cfg, err);
}

#define PROP "[property]\nenable=1\nconfig-width=640\nconfig-height=480\n"

/* ---------------------------------------------------------------- config */

static void test_display_keys(void)
{
    NvDsAnalyticsConfig cfg;
    CHECK(parse(PROP, cfg), "minimal config parses");
    CHECK(cfg.osd_mode == 2, "osd-mode defaults to 2");
    CHECK(cfg.font_size == 12, "display-font-size defaults to 12");
    CHECK(!cfg.display_obj_cnt, "display-obj-cnt defaults to off");

    NvDsAnalyticsConfig c1;
    CHECK(parse(PROP "osd-mode=1\ndisplay-font-size=20\ndisplay-obj-cnt=1\n", c1),
          "display keys parse");
    CHECK(c1.osd_mode == 1, "osd-mode=1");
    CHECK(c1.font_size == 20, "display-font-size=20");
    CHECK(c1.display_obj_cnt, "display-obj-cnt=1");

    NvDsAnalyticsConfig c0;
    CHECK(parse(PROP "osd-mode=0\ndisplay-font-size=0\n", c0), "osd-mode=0 parses");
    CHECK(c0.osd_mode == 0, "osd-mode=0");
    CHECK(c0.font_size == 12, "display-font-size=0 keeps the default");

    NvDsAnalyticsConfig bad;
    std::string err;
    CHECK(!parse(PROP "osd-mode=3\n", bad, &err), "osd-mode=3 rejected");
    CHECK(!err.empty(), "osd-mode error message");
    CHECK(!parse(PROP "osd-mode=-1\n", bad), "osd-mode=-1 rejected");
    CHECK(!parse(PROP "osd-mode=two\n", bad), "osd-mode not an integer rejected");
    CHECK(!parse(PROP "display-font-size=-4\n", bad), "negative display-font-size rejected");
    CHECK(!parse(PROP "display-obj-cnt=maybe\n", bad), "display-obj-cnt not a boolean rejected");
}

/* ---------------------------------------------------------- frame display */

static const Pts ROI_PTS = {{100, 100}, {300, 110}, {320, 300}, {90, 280}};
static const Pts OC_PTS = {{400, 100}, {600, 100}, {600, 300}, {400, 300}};
/* line crossing: direction (100,300)->(100,400), line (50,350)->(150,350) */
static const Pts LC_PTS = {{100, 300}, {100, 400}, {50, 350}, {150, 350}};

static StreamInfo make_stream(void)
{
    StreamInfo s{};
    s.config_width = 640;
    s.config_height = 480;

    ROIInfo roi{};
    roi.enable = true;
    roi.roi_label = "RF";
    roi.roi_pts = ROI_PTS;
    s.roi_info.push_back(roi);
    ROIInfo off = roi;
    off.enable = false;
    off.roi_label = "Hidden";
    s.roi_info.push_back(off);

    OverCrowdingInfo oc{};
    oc.enable = true;
    oc.oc_label = "OC";
    oc.roi_pts = OC_PTS;
    s.overcrowding_info.push_back(oc);
    OverCrowdingInfo oc_off = oc;
    oc_off.enable = false;
    oc_off.oc_label = "OC_Hidden";
    s.overcrowding_info.push_back(oc_off);

    DirectionInfo dir{};
    dir.enable = true;
    dir.dir_label = "South";
    dir.x1y1 = {500, 350};
    dir.x2y2 = {500, 450};
    s.direction_info.push_back(dir);

    LineCrossingInfo lc{};
    lc.enable = true;
    lc.lc_label = "Exit";
    lc.lcdir_pts = LC_PTS;
    s.linecrossing_info.push_back(lc);
    return s;
}

static NvDsAnalyticProcessParams make_params(void)
{
    NvDsAnalyticProcessParams p;
    p.objCnt[0] = 2;
    p.objCnt[2] = 1;
    p.objInROIcnt["RF"] = 3;
    p.ocStatus["OC"] = OverCrowdStatus{true, 5};
    p.objLCCumCnt["Exit"] = 7;
    p.objLCCurrCnt["Exit"] = 1;
    return p;
}

static const NvDsAnalyticsOsdLabel *find_label(const NvDsAnalyticsOsd &osd, const std::string &pfx)
{
    for (const auto &l : osd.labels)
        if (l.text.compare(0, pfx.size(), pfx) == 0)
            return &l;
    return nullptr;
}

static bool has_line(const NvDsAnalyticsOsd &osd, unsigned x1, unsigned y1, unsigned x2,
                     unsigned y2)
{
    for (const auto &l : osd.lines)
        if (l.x1 == x1 && l.y1 == y1 && l.x2 == x2 && l.y2 == y2)
            return true;
    return false;
}

/* The two arrow-head strokes ending at (tx, ty) for a vertical arrow pointing down. */
static int arrow_head_strokes(const NvDsAnalyticsOsd &osd, unsigned tx, unsigned ty)
{
    int left = 0, right = 0;
    unsigned lx = 0, rx = 0;
    for (const auto &l : osd.lines) {
        if (l.x2 != tx || l.y2 != ty || l.x1 == tx)
            continue;
        bool behind = l.y1 < ty && ty - l.y1 >= 5 && ty - l.y1 <= 25;
        if (!behind)
            continue;
        if (l.x1 < tx) {
            left++;
            lx = tx - l.x1;
        }
        else {
            right++;
            rx = l.x1 - tx;
        }
    }
    if (left != 1 || right != 1)
        return 0;
    /* symmetric about the shaft, narrower than it is long */
    return (lx > rx ? lx - rx : rx - lx) <= 1 && lx > 0 && lx < 15 ? 2 : 0;
}

static void check_common_style(const NvDsAnalyticsOsd &osd, unsigned font_size)
{
    for (const auto &l : osd.labels) {
        CHECK(l.params.display_text == nullptr, "label text lives in .text, not display_text");
        CHECK(l.params.font_params.font_size == font_size, "labels use display-font-size");
        CHECK(l.params.font_params.font_name && !strcmp(l.params.font_params.font_name, "Serif"),
              "labels use the Serif font");
        CHECK(l.params.set_bg_clr == 1 && color_is(l.params.text_bg_clr, 0, 0, 0, 1),
              "labels on black background");
    }
    for (const auto &l : osd.lines)
        CHECK(l.line_width == 2, "lines are 2 px wide");
}

static void test_frame_osd_mode2(void)
{
    StreamInfo s = make_stream();
    NvDsAnalyticProcessParams p = make_params();
    NvDsAnalyticsOsdParams op;
    op.osd_mode = 2;
    op.font_size = 15;
    op.display_obj_cnt = true;
    NvDsAnalyticsOsd osd;
    nvds_analytics_fill_frame_osd(s, p, op, osd);
    check_common_style(osd, 15);

    CHECK(osd.labels.size() == 5, "count + ROI + OC + DIR + LC labels");
    const NvDsAnalyticsOsdLabel *cnt = find_label(osd, "Count for");
    CHECK(cnt != nullptr, "object count label");
    if (cnt) {
        CHECK(cnt->text == "Count for ClassId0=2 ClassId2=1", "count text, ordered by class id");
        CHECK(cnt->params.x_offset == 5 && cnt->params.y_offset == 5, "count label at (5,5)");
        CHECK(color_is(cnt->params.font_params.font_color, 1, 1, 0, 1), "count label yellow");
    }
    const NvDsAnalyticsOsdLabel *roi = find_label(osd, "RF");
    CHECK(roi != nullptr, "ROI label");
    if (roi) {
        CHECK(roi->text == "RF=3", "osd-mode=2 ROI label shows objects in ROI");
        CHECK(roi->params.x_offset == 100 && roi->params.y_offset == 110,
              "ROI label at (pt0.x, pt1.y)");
        CHECK(color_is(roi->params.font_params.font_color, 1, 1, 0, 1), "ROI label yellow");
    }
    CHECK(find_label(osd, "Hidden") == nullptr, "disabled ROI has no label");
    const NvDsAnalyticsOsdLabel *oc = find_label(osd, "OC");
    CHECK(oc != nullptr, "overcrowding label");
    if (oc) {
        CHECK(oc->text == "OC OverCrowding=True, Count=5", "osd-mode=2 overcrowding text");
        CHECK(oc->params.x_offset == 400 && oc->params.y_offset == 100,
              "OC label at (pt0.x, pt1.y)");
        CHECK(color_is(oc->params.font_params.font_color, 1, 0.5, 0, 1), "OC label orange");
    }
    const NvDsAnalyticsOsdLabel *dir = find_label(osd, "South");
    CHECK(dir != nullptr, "direction label");
    if (dir) {
        CHECK(dir->text == "South", "direction label is the label");
        CHECK(dir->params.x_offset == 500 && dir->params.y_offset == 350,
              "direction label at the arrow start");
        CHECK(color_is(dir->params.font_params.font_color, 1, 0, 0, 1), "direction label red");
    }
    const NvDsAnalyticsOsdLabel *lc = find_label(osd, "Exit");
    CHECK(lc != nullptr, "line crossing label");
    if (lc) {
        CHECK(lc->text == "Exit=7", "osd-mode=2 LC label shows the cumulative count");
        CHECK(lc->params.x_offset == 150 && lc->params.y_offset == 350,
              "LC label at the line end point");
        CHECK(color_is(lc->params.font_params.font_color, 0, 1, 0, 1), "LC label green");
    }

    /* ROI 4 + OC 4 (closed polygons), DIR 3 (shaft + head), LC 4 (dir + head + line) */
    CHECK(osd.lines.size() == 15, "15 lines");
    CHECK(has_line(osd, 100, 100, 300, 110) && has_line(osd, 300, 110, 320, 300) &&
              has_line(osd, 320, 300, 90, 280) && has_line(osd, 90, 280, 100, 100),
          "ROI polygon closed");
    CHECK(has_line(osd, 400, 100, 600, 100) && has_line(osd, 400, 300, 400, 100),
          "OC polygon closed");
    CHECK(has_line(osd, 500, 350, 500, 450), "direction shaft");
    CHECK(arrow_head_strokes(osd, 500, 450) == 2, "direction arrow head");
    CHECK(has_line(osd, 100, 300, 100, 400), "LC direction shaft");
    CHECK(arrow_head_strokes(osd, 100, 400) == 2, "LC arrow head");
    CHECK(has_line(osd, 50, 350, 150, 350), "LC line");
    for (const auto &l : osd.lines) {
        if (l.x1 == 100 && l.y1 == 100 && l.x2 == 300)
            CHECK(color_is(l.line_color, 1, 1, 0, 1), "ROI lines yellow");
        if (l.x1 == 400 && l.y1 == 100 && l.x2 == 600)
            CHECK(color_is(l.line_color, 1, 0.5, 0, 1), "OC lines orange");
        if (l.x2 == 500 && l.y2 == 450)
            CHECK(color_is(l.line_color, 1, 0, 0, 1), "direction lines red");
        if ((l.x2 == 100 && l.y2 == 400) || (l.x1 == 50 && l.y1 == 350))
            CHECK(color_is(l.line_color, 0, 1, 0, 1), "LC lines green");
    }

    /* overcrowding not reached */
    p.ocStatus["OC"] = OverCrowdStatus{false, 1};
    NvDsAnalyticsOsd calm;
    nvds_analytics_fill_frame_osd(s, p, op, calm);
    const NvDsAnalyticsOsdLabel *oc2 = find_label(calm, "OC");
    CHECK(oc2 && oc2->text == "OC OverCrowding=False, Count=1", "osd-mode=2 OC not crowded");

    /* labels / counts with no result yet read 0 */
    NvDsAnalyticsOsd empty;
    nvds_analytics_fill_frame_osd(s, NvDsAnalyticProcessParams(), op, empty);
    const NvDsAnalyticsOsdLabel *roi0 = find_label(empty, "RF");
    const NvDsAnalyticsOsdLabel *lc0 = find_label(empty, "Exit");
    CHECK(roi0 && roi0->text == "RF=0", "ROI count 0 before any object");
    CHECK(lc0 && lc0->text == "Exit=0", "LC count 0 before any crossing");
    const NvDsAnalyticsOsdLabel *cnt0 = find_label(empty, "Count for");
    CHECK(cnt0 && cnt0->text == "Count for", "no objects: count label without classes");
}

static void test_frame_osd_mode1(void)
{
    StreamInfo s = make_stream();
    NvDsAnalyticProcessParams p = make_params();
    NvDsAnalyticsOsdParams op;
    op.osd_mode = 1;
    op.font_size = 12;
    op.display_obj_cnt = false;
    NvDsAnalyticsOsd osd;
    nvds_analytics_fill_frame_osd(s, p, op, osd);
    check_common_style(osd, 12);
    CHECK(osd.labels.size() == 4, "ROI + OC + DIR + LC labels, no count");
    CHECK(find_label(osd, "Count for") == nullptr, "display-obj-cnt off: no count label");
    for (const auto &l : osd.labels)
        CHECK(l.text.find('=') == std::string::npos, "osd-mode=1 labels carry no counts");
    const NvDsAnalyticsOsdLabel *roi = find_label(osd, "RF");
    CHECK(roi && roi->text == "RF", "osd-mode=1 ROI label");
    const NvDsAnalyticsOsdLabel *oc = find_label(osd, "OC");
    CHECK(oc && oc->text == "OC", "osd-mode=1 OC label");
    CHECK(osd.lines.size() == 15, "osd-mode=1 draws the same lines");
}

static void test_frame_osd_mode0(void)
{
    StreamInfo s = make_stream();
    NvDsAnalyticProcessParams p = make_params();
    NvDsAnalyticsOsdParams op;
    op.osd_mode = 0;
    op.font_size = 12;
    op.display_obj_cnt = false;
    NvDsAnalyticsOsd osd;
    nvds_analytics_fill_frame_osd(s, p, op, osd);
    CHECK(osd.labels.empty() && osd.lines.empty(), "osd-mode=0: no display items");

    /* the object count label is controlled by display-obj-cnt alone */
    op.display_obj_cnt = true;
    NvDsAnalyticsOsd cnt;
    nvds_analytics_fill_frame_osd(s, p, op, cnt);
    CHECK(cnt.labels.size() == 1 && cnt.lines.empty(), "osd-mode=0 + display-obj-cnt: count only");
    CHECK(find_label(cnt, "Count for ClassId0=2") != nullptr, "count label with osd-mode=0");
}

/* --------------------------------------------------------- object display */

static ObjInf make_obj(const char *status)
{
    ObjInf o{};
    o.left = 40;
    o.top = 60;
    o.width = 30;
    o.height = 50;
    o.object_id = 1;
    o.class_id = 0;
    o.str_obj_status = status;
    return o;
}

static void test_obj_osd(void)
{
    NvDsAnalyticsOsdParams op;
    op.osd_mode = 2;
    op.font_size = 14;
    op.display_obj_cnt = false;

    /* existing label: the status is appended */
    ObjInf lc = make_obj(" LC:Exit ");
    NvOSD_TextParams t{};
    NvOSD_RectParams r{};
    r.left = 40;
    r.top = 60;
    r.border_color = NvOSD_ColorParams{0.25, 0.5, 1.0, 1.0};
    t.display_text = g_strdup("person 1");
    CHECK(nvds_analytics_fill_obj_osd(lc, op, t, r), "osd-mode=2 updates the object text");
    CHECK(t.display_text && !strncmp(t.display_text, "person 1", 8), "existing label kept first");
    CHECK(t.display_text && strstr(t.display_text, "LC:Exit"), "status appended");
    CHECK(color_is(r.border_color, 0.75, 0.5, 0.0, 1.0), "LC hit inverts the box color");
    g_free(t.display_text);

    /* no label yet: the status becomes the label above the box */
    ObjInf roi = make_obj(" ROI:RF");
    NvOSD_TextParams t2{};
    NvOSD_RectParams r2{};
    r2.left = 40;
    r2.top = 60;
    r2.border_color = NvOSD_ColorParams{1.0, 0.0, 0.0, 1.0};
    CHECK(nvds_analytics_fill_obj_osd(roi, op, t2, r2), "osd-mode=2 sets the object text");
    CHECK(t2.display_text && strstr(t2.display_text, "ROI:RF"), "status is the label");
    CHECK(t2.x_offset == 40 && t2.y_offset == 50, "label 10 px above the box");
    CHECK(t2.font_params.font_size == 14, "object label uses display-font-size");
    CHECK(t2.font_params.font_name && !strcmp(t2.font_params.font_name, "Serif"), "Serif font");
    CHECK(color_is(t2.font_params.font_color, 1, 1, 1, 1), "white text");
    CHECK(t2.set_bg_clr == 1 && color_is(t2.text_bg_clr, 0, 0, 0, 1), "black background");
    CHECK(color_is(r2.border_color, 0.0, 1.0, 1.0, 1.0), "ROI hit inverts the box color");
    g_free(t2.display_text);

    /* box near the top edge: the offset stays on the frame */
    ObjInf top = make_obj(" ROI:RF");
    NvOSD_TextParams t3{};
    NvOSD_RectParams r3{};
    r3.left = 5;
    r3.top = 4;
    CHECK(nvds_analytics_fill_obj_osd(top, op, t3, r3), "top-edge object");
    CHECK(t3.y_offset == 0, "label above a top-edge box clamps to 0");
    g_free(t3.display_text);

    /* direction only: text, box color unchanged */
    ObjInf dir = make_obj(" DIR:South ");
    NvOSD_TextParams t4{};
    NvOSD_RectParams r4{};
    r4.border_color = NvOSD_ColorParams{0.25, 0.5, 1.0, 1.0};
    CHECK(nvds_analytics_fill_obj_osd(dir, op, t4, r4), "direction status shown");
    CHECK(t4.display_text && strstr(t4.display_text, "DIR:South"), "direction text");
    CHECK(color_is(r4.border_color, 0.25, 0.5, 1.0, 1.0), "direction keeps the box color");
    g_free(t4.display_text);

    /* osd-mode 1 / 0: the object meta is left alone */
    for (unsigned mode = 0; mode < 2; mode++) {
        NvDsAnalyticsOsdParams o1 = op;
        o1.osd_mode = mode;
        NvOSD_TextParams t5{};
        NvOSD_RectParams r5{};
        r5.border_color = NvOSD_ColorParams{0.25, 0.5, 1.0, 1.0};
        CHECK(!nvds_analytics_fill_obj_osd(lc, o1, t5, r5), "osd-mode<2: no object change");
        CHECK(t5.display_text == nullptr, "osd-mode<2: no text");
        CHECK(color_is(r5.border_color, 0.25, 0.5, 1.0, 1.0), "osd-mode<2: box color kept");
    }
}

int main(void)
{
    test_display_keys();
    test_frame_osd_mode2();
    test_frame_osd_mode1();
    test_frame_osd_mode0();
    test_obj_osd();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_analytics_osd: ok\n");
    return 0;
}
