/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsanalytics key-file parser: [property], [roi-filtering-stream-N],
 * [overcrowding-stream-N], [line-crossing-stream-N] and
 * [direction-detection-stream-N]. Key names and defaults follow the Apache
 * DS 9.1 nvdsanalytics_property_parser.cpp, with stricter validation:
 *  - a line/direction with the wrong number of values is an error (upstream
 *    only checks the GError, then reads 8/4 values past a short list);
 *  - config-width / config-height must be > 0 (0 makes NvDsAnalyticCtx
 *    divide by zero when it scales the coordinates);
 *  - ROI / overcrowding polygons need at least three complete x;y pairs.
 */
#include "nvds_analytics_config.h"

#include <glib.h>

#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr const char *kProperty = "property";
constexpr const char *kEnable = "enable";
constexpr const char *kClassId = "class-id";
constexpr const char *kMode = "mode";
constexpr const char *kExtended = "extended";
constexpr const char *kGroupROI = "roi-filtering-stream-";
constexpr const char *kGroupOC = "overcrowding-stream-";
constexpr const char *kKeyROI = "roi-";
constexpr const char *kGroupLC = "line-crossing-stream-";
constexpr const char *kKeyLC = "line-crossing-";
constexpr const char *kGroupDir = "direction-detection-stream-";
constexpr const char *kKeyDir = "direction-";

struct Parser {
    GKeyFile *kf;
    std::string err;

    bool fail(const std::string &msg)
    {
        if (err.empty())
            err = msg;
        return false;
    }

    bool take(GError *e, const char *group, const char *key)
    {
        if (!e)
            return true;
        std::string m = std::string("[") + group + "] " + key + ": " + e->message;
        g_error_free(e);
        return fail(m);
    }

    bool get_bool(const char *group, const char *key, bool &out)
    {
        GError *e = nullptr;
        gboolean v = g_key_file_get_boolean(kf, group, key, &e);
        if (!take(e, group, key))
            return false;
        out = v;
        return true;
    }

    /* Integer list with an exact length (0 = any length); values >= 0 if @non_neg. */
    bool get_ints(const char *group, const char *key, size_t want, bool non_neg,
                  std::vector<int> &out)
    {
        GError *e = nullptr;
        gsize n = 0;
        gint *v = g_key_file_get_integer_list(kf, group, key, &n, &e);
        if (!take(e, group, key))
            return false;
        out.assign(v, v + n);
        g_free(v);
        if (want && out.size() != want)
            return fail(std::string("[") + group + "] " + key + ": expected " +
                        std::to_string(want) + " values, got " + std::to_string(out.size()));
        if (non_neg)
            for (int x : out)
                if (x < 0)
                    return fail(std::string("[") + group + "] " + key + ": values must be >= 0");
        return true;
    }

    bool get_mode(const char *group, const char *key, eMode dflt, eMode &out)
    {
        GError *e = nullptr;
        gchar *s = g_key_file_get_string(kf, group, key, &e);
        if (!take(e, group, key))
            return false;
        if (!strcmp(s, "strict"))
            out = eMode::strict;
        else if (!strcmp(s, "balanced"))
            out = eMode::balanced;
        else if (!strcmp(s, "loose"))
            out = eMode::loose;
        else
            out = dflt; /* DS: "Unknown value ... using <default>" */
        g_free(s);
        return true;
    }

