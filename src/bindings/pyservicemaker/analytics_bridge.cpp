// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Read-only C ABI for the C++ std::vector/map fields in nvds_analytics_meta.h.
// Returned JSON is a thread-local snapshot; copy it before the next call.
#include "nvds_analytics_meta.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
thread_local std::string result;

void quoted(const std::string &s)
{
    result += '"';
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            result += '\\';
            result += static_cast<char>(c);
        } else if (c < 0x20) {
            char esc[7];
            std::snprintf(esc, sizeof esc, "\\u%04x", c);
            result += esc;
        } else {
            result += static_cast<char>(c);
        }
    }
    result += '"';
}

void string_list(const std::vector<std::string> &items)
{
    result += '[';
    bool first = true;
    for (const auto &v : items) {
        if (!first) result += ',';
        first = false;
        quoted(v);
    }
    result += ']';
}

template <typename K, typename V>
void count_map(const std::unordered_map<K, V> &items)
{
    result += '{';
    bool first = true;
    for (const auto &[k, v] : items) {
        if (!first) result += ',';
        first = false;
        quoted(std::to_string(k));
        result += ':';
        result += std::to_string(v);
    }
    result += '}';
}

template <typename V>
void count_map(const std::unordered_map<std::string, V> &items)
{
    result += '{';
    bool first = true;
    for (const auto &[k, v] : items) {
        if (!first) result += ',';
        first = false;
        quoted(k);
        result += ':';
        result += std::to_string(v);
    }
    result += '}';
}
} // namespace

extern "C" const char *mainstream_analytics_obj_json(const void *ptr)
{
    if (!ptr) return nullptr;
    const auto &m = *static_cast<const NvDsAnalyticsObjInfo *>(ptr);
    result = "{\"roi_status\":";
    string_list(m.roiStatus);
    result += ",\"oc_status\":";
    string_list(m.ocStatus);
    result += ",\"lc_status\":";
    string_list(m.lcStatus);
    result += ",\"dir_status\":";
    quoted(m.dirStatus);
    result += ",\"obj_status\":";
    quoted(m.objStatus);
    result += ",\"unique_id\":" + std::to_string(m.unique_id) + '}';
    return result.c_str();
}

extern "C" const char *mainstream_analytics_frame_json(const void *ptr)
{
    if (!ptr) return nullptr;
    const auto &m = *static_cast<const NvDsAnalyticsFrameMeta *>(ptr);
    result = "{\"oc_status\":";
    count_map(m.ocStatus);
    result += ",\"obj_in_roi_cnt\":";
    count_map(m.objInROIcnt);
    result += ",\"obj_lc_curr_cnt\":";
    count_map(m.objLCCurrCnt);
    result += ",\"obj_lc_cum_cnt\":";
    count_map(m.objLCCumCnt);
    result += ",\"obj_cnt\":";
    count_map(m.objCnt);
    result += ",\"unique_id\":" + std::to_string(m.unique_id) + '}';
    return result.c_str();
}
