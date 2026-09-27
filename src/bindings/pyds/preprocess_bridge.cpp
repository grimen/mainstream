// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// #446: read-only bridge for the public C++ ROI vector in preprocess user meta.
#include "nvdsmeta.h"
#include "nvdspreprocess_meta.h"

#include <cstddef>

extern "C" size_t mainstream_preprocess_roi_count(const void *ptr)
{
    const auto *meta = static_cast<const GstNvDsPreProcessBatchMeta *>(ptr);
    return meta ? meta->roi_vector.size() : 0;
}

extern "C" int mainstream_preprocess_roi_box(const void *ptr, size_t index, float *out)
{
    const auto *meta = static_cast<const GstNvDsPreProcessBatchMeta *>(ptr);
    if (!meta || !out || index >= meta->roi_vector.size())
        return 0;
    const auto &roi = meta->roi_vector[index].roi;
    out[0] = roi.left;
    out[1] = roi.top;
    out[2] = roi.width;
    out[3] = roi.height;
    return 1;
}

extern "C" void *mainstream_preprocess_roi_frame_meta(const void *ptr, size_t index)
{
    const auto *meta = static_cast<const GstNvDsPreProcessBatchMeta *>(ptr);
    return meta && index < meta->roi_vector.size()
               ? meta->roi_vector[index].frame_meta : nullptr;
}
