/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fill the public nvdsanalytics user-meta structs from NvDsAnalyticCtx results.
 * Mirrors what DS 9.1 attach_metadata_object / attach_framemeta_analytics_metadata
 * (Apache gstnvdsanalytics.cpp) copy, without the display meta.
 */
#include "nvds_analytics_meta_fill.h"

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