    bool property_group(NvDsAnalyticsConfig &cfg)
    {
        if (!g_key_file_has_group(kf, kProperty))
            return fail("group [property] not specified");
        if (!get_bool(kProperty, kEnable, cfg.enable))
            return false;
        const char *dims[2] = {"config-width", "config-height"};
        uint32_t *outs[2] = {&cfg.config_width, &cfg.config_height};
        for (int i = 0; i < 2; i++) {
            GError *e = nullptr;
            gint v = g_key_file_get_integer(kf, kProperty, dims[i], &e);
            if (!take(e, kProperty, dims[i]))
                return false;
            if (v <= 0)
                return fail(std::string("[property] ") + dims[i] + " must be > 0");
            *outs[i] = (uint32_t)v;
        }
        if (g_key_file_has_key(kf, kProperty, "obj-cnt-win-in-ms", nullptr)) {
            GError *e = nullptr;
            gint v = g_key_file_get_integer(kf, kProperty, "obj-cnt-win-in-ms", &e);
            if (!take(e, kProperty, "obj-cnt-win-in-ms"))
                return false;
            if (v < 1)
                return fail("[property] obj-cnt-win-in-ms must be >= 1");
            cfg.obj_cnt_win_in_ms = (uint32_t)v;
        }
        /* Display keys (#317). DS: osd-mode must be 0..2 (default 2), a
         * display-font-size of 0 keeps 12. A negative font size is an error
         * here (DS stores it into a guint). */
        if (g_key_file_has_key(kf, kProperty, "osd-mode", nullptr)) {
            GError *e = nullptr;
            gint v = g_key_file_get_integer(kf, kProperty, "osd-mode", &e);
            if (!take(e, kProperty, "osd-mode"))
                return false;
            if (v < 0 || v > 2)
                return fail("[property] osd-mode must be 0, 1 or 2");
            cfg.osd_mode = (uint32_t)v;
        }
        if (g_key_file_has_key(kf, kProperty, "display-font-size", nullptr)) {
            GError *e = nullptr;
            gint v = g_key_file_get_integer(kf, kProperty, "display-font-size", &e);
            if (!take(e, kProperty, "display-font-size"))
                return false;
            if (v < 0)
                return fail("[property] display-font-size must be >= 0");
            if (v > 0)
                cfg.font_size = (uint32_t)v;
        }
        if (g_key_file_has_key(kf, kProperty, "display-obj-cnt", nullptr) &&
            !get_bool(kProperty, "display-obj-cnt", cfg.display_obj_cnt))
            return false;
        return true;
    }

    StreamInfo &stream(NvDsAnalyticsConfig &cfg, int id)
    {
        auto it = cfg.stream_info.find(id);
        if (it == cfg.stream_info.end()) {
            StreamInfo s{};
            s.config_width = (int)cfg.config_width;
            s.config_height = (int)cfg.config_height;
            it = cfg.stream_info.emplace(id, s).first;
        }
        return it->second;
    }

    bool polygon(const char *group, const char *key, std::vector<std::pair<int, int>> &points)
    {
        std::vector<int> values;
        if (!get_ints(group, key, 0, true, values))
            return false;
        if (values.size() < 6 || values.size() % 2)
            return fail(std::string("[") + group + "] " + key +
                        ": polygon needs at least three x;y pairs");
        for (size_t i = 0; i < values.size(); i += 2)
            points.emplace_back(values[i], values[i + 1]);
        return true;
    }

    bool roi_group(NvDsAnalyticsConfig &cfg, const char *group, int id)
    {
        bool enable = false, inverse = false;
        std::vector<int> classes;
        std::vector<ROIInfo> rois;
        gchar **keys = g_key_file_get_keys(kf, group, nullptr, nullptr);
        bool ok = true;
        for (gchar **k = keys; ok && k && *k; k++) {
            if (!strcmp(*k, kEnable))
                ok = get_bool(group, *k, enable);
            else if (!strcmp(*k, "inverse-roi"))
                ok = get_bool(group, *k, inverse);
            else if (!strcmp(*k, kClassId))
                ok = get_ints(group, *k, 0, false, classes);
            else if (!strncmp(*k, kKeyROI, strlen(kKeyROI))) {
                ROIInfo roi{};
                roi.roi_label = *k + strlen(kKeyROI);
                roi.stream_id = id;
                ok = !roi.roi_label.empty() && polygon(group, *k, roi.roi_pts);
                if (ok) {
                    bool replaced = false;
                    for (auto &old : rois)
                        if (old.roi_label == roi.roi_label) {
                            old = roi;
                            replaced = true;
                        }
                    if (!replaced)
                        rois.push_back(roi);
                }
                else if (roi.roi_label.empty())
                    fail(std::string("[") + group + "] empty ROI label");
            }
        }
        g_strfreev(keys);
        if (!ok)
            return false;
        if (rois.empty())
            return fail(std::string("[") + group + "] no roi-<label> key");
        StreamInfo &s = stream(cfg, id);
        for (auto &roi : rois) {
            roi.enable = enable;
            roi.inverse_roi = inverse;
            roi.operate_on_class = classes;
            s.roi_info.push_back(roi);
        }
        return true;
    }

