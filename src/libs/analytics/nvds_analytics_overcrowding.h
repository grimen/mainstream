/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_NVDS_ANALYTICS_OVERCROWDING_H
#define MAINSTREAM_NVDS_ANALYTICS_OVERCROWDING_H

#include <cstdint>
#include <string>
#include <unordered_map>

#include "nvds_analytics.h"

/* Per-stream temporal state for the public overcrowding time-threshold.
 * Apply after NvDsAnalyticCtx::processSource(), before frame meta or OSD fill.
 * The CPU core supplies current ROI membership counts; this gate delays only
 * the overCrowding event. One instance is needed per source/pad. */
class NvDsOvercrowdingGate {
  public:
    void apply(const StreamInfo &info, NvDsAnalyticProcessParams &params);
    void reset()
    {
        intervals_.clear();
    }

  private:
    struct Interval {
        uint64_t start_pts;
        uint64_t last_pts;
    };
    std::unordered_map<std::string, Interval> intervals_;
};

#endif
