/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fill the public nvdsanalytics user-meta structs from NvDsAnalyticCtx results.
 * Mirrors what DS 9.1 attach_metadata_object / attach_framemeta_analytics_metadata
 * (Apache gstnvdsanalytics.cpp) copy, plus the display items those
 * functions add for osd-mode / display-obj-cnt.
 */
#include "nvds_analytics_meta_fill.h"

#include <glib.h>

#include <cmath>
#include <cstdarg>
#include <map>

template <class M, class K> static typename M::mapped_type value_or_zero(const M &m, const K &k)
{
    auto it = m.find(k);
    return it == m.end() ? typename M::mapped_type{} : it->second;
}

bool nvds_analytics_obj_has_meta(const ObjInf &obj)
{
    return !obj.str_obj_status.empty() || !obj.ocStatus.empty();
}

void nvds_analytics_fill_obj_info(const ObjInf &obj, guint unique_id, NvDsAnalyticsObjInfo &out)
{
    out.roiStatus = obj.roiStatus;
    out.ocStatus = obj.ocStatus;
    out.lcStatus = obj.lcStatus;
    out.dirStatus = obj.dirStatus;
    out.objStatus = obj.str_obj_status;
    out.unique_id = unique_id;
}

void nvds_analytics_fill_frame_meta(const StreamInfo &info, const NvDsAnalyticProcessParams &params,
                                    guint unique_id, NvDsAnalyticsFrameMeta &out)
{
    out.unique_id = unique_id;
    out.objCnt = params.objCnt;
    for (const auto &roi : info.roi_info) {
        if (roi.enable)
            out.objInROIcnt[roi.roi_label] = value_or_zero(params.objInROIcnt, roi.roi_label);
    }
    for (const auto &oc : info.overcrowding_info) {
        if (!oc.enable)
            continue;
        auto it = params.ocStatus.find(oc.oc_label);
        bool crowded = it != params.ocStatus.end() && it->second.overCrowding;
        uint32_t cnt = it == params.ocStatus.end() ? 0 : it->second.overCrowdingCount;
        out.ocStatus[oc.oc_label] = crowded;
        out.objInROIcnt[oc.oc_label] = cnt;
    }
    for (const auto &lc : info.linecrossing_info) {
        if (!lc.enable)
            continue;
        out.objLCCurrCnt[lc.lc_label] = value_or_zero(params.objLCCurrCnt, lc.lc_label);
        out.objLCCumCnt[lc.lc_label] = value_or_zero(params.objLCCumCnt, lc.lc_label);
    }
}

/* ------------------------------------------------------------ display */