    bool oc_group(NvDsAnalyticsConfig &cfg, const char *group, int id)
    {
        bool enable = false;
        int object_threshold = 1, time_threshold = 2000;
        std::vector<int> classes;
        std::vector<OverCrowdingInfo> areas;
        gchar **keys = g_key_file_get_keys(kf, group, nullptr, nullptr);
        bool ok = true;
        for (gchar **k = keys; ok && k && *k; k++) {
            if (!strcmp(*k, kEnable))
                ok = get_bool(group, *k, enable);
            else if (!strcmp(*k, kClassId))
                ok = get_ints(group, *k, 0, false, classes);
            else if (!strcmp(*k, "object-threshold") || !strcmp(*k, "time-threshold")) {
                GError *e = nullptr;
                int v = g_key_file_get_integer(kf, group, *k, &e);
                ok = take(e, group, *k);
                if (ok && v < (!strcmp(*k, "object-threshold") ? 1 : 0))
                    ok = fail(std::string("[") + group + "] " + *k + " is out of range");
                if (ok) {
                    if (!strcmp(*k, "object-threshold"))
                        object_threshold = v;
                    else
                        time_threshold = v;
                }
            }
            else if (!strncmp(*k, kKeyROI, strlen(kKeyROI))) {
                OverCrowdingInfo area{};
                area.oc_label = *k + strlen(kKeyROI);
                area.stream_id = id;
                ok = !area.oc_label.empty() && polygon(group, *k, area.roi_pts);
                if (ok) {
                    bool replaced = false;
                    for (auto &old : areas)
                        if (old.oc_label == area.oc_label) {
                            old = area;
                            replaced = true;
                        }
                    if (!replaced)
                        areas.push_back(area);
                }
                else if (area.oc_label.empty())
                    fail(std::string("[") + group + "] empty OC label");
            }
        }
        g_strfreev(keys);
        if (!ok)
            return false;
        if (areas.empty())
            return fail(std::string("[") + group + "] no roi-<label> key");
        StreamInfo &s = stream(cfg, id);
        for (auto &area : areas) {
            area.enable = enable;
            area.operate_on_class = classes;
            area.object_threshold = object_threshold;
            area.time_threshold_in_ms = time_threshold;
            s.overcrowding_info.push_back(area);
        }
        return true;
    }

    bool lc_group(NvDsAnalyticsConfig &cfg, const char *group, int id)
    {
        bool enable = false, extended = true;
        eMode mode = eMode::loose;
        std::vector<int> classes;
        std::vector<LineCrossingInfo> lines;
        gchar **keys = g_key_file_get_keys(kf, group, nullptr, nullptr);
        bool ok = true;
        for (gchar **k = keys; ok && k && *k; k++) {
            if (!strcmp(*k, kEnable)) {
                ok = get_bool(group, *k, enable);
            }
            else if (!strcmp(*k, kExtended)) {
                ok = get_bool(group, *k, extended);
            }
            else if (!strcmp(*k, kClassId)) {
                ok = get_ints(group, *k, 0, false, classes);
            }
            else if (!strcmp(*k, kMode)) {
                ok = get_mode(group, *k, eMode::loose, mode);
            }
            else if (!strncmp(*k, kKeyLC, strlen(kKeyLC))) {
                std::vector<int> v;
                ok = get_ints(group, *k, 8, true, v);
                if (!ok)
                    break;
                LineCrossingInfo lc{};
                lc.lc_label = *k + strlen(kKeyLC);
                lc.lc_dir = std::make_pair(0.0, 0.0);
                lc.mode_dir = eModeDir::use_dir;
                lc.stream_id = id;
                for (int i = 0; i < 8; i += 2)
                    lc.lcdir_pts.emplace_back(v[i], v[i + 1]);
                bool replaced = false;
                for (auto &old : lines)
                    if (old.lc_label == lc.lc_label) {
                        old = lc;
                        replaced = true;
                    }
                if (!replaced)
                    lines.push_back(lc);
            }
            /* other keys: ignored, as DS does (it only prints them) */
        }
        g_strfreev(keys);
        if (!ok)
            return false;
        if (lines.empty())
            return fail(std::string("[") + group + "] no line-crossing-<label> key");
        StreamInfo &s = stream(cfg, id);
        for (auto &lc : lines) {
            lc.enable = enable;
            lc.extended = extended;
            lc.operate_on_class = classes;
            lc.mode = mode;
            s.linecrossing_info.push_back(lc);
        }
        return true;
    }

