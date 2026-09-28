/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "nvds_analytics_overcrowding.h"

#include <limits>

void NvDsOvercrowdingGate::apply(const StreamInfo &info, NvDsAnalyticProcessParams &params)
{
    for (const auto &area : info.overcrowding_info) {
        if (!area.enable)
            continue;

        OverCrowdStatus &status = params.ocStatus[area.oc_label];
        if (status.overCrowdingCount < static_cast<uint32_t>(area.object_threshold)) {
            status.overCrowding = false;
            intervals_.erase(area.oc_label);
            continue;
        }
        if (area.time_threshold_in_ms <= 0) {
            status.overCrowding = true;
            intervals_.erase(area.oc_label);
            continue;
        }

        /* GST_CLOCK_TIME_NONE cannot establish a duration. A PTS rewind also
         * starts a new interval, so a seek cannot reuse an earlier event. */
        if (params.frmPts == std::numeric_limits<uint64_t>::max()) {
            status.overCrowding = false;
            intervals_.erase(area.oc_label);
            continue;
        }
        auto it = intervals_.find(area.oc_label);
        if (it == intervals_.end() || params.frmPts < it->second.last_pts) {
            intervals_[area.oc_label] = {params.frmPts, params.frmPts};
            status.overCrowding = false;
            continue;
        }
        it->second.last_pts = params.frmPts;
        status.overCrowding = (params.frmPts - it->second.start_pts) / 1000000ULL >=
                              static_cast<uint64_t>(area.time_threshold_in_ms);
    }
}
