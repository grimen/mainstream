/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * NvDsAnalyticCtx results -> the public user-meta structs in
 * includes/nvds_analytics_meta.h, filled the same way the DS 9.1
 * nvdsanalytics element fills them (attach_metadata_object /
 * attach_framemeta_analytics_metadata in the Apache gstnvdsanalytics.cpp).
 *
 * #317: the display side of those functions as well (frame NvDsDisplayMeta
 * items and the osd-mode=2 object text), kept free of the batch-meta pools so
 * the element only has to copy the items into NvDsDisplayMeta.
 */
#ifndef MAINSTREAM_NVDS_ANALYTICS_META_FILL_H
#define MAINSTREAM_NVDS_ANALYTICS_META_FILL_H

#include <string>
#include <vector>

#include "nvds_analytics.h"
#include "nvds_analytics_meta.h"
#include "nvll_osd_struct.h"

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

/** The [property] display keys the element was configured with. */
struct NvDsAnalyticsOsdParams {
    /** 0: no display, 1: labels + lines, 2: labels with counts + object text */
    unsigned osd_mode = 2;
    unsigned font_size = 12;
    /** "Count for ClassId<N>=<M> ..." label; independent of osd_mode */
    bool display_obj_cnt = false;
};

/** One frame label. params.display_text stays NULL; the text is in @text. */
struct NvDsAnalyticsOsdLabel {
    std::string text;
    NvOSD_TextParams params;
};

/** Frame display items, in the order DS adds them (count, ROI, OC, DIR, LC). */
struct NvDsAnalyticsOsd {
    std::vector<NvDsAnalyticsOsdLabel> labels;
    std::vector<NvOSD_LineParams> lines;
};

/**
 * Frame display items for @info (frame coordinates) and one frame's results.
 * Enabled ROIs / overcrowding ROIs: label + closed polygon; directions: label +
 * arrow; lines: label + direction arrow + the line. osd-mode 2 puts the counts
 * into the labels. Negative arrow-head coordinates are clamped to 0.
 * @out is appended to.
 */
void nvds_analytics_fill_frame_osd(const StreamInfo &info, const NvDsAnalyticProcessParams &params,
                                   const NvDsAnalyticsOsdParams &osd, NvDsAnalyticsOsd &out);

/**
 * osd-mode=2 object text: append the status to @text.display_text (g_malloc'd,
 * replaced with a new g_malloc'd string) or, with no text yet, make the status
 * the label 10 px above the box; invert the box color for ROI / LC hits.
 * Returns false and changes nothing for osd-mode 0 / 1.
 */
bool nvds_analytics_fill_obj_osd(const ObjInf &obj, const NvDsAnalyticsOsdParams &osd,
                                 NvOSD_TextParams &text, NvOSD_RectParams &rect);

#endif