    bool dir_group(NvDsAnalyticsConfig &cfg, const char *group, int id)
    {
        bool enable = false;
        eMode mode = eMode::balanced;
        std::vector<int> classes;
        std::vector<DirectionInfo> dirs;
        gchar **keys = g_key_file_get_keys(kf, group, nullptr, nullptr);
        bool ok = true;
        for (gchar **k = keys; ok && k && *k; k++) {
            if (!strcmp(*k, kEnable)) {
                ok = get_bool(group, *k, enable);
            }
            else if (!strcmp(*k, kClassId)) {
                ok = get_ints(group, *k, 0, false, classes);
            }
            else if (!strcmp(*k, kMode)) {
                ok = get_mode(group, *k, eMode::balanced, mode);
            }
            else if (!strncmp(*k, kKeyDir, strlen(kKeyDir))) {
                std::vector<int> v;
                ok = get_ints(group, *k, 4, true, v);
                if (!ok)
                    break;
                DirectionInfo d{};
                d.dir_label = *k + strlen(kKeyDir);
                d.dir_data = std::make_pair(0.0, 0.0);
                d.x1y1 = std::make_pair(v[0], v[1]);
                d.x2y2 = std::make_pair(v[2], v[3]);
                d.stream_id = id;
                bool replaced = false;
                for (auto &old : dirs)
                    if (old.dir_label == d.dir_label) {
                        old = d;
                        replaced = true;
                    }
                if (!replaced)
                    dirs.push_back(d);
            }
        }
        g_strfreev(keys);
        if (!ok)
            return false;
        if (dirs.empty())
            return fail(std::string("[") + group + "] no direction-<label> key");
        StreamInfo &s = stream(cfg, id);
        for (auto &d : dirs) {
            d.enable = enable;
            d.operate_on_class = classes;
            d.mode = mode;
            s.direction_info.push_back(d);
        }
        return true;
    }

    /* "<prefix>N" -> N; false if the suffix is not a decimal stream index. */
    static bool stream_index(const char *group, const char *prefix, int &id)
    {
        size_t n = strlen(prefix);
        if (strncmp(group, prefix, n))
            return false;
        const char *p = group + n;
        char *end = nullptr;
        unsigned long v = strtoul(p, &end, 10);
        if (end == p || *end || v > (unsigned long)G_MAXINT)
            return false;
        id = (int)v;
        return true;
    }

    bool run(NvDsAnalyticsConfig &out)
    {
        g_key_file_set_list_separator(kf, ';');
        NvDsAnalyticsConfig cfg;
        if (!property_group(cfg))
            return false;
        gchar **groups = g_key_file_get_groups(kf, nullptr);
        bool ok = true;
        for (gchar **g = groups; ok && g && *g; g++) {
            int id = 0;
            if (!strncmp(*g, kGroupROI, strlen(kGroupROI))) {
                ok = stream_index(*g, kGroupROI, id)
                         ? roi_group(cfg, *g, id)
                         : fail(std::string("bad stream index in [") + *g + "]");
            }
            else if (!strncmp(*g, kGroupOC, strlen(kGroupOC))) {
                ok = stream_index(*g, kGroupOC, id)
                         ? oc_group(cfg, *g, id)
                         : fail(std::string("bad stream index in [") + *g + "]");
            }
            else if (!strncmp(*g, kGroupLC, strlen(kGroupLC))) {
                ok = stream_index(*g, kGroupLC, id)
                         ? lc_group(cfg, *g, id)
                         : fail(std::string("bad stream index in [") + *g + "]");
            }
            else if (!strncmp(*g, kGroupDir, strlen(kGroupDir))) {
                ok = stream_index(*g, kGroupDir, id)
                         ? dir_group(cfg, *g, id)
                         : fail(std::string("bad stream index in [") + *g + "]");
            }
            /* [property] handled above; other groups are ignored. */
        }
        g_strfreev(groups);
        if (!ok)
            return false;
        out = std::move(cfg);
        return true;
    }
};

bool finish(Parser &p, bool ok, NvDsAnalyticsConfig &cfg, std::string *err)
{
    if (ok)
        ok = p.run(cfg);
    g_key_file_free(p.kf);
    if (!ok && err)
        *err = p.err.empty() ? "invalid nvdsanalytics config" : p.err;
    return ok;
}

}  // namespace

bool nvds_analytics_parse_config_file(const char *path, NvDsAnalyticsConfig &cfg, std::string *err)
{
    Parser p{g_key_file_new(), {}};
    GError *e = nullptr;
    bool ok = path && g_key_file_load_from_file(p.kf, path, G_KEY_FILE_NONE, &e);
    if (!ok) {
        p.fail(std::string(path ? path : "(null)") + ": " + (e ? e->message : "no path"));
        if (e)
            g_error_free(e);
    }
    return finish(p, ok, cfg, err);
}

bool nvds_analytics_parse_config_data(const char *data, NvDsAnalyticsConfig &cfg, std::string *err)
{
    Parser p{g_key_file_new(), {}};
    GError *e = nullptr;
    bool ok = data && g_key_file_load_from_data(p.kf, data, (gsize)-1, G_KEY_FILE_NONE, &e);
    if (!ok) {
        p.fail(std::string("config data: ") + (e ? e->message : "null"));
        if (e)
            g_error_free(e);
    }
    return finish(p, ok, cfg, err);
}
