/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * NvDsAnalyticCtx results -> the public user-meta structs in
 * includes/nvds_analytics_meta.h, filled the same way the DS 9.1
 * nvdsanalytics element fills them (attach_metadata_object /
 * attach_framemeta_analytics_metadata in the Apache gstnvdsanalytics.cpp).
 */
#ifndef MAINSTREAM_NVDS_ANALYTICS_META_FILL_H
#define MAINSTREAM_NVDS_ANALYTICS_META_FILL_H

#include "nvds_analytics.h"
#include "nvds_analytics_meta.h"

/**
 * True when DS attaches NVDS_USER_OBJ_META_NVDSANALYTICS to this object: the
 * object has a status string (ROI / LC / DIR) or is in an overcrowding ROI.
 */
bool nvds_analytics_obj_has_meta(const ObjInf &obj);

/** Copy per-object results (roi/oc/lc/dir status, objStatus) and set unique_id. */
void nvds_analytics_fill_obj_info(const ObjInf &obj, guint unique_id, NvDsAnalyticsObjInfo &out);

/**
 * Fill the per-frame meta. objCnt is copied. Every *enabled* line of @info has
 * an entry in objLCCurrCnt / objLCCumCnt (0 if no object has crossed yet);
 * disabled lines have none. Enabled ROIs fill objInROIcnt, and enabled
 * overcrowding ROIs fill ocStatus and objInROIcnt.
 */
void nvds_analytics_fill_frame_meta(const StreamInfo &info, const NvDsAnalyticProcessParams &params,
                                    guint unique_id, NvDsAnalyticsFrameMeta &out);

#endif