namespace {

const NvOSD_ColorParams kYellow = {1.0, 1.0, 0.0, 1.0};
const NvOSD_ColorParams kOrange = {1.0, 0.5, 0.0, 1.0};
const NvOSD_ColorParams kRed = {1.0, 0.0, 0.0, 1.0};
const NvOSD_ColorParams kGreen = {0.0, 1.0, 0.0, 1.0};
const NvOSD_ColorParams kWhite = {1.0, 1.0, 1.0, 1.0};
const NvOSD_ColorParams kBlack = {0.0, 0.0, 0.0, 1.0};
char kFont[] = "Serif";
constexpr unsigned kLineWidth = 2;

unsigned px(double v)
{
    return v > 0 ? (unsigned)v : 0u;
}

void add_label(NvDsAnalyticsOsd &out, std::string text, int x, int y, const NvOSD_ColorParams &c,
               unsigned font_size)
{
    NvDsAnalyticsOsdLabel l{};
    l.text = std::move(text);
    l.params.display_text = nullptr;
    l.params.x_offset = px(x);
    l.params.y_offset = px(y);
    l.params.font_params.font_name = kFont;
    l.params.font_params.font_size = font_size;
    l.params.font_params.font_color = c;
    l.params.set_bg_clr = 1;
    l.params.text_bg_clr = kBlack;
    out.labels.push_back(std::move(l));
}

void add_line(NvDsAnalyticsOsd &out, double x1, double y1, double x2, double y2,
              const NvOSD_ColorParams &c)
{
    NvOSD_LineParams l{};
    l.x1 = px(x1);
    l.y1 = px(y1);
    l.x2 = px(x2);
    l.y2 = px(y2);
    l.line_width = kLineWidth;
    l.line_color = c;
    out.lines.push_back(l);
}

void add_polygon(NvDsAnalyticsOsd &out, const std::vector<std::pair<int, int>> &pts,
                 const NvOSD_ColorParams &c)
{
    for (size_t i = 0; i < pts.size(); i++) {
        const auto &a = pts[i];
        const auto &b = pts[(i + 1) % pts.size()];
        add_line(out, a.first, a.second, b.first, b.second, c);
    }
}

/* Shaft plus a two-stroke head at (x2, y2): strokes 15 % of the shaft long,
 * 15 degrees off it (the same head DS draws). */
void add_arrow(NvDsAnalyticsOsd &out, int x1, int y1, int x2, int y2, const NvOSD_ColorParams &c)
{
    add_line(out, x1, y1, x2, y2, c);
    unsigned ux1 = px(x1), uy1 = px(y1), ux2 = px(x2), uy2 = px(y2);
    double dx = (double)ux1 - (double)ux2, dy = (double)uy1 - (double)uy2;
    const double th = 15.0 * G_PI / 180.0, k = 0.15;
    const double cs = std::cos(th), sn = std::sin(th);
    int x3 = (int)(ux2 + k * (dx * cs + dy * sn));
    int y3 = (int)(uy2 + k * (dy * cs - dx * sn));
    int x4 = (int)(ux2 + k * (dx * cs - dy * sn));
    int y4 = (int)(uy2 + k * (dy * cs + dx * sn));
    add_line(out, x3, y3, ux2, uy2, c);
    add_line(out, x4, y4, ux2, uy2, c);
}

std::string printf_str(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
std::string printf_str(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    gchar *s = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    std::string r(s);
    g_free(s);
    return std::string(std::move(r));
}

}  // namespace

void nvds_analytics_fill_frame_osd(const StreamInfo &info, const NvDsAnalyticProcessParams &params,
                                   const NvDsAnalyticsOsdParams &osd, NvDsAnalyticsOsd &out)
{
    const unsigned fs = osd.font_size;
    if (osd.display_obj_cnt) {
        /* ordered by class id; DS keys the ordered copy on uint32_t */
        std::map<uint32_t, uint32_t> ord;
        for (const auto &kv : params.objCnt)
            ord[(uint32_t)kv.first] = kv.second;
        std::string t = "Count for";
        for (const auto &kv : ord)
            t += printf_str(" ClassId%u=%u", kv.first, kv.second);
        add_label(out, t, 5, 5, kYellow, fs);
    }
    if (osd.osd_mode == 0)
        return;
    const bool counts = osd.osd_mode == 2;

    for (const auto &roi : info.roi_info) {
        if (!roi.enable || roi.roi_pts.size() < 2)
            continue;
        std::string t = roi.roi_label;
        if (counts)
            t += printf_str("=%u", value_or_zero(params.objInROIcnt, roi.roi_label));
        add_label(out, t, roi.roi_pts[0].first, roi.roi_pts[1].second, kYellow, fs);
        add_polygon(out, roi.roi_pts, kYellow);
    }
    for (const auto &oc : info.overcrowding_info) {
        if (!oc.enable || oc.roi_pts.size() < 2)
            continue;
        std::string t = oc.oc_label;
        if (counts) {
            auto it = params.ocStatus.find(oc.oc_label);
            bool crowded = it != params.ocStatus.end() && it->second.overCrowding;
            uint32_t n = it == params.ocStatus.end() ? 0 : it->second.overCrowdingCount;
            t += printf_str(" OverCrowding=%s, Count=%u", crowded ? "True" : "False", n);
        }
        add_label(out, t, oc.roi_pts[0].first, oc.roi_pts[1].second, kOrange, fs);
        add_polygon(out, oc.roi_pts, kOrange);
    }
    for (const auto &dir : info.direction_info) {
        if (!dir.enable)
            continue;
        add_label(out, dir.dir_label, dir.x1y1.first, dir.x1y1.second, kRed, fs);
        add_arrow(out, dir.x1y1.first, dir.x1y1.second, dir.x2y2.first, dir.x2y2.second, kRed);
    }
    for (const auto &lc : info.linecrossing_info) {
        if (!lc.enable || lc.lcdir_pts.size() < 4)
            continue;
        const auto &p = lc.lcdir_pts;
        /* DS: "<label>=<cumulative>" in mode 2, "<label> " in mode 1 */
        std::string t = lc.lc_label;
        if (counts)
            t += printf_str("=%" G_GUINT64_FORMAT,
                            (guint64)value_or_zero(params.objLCCumCnt, lc.lc_label));
        else
            t += " ";
        add_label(out, t, p[3].first, p[3].second, kGreen, fs);
        add_arrow(out, p[0].first, p[0].second, p[1].first, p[1].second, kGreen);
        add_line(out, p[2].first, p[2].second, p[3].first, p[3].second, kGreen);
    }
}

bool nvds_analytics_fill_obj_osd(const ObjInf &obj, const NvDsAnalyticsOsdParams &osd,
                                 NvOSD_TextParams &text, NvOSD_RectParams &rect)
{
    if (osd.osd_mode != 2)
        return false;
    const char *status = obj.str_obj_status.c_str();
    if (text.display_text) {
        gchar *s = g_strconcat(text.display_text, " ", status, NULL);
        g_free(text.display_text);
        text.display_text = s;
    }
    else {
        /* label above the top-left corner; clamped at the frame top (DS
         * lets top - 10 wrap around in the unsigned offset) */
        text.x_offset = px(rect.left);
        text.y_offset = px((double)rect.top - 10.0);
        text.display_text = g_strdup(status);
        text.font_params.font_name = kFont;
        text.font_params.font_size = osd.font_size;
        text.font_params.font_color = kWhite;
        text.set_bg_clr = 1;
        text.text_bg_clr = kBlack;
    }
    if (obj.str_obj_status.find("ROI:") != std::string::npos ||
        obj.str_obj_status.find("LC:") != std::string::npos) {
        rect.border_color.red = 1.0 - rect.border_color.red;
        rect.border_color.green = 1.0 - rect.border_color.green;
        rect.border_color.blue = 1.0 - rect.border_color.blue;
    }
    return true;
}
