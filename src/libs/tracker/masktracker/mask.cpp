// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// Pull instance masks from pPreservedData: MaskTrackerMask, NvDsObjectMeta
// (NvOSD_MaskParams + NVDSINFER_SEGMENTATION_META), NvOSD_MaskParams,
// NvMOTMask, or NvDsInferSegmentationMeta. Rasterize to MASKTRACKER_FEAT.
#include "mask.h"

#include <glib.h>
#include "nvdsmeta.h"
#include "nvll_osd_struct.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
int in_range(uint32_t w, uint32_t h)
{
    return w >= 2 && h >= 2 && w <= 4096 && h <= 4096;
}

int osd_ok(const NvOSD_MaskParams *m)
{
    if (!m || !m->data || !in_range(m->width, m->height))
        return 0;
    unsigned need = m->width * m->height;
    return m->size == need * (unsigned)sizeof(float) && std::isfinite(m->threshold) &&
           m->threshold >= 0.f && m->threshold <= 1.f;
}

int mot_ok(const NvMOTMask *m)
{
    if (!m || !m->data || !in_range(m->width, m->height))
        return 0;
    uint32_t need = m->width * m->height;
    return m->allocatedSize >= need;
}

int seg_ok(const MaskTrackerSegMeta *s)
{
    if (!s || s->classes < 1 || s->classes > 256 || !in_range(s->width, s->height))
        return 0;
    return s->class_map != nullptr || s->class_probabilities_map != nullptr;
}

void from_osd(const NvOSD_MaskParams *m, MaskSrc *out)
{
    out->f32 = m->data;
    out->i32 = nullptr;
    out->w = m->width;
    out->h = m->height;
    out->thresh = m->threshold;
    out->class_id = -1;
    out->valid = 1;
}

void from_mot(const NvMOTMask *m, MaskSrc *out)
{
    out->f32 = m->data;
    out->i32 = nullptr;
    out->w = m->width;
    out->h = m->height;
    out->thresh = 0.5f;
    out->class_id = -1;
    out->valid = 1;
}

int from_seg(const MaskTrackerSegMeta *s, int class_id, MaskSrc *out)
{
    if (class_id < 0 || static_cast<unsigned>(class_id) >= s->classes)
        return 0;
    out->f32 = s->class_map ? nullptr
                            : s->class_probabilities_map +
                                  static_cast<size_t>(class_id) * s->width * s->height;
    out->i32 = s->class_map;
    out->w = s->width;
    out->h = s->height;
    out->thresh = 0.5f;
    out->class_id = class_id;
    out->valid = 1;
    return 1;
}

int from_obj(const NvDsObjectMeta *om, int class_id, MaskSrc *out)
{
    if (!om || om->base_meta.meta_type != NVDS_OBJ_META)
        return 0;
    if (osd_ok(&om->mask_params)) {
        from_osd(&om->mask_params, out);
        return 1;
    }
    for (NvDsUserMetaList *l = om->obj_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDSINFER_SEGMENTATION_META)
            continue;
        auto *seg = (MaskTrackerSegMeta *)um->user_meta_data;
        if (!seg_ok(seg))
            continue;
        if (from_seg(seg, class_id, out))
            return 1;
    }
    return 0;
}

/* masktracker_to_feat passes ix, iy >= 0 (non-negative positions times
 * positive sizes). Scaling a position just inside the frame onto a mask
 * wider than the frame can round up to w or h. */
float sample_on(const MaskSrc *s, int ix, int iy)
{
    if (ix >= (int)s->w)
        ix = (int)s->w - 1;
    if (iy >= (int)s->h)
        iy = (int)s->h - 1;
    size_t i = (size_t)iy * (size_t)s->w + (size_t)ix;
    if (s->i32) /* class maps come with a class id from the uint16 NvMOTClassId
                 * or from from_seg, which rejects negative ids */
        return s->i32[i] == s->class_id ? 1.f : 0.f;
    return s->f32[i] > s->thresh ? 1.f : 0.f;
}
}  // namespace

int masktracker_extract(const NvMOTObjToTrack *o, MaskSrc *out)
{
    if (!out)
        return 0;
    *out = {};
    if (!o || !o->pPreservedData)
        return 0;
    auto *p = o->pPreservedData;
    auto *tag = static_cast<const MaskTrackerMask *>(p);
    if (tag->magic == MASKTRACKER_MASK_MAGIC) {
        if (tag->data && in_range(tag->width, tag->height) &&
            tag->size_bytes >= (size_t)tag->width * tag->height * sizeof(float) &&
            std::isfinite(tag->threshold) && tag->threshold >= 0.f && tag->threshold <= 1.f) {
            out->f32 = tag->data;
            out->w = tag->width;
            out->h = tag->height;
            out->thresh = tag->threshold;
            out->class_id = (int)o->classId;
            out->valid = 1;
            return 1;
        }
        if (tag->class_map && in_range(tag->width, tag->height) &&
            tag->size_bytes >= (size_t)tag->width * tag->height * sizeof(int)) {
            out->i32 = tag->class_map;
            out->w = tag->width;
            out->h = tag->height;
            out->thresh = 0.5f;
            out->class_id = (int)o->classId;
            out->valid = 1;
            return 1;
        }
        return 0;
    }
    if (from_obj(static_cast<const NvDsObjectMeta *>(p), (int)o->classId, out))
        return 1;
    auto *seg = static_cast<const MaskTrackerSegMeta *>(p);
    if (seg_ok(seg)) {
        return from_seg(seg, (int)o->classId, out);
    }
    auto *osd = static_cast<const NvOSD_MaskParams *>(p);
    if (osd_ok(osd)) {
        from_osd(osd, out);
        return 1;
    }
    auto *mot = static_cast<const NvMOTMask *>(p);
    if (mot_ok(mot)) {
        from_mot(mot, out);
        return 1;
    }
    return 0;
}

void masktracker_to_feat(const MaskSrc *s, const NvMOTRect *bb, uint32_t frame_w, uint32_t frame_h,
                         float *out)
{
    const int feat = MASKTRACKER_FEAT;
    if (!out)
        return;
    std::fill(out, out + feat * feat, 0.f);
    if (!s || !s->valid || (!s->f32 && !s->i32) || s->w == 0 || s->h == 0 ||
        (bb && (!std::isfinite(bb->x) || !std::isfinite(bb->y) || !std::isfinite(bb->width) ||
                !std::isfinite(bb->height) || bb->width <= 0.f || bb->height <= 0.f)))
        return;
    int full = frame_w && frame_h && s->w >= (frame_w * 3u) / 4u && s->h >= (frame_h * 3u) / 4u &&
               bb && bb->width > 1.f && bb->height > 1.f;
    for (int y = 0; y < feat; y++) {
        for (int x = 0; x < feat; x++) {
            int ix, iy;
            float fx = bb ? bb->x + ((float)x + 0.5f) * bb->width / (float)feat : 0.f;
            float fy = bb ? bb->y + ((float)y + 0.5f) * bb->height / (float)feat : 0.f;
            if (bb && frame_w && frame_h &&
                (fx < 0.f || fy < 0.f || fx >= (float)frame_w || fy >= (float)frame_h))
                continue;
            if (full) {
                ix = (int)(fx * (float)s->w / (float)frame_w);
                iy = (int)(fy * (float)s->h / (float)frame_h);
            }
            else {
                ix = (int)(((float)x + 0.5f) * (float)s->w / (float)feat);
                iy = (int)(((float)y + 0.5f) * (float)s->h / (float)feat);
            }
            out[y * feat + x] = sample_on(s, ix, iy);
        }
    }
}

float masktracker_iou(const float *a, const float *b, int n)
{
    if (!a || !b || n <= 0)
        return 0.f;
    float inter = 0.f, uni = 0.f;
    for (int i = 0; i < n; i++) {
        int oa = a[i] > 0.5f;
        int ob = b[i] > 0.5f;
        if (oa && ob)
            inter += 1.f;
        if (oa || ob)
            uni += 1.f;
    }
    if (uni <= 0.f)
        return 0.f;
    return inter / uni;
}
