// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// MaskTracker contract tests — derived from includes/nvdstracker.h,
// NvOSD_MaskParams / NvDsInferSegmentationMeta / NvMOTMask, and public
// gst-nvtracker MaskTracker notes (instance-mask association + bbox IoU;
// tracker_confidence 1.0; NvMOTBatchMode_Batch). Not mirrored from the impl.
// Not a SAM2 port: association uses masks already on the detection.
//
// Required: two objects with distinct masks keep stable ids.
// Required: overlapping boxes with different masks do not steal an id
// (geometry is chosen so bbox IoU prefers the wrong track).
#include "mask.h"
#include "nvdstracker.h"

#include "nvdsmeta.h"
#include "nvll_osd_struct.h"

#include <dlfcn.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <tuple>
#include <vector>

#ifndef NVMOT_MASKTRACKER_SO
#define NVMOT_MASKTRACKER_SO ""
#endif
#ifndef MASKTRACKER_CONFIG_PATH
#define MASKTRACKER_CONFIG_PATH ""
#endif

static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

struct Batch {
    NvMOTTrackedObjBatch b{};
    std::vector<NvMOTTrackedObjList> lists;
    std::vector<NvMOTTrackedObj> objs;
    void alloc(uint32_t streams, uint32_t maxPer = 64)
    {
        lists.assign(streams, {});
        objs.assign(streams * maxPer, {});
        for (uint32_t i = 0; i < streams; i++) {
            lists[i].list = &objs[i * maxPer];
            lists[i].numAllocated = maxPer;
        }
        b.list = lists.data();
        b.numAllocated = streams;
        b.numFilled = streams;
    }
};

struct DetFrame {
    std::vector<NvMOTObjToTrack> dets;
    NvMOTFrame f{};
    void set(NvMOTStreamId sid, NvMOTFrameNum fn,
             std::initializer_list<std::tuple<NvMOTClassId, NvMOTRect, float>> in)
    {
        dets.clear();
        dets.reserve(in.size());
        for (auto &[cl, r, cf] : in) {
            NvMOTObjToTrack o{};
            o.classId = cl;
            o.bbox = r;
            o.confidence = cf;
            o.doTracking = true;
            dets.push_back(o);
        }
        f = {};
        f.streamID = sid;
        f.frameNum = fn;
        f.doTracking = true;
        f.srcFrameWidth = 320;
        f.srcFrameHeight = 80;
        f.objectsIn.list = dets.empty() ? nullptr : dets.data();
        f.objectsIn.numFilled = (uint32_t)dets.size();
        f.objectsIn.numAllocated = (uint32_t)dets.size();
        f.objectsIn.detectionDone = true;
    }
};

struct TaggedMask {
    std::vector<float> px;
    MaskTrackerMask view{};
    void pattern(int w, int h, int left_on)
    {
        px.assign((size_t)w * (size_t)h, 0.f);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int on = left_on ? (x < w / 2) : (x >= w / 2);
                px[(size_t)y * (size_t)w + (size_t)x] = on ? 1.f : 0.f;
            }
        view = {};
        view.magic = MASKTRACKER_MASK_MAGIC;
        view.data = px.data();
        view.width = (uint32_t)w;
        view.height = (uint32_t)h;
        view.threshold = 0.5f;
        view.size_bytes = (uint32_t)(px.size() * sizeof(float));
    }
};

static float iou(const NvMOTRect &a, const NvMOTRect &b)
{
    float x1 = a.x > b.x ? a.x : b.x, y1 = a.y > b.y ? a.y : b.y;
    float x2 = a.x + a.width < b.x + b.width ? a.x + a.width : b.x + b.width;
    float y2 = a.y + a.height < b.y + b.height ? a.y + a.height : b.y + b.height;
    if (x2 <= x1 || y2 <= y1)
        return 0.f;
    float inter = (x2 - x1) * (y2 - y1);
    return inter / (a.width * a.height + b.width * b.height - inter);
}

static NvMOTContextHandle cpu_init(const char *cfg_path = nullptr)
{
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    cfg.maxStreams = 4;
    if (cfg_path) {
        cfg.customConfigFilePath = const_cast<char *>(cfg_path);
        cfg.customConfigFilePathSize = (uint16_t)(strlen(cfg_path) + 1);
    }
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "init");
    CHECK(resp.summaryStatus == NvMOTConfigStatus_OK, "cpu config accepted");
    CHECK(ctx != nullptr, "context");
    return ctx;
}

static uint64_t id_of(const NvMOTTrackedObjList &L, const NvMOTObjToTrack *det)
{
    for (uint32_t i = 0; i < L.numFilled; i++)
        if (L.list[i].associatedObjectIn == det)
            return L.list[i].trackingId;
    return 0;
}

/* Geometry so bbox IoU prefers the wrong (right/blue) track. Distinct
 * left/right instance masks must keep the left id. */
static void mask_no_steal(NvMOTContextHandle ctx)
{
    const NvMOTRect left0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect right0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect left1{55.f, 10.f, 50.f, 50.f};
    CHECK(iou(left1, right0) > iou(left1, left0) + 0.3f, "fixture: bbox IoU prefers right");

    TaggedMask mL, mR;
    mL.pattern(8, 8, 1);
    mR.pattern(8, 8, 0);

    Batch b;
    b.alloc(1);
    uint64_t idL = 0, idR = 0;
    for (int fn = 1; fn <= 3; fn++) {
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, left0, 0.9f}, {0, right0, 0.9f}});
        g.dets[0].pPreservedData = &mL.view;
        g.dets[1].pPreservedData = &mR.view;
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "process gallery");
        idL = id_of(b.lists[0], &g.dets[0]);
        idR = id_of(b.lists[0], &g.dets[1]);
    }
    CHECK(idL != 0 && idR != 0 && idL != idR, "two ids after gallery");

    DetFrame h;
    h.set(1, 4, {{0, left1, 0.9f}});
    h.dets[0].pPreservedData = &mL.view;
    NvMOTProcessParams ph{1, &h.f};
    CHECK(NvMOT_Process(ctx, &ph, &b.b) == NvMOTStatus_OK, "process ambiguous");
    uint64_t matched = id_of(b.lists[0], &h.dets[0]);
    CHECK(matched == idL, "mask keeps left id despite higher IoU with right");
    CHECK(matched != idR, "must not steal the right id");
}

static void osd_mask_no_steal(NvMOTContextHandle ctx)
{
    const NvMOTRect left0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect right0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect left1{55.f, 10.f, 50.f, 50.f};
    std::vector<float> lpx(64, 0.f), rpx(64, 0.f);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            lpx[(size_t)y * 8 + (size_t)x] = x < 4 ? 1.f : 0.f;
            rpx[(size_t)y * 8 + (size_t)x] = x >= 4 ? 1.f : 0.f;
        }
    NvOSD_MaskParams osdL{};
    osdL.data = lpx.data();
    osdL.size = (unsigned)(64 * sizeof(float));
    osdL.threshold = 0.5f;
    osdL.width = 8;
    osdL.height = 8;
    NvOSD_MaskParams osdR = osdL;
    osdR.data = rpx.data();

    Batch b;
    b.alloc(1);
    uint64_t idL = 0, idR = 0;
    for (int fn = 1; fn <= 3; fn++) {
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, left0, 0.9f}, {0, right0, 0.9f}});
        g.dets[0].pPreservedData = &osdL;
        g.dets[1].pPreservedData = &osdR;
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "osd gallery");
        idL = id_of(b.lists[0], &g.dets[0]);
        idR = id_of(b.lists[0], &g.dets[1]);
    }
    CHECK(idL != 0 && idR != 0 && idL != idR, "osd two ids");
    DetFrame h;
    h.set(1, 4, {{0, left1, 0.9f}});
    h.dets[0].pPreservedData = &osdL;
    NvMOTProcessParams ph{1, &h.f};
    CHECK(NvMOT_Process(ctx, &ph, &b.b) == NvMOTStatus_OK, "osd ambiguous");
    uint64_t matched = id_of(b.lists[0], &h.dets[0]);
    CHECK(matched == idL, "NvOSD_MaskParams keeps left id");
    CHECK(matched != idR, "NvOSD_MaskParams must not steal");
}

static void objmeta_mask_no_steal(NvMOTContextHandle ctx)
{
    const NvMOTRect left0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect right0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect left1{55.f, 10.f, 50.f, 50.f};
    std::vector<float> lpx(64, 0.f), rpx(64, 0.f);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            lpx[(size_t)y * 8 + (size_t)x] = x < 4 ? 1.f : 0.f;
            rpx[(size_t)y * 8 + (size_t)x] = x >= 4 ? 1.f : 0.f;
        }
    NvDsObjectMeta omL{};
    omL.base_meta.meta_type = NVDS_OBJ_META;
    omL.class_id = 0;
    omL.mask_params.data = lpx.data();
    omL.mask_params.size = (unsigned)(64 * sizeof(float));
    omL.mask_params.threshold = 0.5f;
    omL.mask_params.width = 8;
    omL.mask_params.height = 8;
    NvDsObjectMeta omR = omL;
    omR.mask_params.data = rpx.data();

    Batch b;
    b.alloc(1);
    uint64_t idL = 0, idR = 0;
    for (int fn = 1; fn <= 3; fn++) {
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, left0, 0.9f}, {0, right0, 0.9f}});
        g.dets[0].pPreservedData = &omL;
        g.dets[1].pPreservedData = &omR;
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "objmeta gallery");
        idL = id_of(b.lists[0], &g.dets[0]);
        idR = id_of(b.lists[0], &g.dets[1]);
    }
    CHECK(idL != 0 && idR != 0 && idL != idR, "objmeta two ids");
    DetFrame h;
    h.set(1, 4, {{0, left1, 0.9f}});
    h.dets[0].pPreservedData = &omL;
    NvMOTProcessParams ph{1, &h.f};
    CHECK(NvMOT_Process(ctx, &ph, &b.b) == NvMOTStatus_OK, "objmeta ambiguous");
    CHECK(id_of(b.lists[0], &h.dets[0]) == idL, "NvDsObjectMeta.mask_params keeps left id");
}

static void segmeta_mask_no_steal(NvMOTContextHandle ctx)
{
    const NvMOTRect left0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect right0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect left1{55.f, 10.f, 50.f, 50.f};
    std::vector<int> lmap(64, 0), rmap(64, 0);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            lmap[(size_t)y * 8 + (size_t)x] = x < 4 ? 1 : 0;
            rmap[(size_t)y * 8 + (size_t)x] = x >= 4 ? 1 : 0;
        }
    MaskTrackerSegMeta sL{};
    sL.classes = 2;
    sL.width = 8;
    sL.height = 8;
    sL.class_map = lmap.data();
    MaskTrackerSegMeta sR = sL;
    sR.class_map = rmap.data();

    Batch b;
    b.alloc(1);
    uint64_t idL = 0, idR = 0;
    for (int fn = 1; fn <= 3; fn++) {
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{1, left0, 0.9f}, {1, right0, 0.9f}});
        g.dets[0].pPreservedData = &sL;
        g.dets[1].pPreservedData = &sR;
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "seg gallery");
        idL = id_of(b.lists[0], &g.dets[0]);
        idR = id_of(b.lists[0], &g.dets[1]);
    }
    CHECK(idL != 0 && idR != 0 && idL != idR, "seg two ids");
    DetFrame h;
    h.set(1, 4, {{1, left1, 0.9f}});
    h.dets[0].pPreservedData = &sL;
    NvMOTProcessParams ph{1, &h.f};
    CHECK(NvMOT_Process(ctx, &ph, &b.b) == NvMOTStatus_OK, "seg ambiguous");
    CHECK(id_of(b.lists[0], &h.dets[0]) == idL, "NvDsInferSegmentationMeta keeps left id");
}

/* Public gstnvdsinfer.h indexes probability(c,x,y) as
 * c*width*height+y*width+x. Class IDs include zero; planes must not alias. */
static void segmentation_class_planes()
{
    const int labels[] = {0, 1, 0, 1};
    const float probabilities[] = {1.f, 0.f, 1.f, 0.f, 0.f, 1.f, 0.f, 1.f};
    MaskTrackerSegMeta meta{};
    meta.classes = 2;
    meta.width = meta.height = 2;
    NvMOTObjToTrack object{};
    object.pPreservedData = &meta;
    NvMOTRect box{0.f, 0.f, 2.f, 2.f};
    for (bool probability : {false, true}) {
        meta.class_map = probability ? nullptr : const_cast<int *>(labels);
        meta.class_probabilities_map = probability ? const_cast<float *>(probabilities) : nullptr;
        for (unsigned cls = 0; cls < 2; ++cls) {
            object.classId = cls;
            MaskSrc src{};
            CHECK(masktracker_extract(&object, &src), "valid segmentation class accepted");
            float feature[MASKTRACKER_FEAT * MASKTRACKER_FEAT]{};
            masktracker_to_feat(&src, &box, 2, 2, feature);
            bool exact = true;
            for (int y = 0; y < MASKTRACKER_FEAT; ++y)
                for (int x = 0; x < MASKTRACKER_FEAT; ++x)
                    exact = exact && feature[y * MASKTRACKER_FEAT + x] ==
                                         ((x < MASKTRACKER_FEAT / 2) == (cls == 0) ? 1.f : 0.f);
            CHECK(exact, "class map and class-major probabilities select the requested class");
        }
        object.classId = 2;
        MaskSrc invalid{};
        CHECK(!masktracker_extract(&object, &invalid), "out-of-range segmentation class rejected");
        CHECK(!invalid.valid, "invalid segmentation class leaves no stale mask");
    }
}

/* Public mask buffers are borrowed for the duration of Process.  Invalid
 * metadata must be rejected before a raster read; a clipped full-frame mask
 * must contribute zero outside the source frame, rather than edge pixels. */
static void malformed_masks_and_clipping()
{
    std::vector<float> px(64, 1.f);
    NvOSD_MaskParams osd{};
    osd.data = px.data();
    osd.width = osd.height = 8;
    osd.threshold = 0.5f;
    NvMOTObjToTrack det{};
    det.pPreservedData = &osd;
    MaskSrc src{};
    osd.size = 0;
    CHECK(!masktracker_extract(&det, &src), "zero-size OSD mask rejected");
    osd.size = 63 * sizeof(float);
    CHECK(!masktracker_extract(&det, &src), "truncated OSD mask rejected");
    osd.size = 64 * sizeof(float);
    osd.threshold = -0.1f;
    CHECK(!masktracker_extract(&det, &src), "negative threshold rejected");
    osd.threshold = NAN;
    CHECK(!masktracker_extract(&det, &src), "NaN threshold rejected");
    osd.threshold = 0.5f;
    CHECK(masktracker_extract(&det, &src), "valid borrowed OSD mask accepted");
    MaskTrackerMask tagged{};
    tagged.magic = MASKTRACKER_MASK_MAGIC;
    tagged.data = px.data();
    tagged.width = tagged.height = 8;
    tagged.threshold = 0.5f;
    det.pPreservedData = &tagged;
    CHECK(!masktracker_extract(&det, &src), "zero-size tagged mask rejected");
    tagged.size_bytes = 63 * sizeof(float);
    CHECK(!masktracker_extract(&det, &src), "truncated tagged mask rejected");
    tagged.size_bytes = 64 * sizeof(float);
    CHECK(masktracker_extract(&det, &src), "valid tagged mask accepted");
    float feat[MASKTRACKER_FEAT * MASKTRACKER_FEAT]{};
    NvMOTRect beyond{400.f, 0.f, 10.f, 10.f};
    masktracker_to_feat(&src, &beyond, 8, 8, feat);
    float sum = 0.f;
    for (float v : feat)
        sum += v;
    CHECK(sum == 0.f, "out-of-frame mask contributes no pixels");
    NvMOTRect clipped{-4.f, 0.f, 8.f, 8.f};
    masktracker_to_feat(&src, &clipped, 8, 8, feat);
    sum = 0.f;
    for (float v : feat)
        sum += v;
    CHECK(sum == MASKTRACKER_FEAT * MASKTRACKER_FEAT / 2,
          "partly clipped mask has exactly half its pixels in frame");
    {
        /* A mask finer than the frame: the last in-frame position maps to
         * the mask's last column, also where float scaling rounds up. The
         * element after the mask is a zero sentinel. */
        std::vector<float> wide(8200, 0.f);
        wide[8198] = 1.f;
        MaskSrc fine{};
        fine.f32 = wide.data();
        fine.w = 8199;
        fine.h = 1;
        fine.thresh = 0.5f;
        fine.valid = 1;
        NvMOTRect edge{4093.03101f, 0.f, 2.f, 1.5f};
        masktracker_to_feat(&fine, &edge, 4095, 1, feat);
        CHECK(feat[MASKTRACKER_FEAT - 1] == 1.f, "right frame edge samples the last mask column");
        fine.w = 1;
        fine.h = 8199;
        NvMOTRect bottom{0.f, 4093.03101f, 1.5f, 2.f};
        masktracker_to_feat(&fine, &bottom, 1, 4095, feat);
        CHECK(feat[(MASKTRACKER_FEAT - 1) * MASKTRACKER_FEAT] == 1.f,
              "bottom frame edge samples the last mask row");
    }
    for (float bad : {NAN, INFINITY, -INFINITY}) {
        for (int field = 0; field < 4; ++field) {
            NvMOTRect malformed{0.f, 0.f, 8.f, 8.f};
            if (field == 0)
                malformed.x = bad;
            else if (field == 1)
                malformed.y = bad;
            else if (field == 2)
                malformed.width = bad;
            else
                malformed.height = bad;
            masktracker_to_feat(&src, &malformed, 8, 8, feat);
            sum = 0.f;
            for (float v : feat)
                sum += v;
            CHECK(sum == 0.f, "nonfinite mask geometry contributes no pixels");
        }
    }
    const float left[] = {1.f, 0.f, 1.f, 0.f, 0.f, 0.f};
    const float right[] = {1.f, 1.f, 0.f, 0.f, 0.f, 0.f};
    CHECK(std::fabs(masktracker_iou(left, right, 6) - 1.f / 3.f) < 0.00001f,
          "asymmetric 3-by-2 mask IoU is one intersection over three union pixels");
}

static void invalid_config_rejected()
{
    NvMOTContextHandle ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "matchingScoreWeight4Mask=-1\n") == NvMOTStatus_Error,
          "negative mask weight rejected");
    CHECK(NvMOT_UpdateParams(ctx, "matchingThreshold=1.2\n") == NvMOTStatus_Error,
          "threshold over one rejected");
    CHECK(NvMOT_UpdateParams(ctx, "maxTargetsPerStream=0\n") == NvMOTStatus_Error,
          "zero target cap rejected");
    CHECK(NvMOT_UpdateParams(ctx, "matchingScoreWeight4Iou=0.8\n"
                                  "matchingScoreWeight4Mask=0.7\n") == NvMOTStatus_Error,
          "combined matching weights above one rejected");
    CHECK(NvMOT_UpdateParams(ctx, "matchingScoreWeight4Iou=0\n"
                                  "matchingScoreWeight4Mask=0\n") == NvMOTStatus_Error,
          "zero combined matching weight rejected");
    CHECK(NvMOT_UpdateParams(ctx, "matchingScoreWeight4Mask=0.4junk\n") == NvMOTStatus_Error,
          "malformed numeric value rejected");
    CHECK(NvMOT_UpdateParams(ctx, "unknownAssociationWeight=0.4\n") == NvMOTStatus_Error,
          "unknown config key rejected");
    CHECK(NvMOT_UpdateParams(ctx, "maxTargetsPerStream=2.5\n") == NvMOTStatus_Error,
          "fractional target cap rejected");
    NvMOT_DeInit(ctx);
    if (MASKTRACKER_CONFIG_PATH[0]) {
        ctx = cpu_init(MASKTRACKER_CONFIG_PATH);
        if (ctx)
            NvMOT_DeInit(ctx);
    }
}

static void streams_caps_and_missing_mask()
{
    NvMOTContextHandle ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "maxTargetsPerStream=1\nmaxShadowTrackingAge=1\n"
                                  "minIouDiff4NewTarget=0\n") == NvMOTStatus_OK,
          "stream and target config");
    TaggedMask mask;
    mask.pattern(8, 4, 1);
    DetFrame a, other;
    a.set(1, 1, {{0, {10.f, 10.f, 20.f, 20.f}, 0.9f}, {0, {100.f, 10.f, 20.f, 20.f}, 0.9f}});
    a.dets[0].pPreservedData = &mask.view;
    other.set(2, 1, {{1, {10.f, 10.f, 20.f, 20.f}, 0.9f}});
    NvMOTFrame frames[] = {a.f, other.f};
    Batch b;
    b.alloc(2);
    NvMOTProcessParams pp{2, frames};
    CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "two-stream batch");
    CHECK(b.lists[0].streamID == 1 && b.lists[1].streamID == 2, "batch stream order");
    CHECK(b.lists[0].numFilled == 1, "per-stream target cap");
    uint64_t id1 = id_of(b.lists[0], &a.dets[0]);
    uint64_t id2 = id_of(b.lists[1], &other.dets[0]);
    CHECK(id1 != 0 && id2 != 0, "per-stream ids created");

    DetFrame missing;
    missing.set(1, 2, {{0, {10.f, 10.f, 20.f, 20.f}, 0.9f}});
    Batch single;
    single.alloc(1);
    NvMOTProcessParams pm{1, &missing.f};
    CHECK(NvMOT_Process(ctx, &pm, &single.b) == NvMOTStatus_OK, "missing mask frame");
    CHECK(id_of(single.lists[0], &missing.dets[0]) == id1,
          "missing mask falls back to box and keeps id");

    TaggedMask replacement;
    replacement.pattern(8, 4, 0);
    DetFrame restored;
    restored.set(1, 3, {{0, {10.f, 10.f, 20.f, 20.f}, 0.9f}});
    restored.dets[0].pPreservedData = &replacement.view;
    NvMOTProcessParams pr{1, &restored.f};
    CHECK(NvMOT_Process(ctx, &pr, &single.b) == NvMOTStatus_OK, "restored mask frame");
    CHECK(id_of(single.lists[0], &restored.dets[0]) == id1,
          "missing mask clears stale template before a new mask arrives");

    CHECK(NvMOT_RemoveStreams(ctx, 1) == NvMOTStatus_OK, "remove first stream");
    DetFrame keep;
    keep.set(2, 2, {{1, {10.f, 10.f, 20.f, 20.f}, 0.9f}});
    NvMOTProcessParams pk{1, &keep.f};
    CHECK(NvMOT_Process(ctx, &pk, &single.b) == NvMOTStatus_OK, "retained stream frame");
    CHECK(id_of(single.lists[0], &keep.dets[0]) == id2,
          "removing another stream does not change this id");
    NvMOT_DeInit(ctx);
}

static void out_of_frame_mask_uses_box_fallback()
{
    NvMOTContextHandle ctx = cpu_init();
    TaggedMask mask;
    mask.pattern(8, 8, 1);
    Batch b;
    b.alloc(1);
    DetFrame first;
    first.set(7, 1, {{0, {400.f, 10.f, 20.f, 20.f}, 0.9f}});
    first.dets[0].pPreservedData = &mask.view;
    NvMOTProcessParams p1{1, &first.f};
    CHECK(NvMOT_Process(ctx, &p1, &b.b) == NvMOTStatus_OK, "out-of-frame gallery");
    uint64_t id = id_of(b.lists[0], &first.dets[0]);
    CHECK(id != 0, "out-of-frame target has an id");
    DetFrame second;
    second.set(7, 2, {{0, {400.f, 10.f, 20.f, 20.f}, 0.9f}});
    second.dets[0].pPreservedData = &mask.view;
    NvMOTProcessParams p2{1, &second.f};
    CHECK(NvMOT_Process(ctx, &p2, &b.b) == NvMOTStatus_OK, "out-of-frame next frame");
    CHECK(id_of(b.lists[0], &second.dets[0]) == id,
          "out-of-frame mask falls back to box without losing id");
    NvMOT_DeInit(ctx);
}

static std::string write_cfg(const std::string &text)
{
    char path[] = "/tmp/masktracker_cfg_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        return "";
    CHECK(write(fd, text.data(), text.size()) == (ssize_t)text.size(), "write config");
    close(fd);
    return path;
}

static NvMOTStatus init_file(const std::string &path, NvMOTContextHandle *ctx,
                             NvMOTConfigResponse *resp)
{
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    cfg.customConfigFilePath = const_cast<char *>(path.c_str());
    cfg.customConfigFilePathSize = (uint16_t)(path.size() + 1);
    *ctx = nullptr;
    return NvMOT_Init(&cfg, ctx, resp);
}

/* ll-config-file YAML: section headings (also with trailing blanks or CRLF
 * line ends) are accepted; malformed files are rejected at Init with an
 * Invalid custom-config status. */
static void yaml_config_files()
{
    const std::string body = "%YAML:1.0\n"
                             "BaseConfig:   \n"
                             "  minDetectorConfidence: 0.5\n"
                             "TargetManagement:\n"
                             "  maxShadowTrackingAge: 1\n"
                             "  probationAge: 1\n"
                             "  maxTargetsPerStream: 150\n"
                             "DataAssociator:\n"
                             "  matchingThreshold: 0.3\n"
                             "  minMatchingScore4Iou: 0.1\n"
                             "  checkClassMatch: 1\n"
                             "Segmenter:\n"
                             "  segmenterType: 0\n";
    std::string crlf;
    for (char ch : body)
        crlf += ch == '\n' ? std::string("\r\n") : std::string(1, ch);
    for (const std::string &text : {body, crlf}) {
        std::string path = write_cfg(text);
        NvMOTContextHandle ctx = nullptr;
        NvMOTConfigResponse resp{};
        CHECK(init_file(path, &ctx, &resp) == NvMOTStatus_OK && ctx, "YAML config accepted");
        unlink(path.c_str());
        if (!ctx)
            continue;
        Batch b;
        b.alloc(1);
        DetFrame g;
        g.set(1, 1, {{0, {10.f, 10.f, 20.f, 20.f}, 0.3f}});
        NvMOTProcessParams p{1, &g.f};
        NvMOT_Process(ctx, &p, &b.b);
        CHECK(b.lists[0].numFilled == 0, "minDetectorConfidence 0.5 drops a 0.3 detection");
        g.set(1, 2, {{0, {10.f, 10.f, 20.f, 20.f}, 0.9f}});
        p.frameList = &g.f;
        NvMOT_Process(ctx, &p, &b.b);
        CHECK(b.lists[0].numFilled == 1, "confident detection tracked");
        int reported = 0;
        for (int fn = 3; fn <= 5; fn++) {
            g.set(1, (NvMOTFrameNum)fn, {});
            p.frameList = &g.f;
            NvMOT_Process(ctx, &p, &b.b);
            reported += (int)b.lists[0].numFilled;
        }
        CHECK(reported == 1, "maxShadowTrackingAge 1: one shadow frame, then terminated");
        NvMOT_DeInit(ctx);
    }

    const char *bad[] = {"Tracker:\n  probationAge: 1\n", "maxShadowTrackingAge: nan\n",
                         "DataAssociator:\n  matchingThreshold: \r\n"};
    for (const char *text : bad) {
        std::string path = write_cfg(text);
        NvMOTContextHandle ctx = nullptr;
        NvMOTConfigResponse resp{};
        CHECK(init_file(path, &ctx, &resp) == NvMOTStatus_Error, "malformed config fails Init");
        CHECK(resp.customConfigStatus == NvMOTConfigStatus_Invalid &&
                  resp.summaryStatus == NvMOTConfigStatus_Invalid,
              "malformed config reports Invalid");
        unlink(path.c_str());
    }
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(init_file("/nonexistent/masktracker.yml", &ctx, &resp) == NvMOTStatus_Error,
          "missing config file fails Init");
}

/* Lifecycle and association edges through NvMOT_Process. */
static void association_edges()
{
    NvMOTContextHandle ctx = cpu_init();
    Batch b;
    b.alloc(1);
    TaggedMask left, right;
    left.pattern(8, 8, 1);
    right.pattern(8, 8, 0);
    const NvMOTRect r{20.f, 10.f, 40.f, 40.f};

    /* checkClassMatch 1: a class-1 detection with the same mask never takes
     * the class-0 id, with or without masks. */
    NvMOT_UpdateParams(ctx, "minIouDiff4NewTarget=1\n");
    DetFrame g;
    g.set(1, 1, {{0, r, 0.9f}});
    g.dets[0].pPreservedData = &left.view;
    NvMOTProcessParams p{1, &g.f};
    NvMOT_Process(ctx, &p, &b.b);
    uint64_t id = id_of(b.lists[0], &g.dets[0]);
    g.set(1, 2, {{1, r, 0.9f}});
    g.dets[0].pPreservedData = &left.view;
    p.frameList = &g.f;
    NvMOT_Process(ctx, &p, &b.b);
    uint64_t other = id_of(b.lists[0], &g.dets[0]);
    CHECK(other != 0 && other != id, "mask path: another class never takes the id");
    g.set(1, 3, {{2, r, 0.9f}});
    p.frameList = &g.f;
    NvMOT_Process(ctx, &p, &b.b);
    uint64_t third = id_of(b.lists[0], &g.dets[0]);
    CHECK(third != 0 && third != id && third != other, "box path: another class is a new target");

    /* reset clears the stream. */
    g.set(1, 4, {{0, r, 0.9f}});
    g.f.reset = true;
    p.frameList = &g.f;
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK && b.lists[0].numFilled == 0,
          "reset empties the output");
    NvMOT_DeInit(ctx);

    /* With masks on the track but not on a far detection, box IoU below the
     * threshold never associates. A new detection overlapping a target by
     * more than minIouDiff4NewTarget does not start a target. */
    ctx = cpu_init();
    g.set(1, 1, {{0, r, 0.9f}});
    g.dets[0].pPreservedData = &left.view;
    p.frameList = &g.f;
    NvMOT_Process(ctx, &p, &b.b);
    id = id_of(b.lists[0], &g.dets[0]);
    g.set(1, 2, {{0, {200.f, 10.f, 40.f, 40.f}, 0.9f}, {0, {22.f, 10.f, 40.f, 40.f}, 0.9f}});
    g.dets[1].pPreservedData = &right.view;
    p.frameList = &g.f;
    NvMOT_Process(ctx, &p, &b.b);
    uint64_t far = id_of(b.lists[0], &g.dets[0]);
    CHECK(far != 0 && far != id, "far maskless detection is a new target");
    CHECK(id_of(b.lists[0], &g.dets[1]) == 0,
          "overlapping detection with another mask starts no target (minIouDiff4NewTarget)");
    NvMOT_DeInit(ctx);

    NvMOTConfig cfg{};
    cfg.computeConfig = 0;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "init without compute target");
    CHECK(resp.computeStatus == NvMOTConfigStatus_Unsupported, "no compute target unsupported");
    NvMOTTrackerMiscData misc;
    CHECK(NvMOT_RetrieveMiscData(ctx, &p, &misc) == NvMOTStatus_OK, "misc ok");
    CHECK(NvMOT_Process(ctx, nullptr, &b.b) == NvMOTStatus_Error, "process null");
    CHECK(NvMOT_Query(0, nullptr, nullptr) == NvMOTStatus_Error, "query null");
    CHECK(NvMOT_RemoveStreams(nullptr, 1) == NvMOTStatus_Error, "remove null ctx");
    CHECK(NvMOT_UpdateParams(nullptr, "") == NvMOTStatus_Error, "update null ctx");
    NvMOT_DeInit(ctx);
}

/* mask.h sources: NvMOTMask, NvDsObjectMeta user segmentation meta, tagged
 * class maps; empty or null inputs give no mask. */
static void more_mask_sources()
{
    std::vector<float> px(64, 0.f);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 4; x++)
            px[(size_t)y * 8 + (size_t)x] = 0.9f;
    NvMOTMask mot{};
    mot.data = px.data();
    mot.width = mot.height = 8;
    mot.allocatedSize = 64;
    NvMOTObjToTrack det{};
    det.pPreservedData = &mot;
    MaskSrc src{};
    CHECK(masktracker_extract(&det, &src) && src.valid, "NvMOTMask accepted");
    float feat[MASKTRACKER_FEAT * MASKTRACKER_FEAT];
    NvMOTRect box{0.f, 0.f, 8.f, 8.f};
    masktracker_to_feat(&src, &box, 8, 8, feat);
    float sum = 0.f;
    for (float v : feat)
        sum += v;
    CHECK(sum == MASKTRACKER_FEAT * MASKTRACKER_FEAT / 2, "NvMOTMask left half");
    mot.allocatedSize = 63;
    CHECK(!masktracker_extract(&det, &src), "undersized NvMOTMask rejected");
    CHECK(!masktracker_extract(&det, nullptr), "null output rejected");
    CHECK(!masktracker_extract(nullptr, &src), "null detection rejected");
    masktracker_to_feat(&src, &box, 8, 8, nullptr);

    /* NvDsObjectMeta without mask_params: NVDSINFER_SEGMENTATION_META user
     * meta supplies the mask; other user meta and malformed segmentation
     * meta are skipped. */
    std::vector<int> map(64, 0);
    for (int y = 0; y < 8; y++)
        for (int x = 4; x < 8; x++)
            map[(size_t)y * 8 + (size_t)x] = 3;
    MaskTrackerSegMeta seg{};
    seg.classes = 4;
    seg.width = seg.height = 8;
    seg.class_map = map.data();
    MaskTrackerSegMeta broken{};
    NvDsUserMeta um_other{}, um_broken{}, um_seg{};
    um_other.base_meta.meta_type = NVDS_USER_META;
    um_broken.base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
    um_broken.user_meta_data = &broken;
    um_seg.base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
    um_seg.user_meta_data = &seg;
    GList l3{&um_seg, nullptr, nullptr};
    GList l2{&um_broken, &l3, nullptr};
    GList l1{&um_other, &l2, nullptr};
    GList l0{nullptr, &l1, nullptr};
    NvDsObjectMeta om{};
    om.base_meta.meta_type = NVDS_OBJ_META;
    om.obj_user_meta_list = &l0;
    det.pPreservedData = &om;
    det.classId = 3;
    CHECK(masktracker_extract(&det, &src) && src.valid, "object segmentation meta accepted");
    masktracker_to_feat(&src, &box, 8, 8, feat);
    CHECK(feat[0] == 0.f && feat[MASKTRACKER_FEAT - 1] == 1.f, "class 3 is the right half");
    det.classId = 7;
    CHECK(!masktracker_extract(&det, &src), "class outside the segmentation classes: no mask");

    /* Tagged integer class map. */
    MaskTrackerMask tag{};
    tag.magic = MASKTRACKER_MASK_MAGIC;
    tag.class_map = map.data();
    tag.width = tag.height = 8;
    tag.size_bytes = 64 * sizeof(int);
    det.pPreservedData = &tag;
    det.classId = 3;
    CHECK(masktracker_extract(&det, &src) && src.valid, "tagged class map accepted");
    masktracker_to_feat(&src, &box, 8, 8, feat);
    CHECK(feat[0] == 0.f && feat[MASKTRACKER_FEAT - 1] == 1.f, "tagged class map selects class");
    tag.size_bytes = 63 * sizeof(int);
    CHECK(!masktracker_extract(&det, &src), "truncated class map rejected");

    float empty[4] = {0.f, 0.f, 0.f, 0.f};
    CHECK(masktracker_iou(empty, empty, 4) == 0.f, "two empty masks have IoU 0");
    CHECK(masktracker_iou(nullptr, empty, 4) == 0.f, "null mask IoU 0");
}

int main()
{
    segmentation_class_planes();
    malformed_masks_and_clipping();
    invalid_config_rejected();
    streams_caps_and_missing_mask();
    out_of_frame_mask_uses_box_fallback();
    yaml_config_files();
    association_edges();
    more_mask_sources();
    NvMOTQuery q;
    CHECK(NvMOT_Query(0, nullptr, &q) == NvMOTStatus_OK, "query ok");
    CHECK(q.computeConfig & NVMOTCOMP_CPU, "CPU advertised");
    CHECK(q.batchMode == NvMOTBatchMode_Batch, "plugin requires NvMOTBatchMode_Batch");
    CHECK(q.numTransforms == 0, "mask metadata-only: numTransforms 0");

    CHECK(NvMOT_Init(nullptr, nullptr, nullptr) == NvMOTStatus_Error, "null init is Error");

    NvMOTContextHandle ctx = cpu_init();

    /* Two detections with distinct masks keep stable ids under motion. */
    Batch b;
    b.alloc(1);
    const NvMOTRect a0{20.f, 10.f, 40.f, 50.f};
    const NvMOTRect b0{200.f, 10.f, 40.f, 50.f};
    TaggedMask mA, mB;
    mA.pattern(8, 8, 1);
    mB.pattern(8, 8, 0);
    DetFrame f1;
    f1.set(1, 1, {{0, a0, 0.9f}, {0, b0, 0.9f}});
    f1.dets[0].pPreservedData = &mA.view;
    f1.dets[1].pPreservedData = &mB.view;
    NvMOTProcessParams p{1, &f1.f};
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "process");
    CHECK(b.lists[0].numFilled == 2, "two tracks");
    uint64_t idA = id_of(b.lists[0], &f1.dets[0]);
    uint64_t idB = id_of(b.lists[0], &f1.dets[1]);
    CHECK(idA != 0 && idB != 0 && idA != idB, "distinct ids");
    for (int fn = 2; fn <= 10; fn++) {
        NvMOTRect a{20.f + 4.f * (fn - 1), 10.f, 40.f, 50.f};
        NvMOTRect bb{200.f + 3.f * (fn - 1), 10.f, 40.f, 50.f};
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, a, 0.9f}, {0, bb, 0.9f}});
        g.dets[0].pPreservedData = &mA.view;
        g.dets[1].pPreservedData = &mB.view;
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "process motion");
        CHECK(id_of(b.lists[0], &g.dets[0]) == idA, "left id stable under motion");
        CHECK(id_of(b.lists[0], &g.dets[1]) == idB, "right id stable under motion");
        CHECK(b.lists[0].list[0].confidence == 1.f || b.lists[0].list[1].confidence == 1.f,
              "MaskTracker tracker confidence is 1.0");
    }

    float mask_store[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    b.lists[0].list[0].mask.data = mask_store;
    b.lists[0].list[0].mask.width = 2;
    b.lists[0].list[0].mask.height = 2;
    DetFrame um;
    um.set(1, 11, {{0, {56.f, 10.f, 40.f, 50.f}, 0.9f}, {0, {227.f, 10.f, 40.f, 50.f}, 0.9f}});
    um.dets[0].pPreservedData = &mA.view;
    um.dets[1].pPreservedData = &mB.view;
    p.frameList = &um.f;
    NvMOT_Process(ctx, &p, &b.b);
    bool mask_ok = false;
    for (uint32_t i = 0; i < b.lists[0].numFilled; i++)
        if (b.lists[0].list[i].mask.data == mask_store)
            mask_ok = true;
    CHECK(mask_ok, "mask.data not clobbered");

    NvMOT_DeInit(ctx);
    ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "probationAge=1\nmatchingScoreWeight4Iou=0.3\n"
                                  "matchingScoreWeight4Mask=0.7\n"
                                  "minMatchingScore4Mask=0.25\n") == NvMOTStatus_OK,
          "mask weights");
    mask_no_steal(ctx);
    NvMOT_DeInit(ctx);

    ctx = cpu_init();
    osd_mask_no_steal(ctx);
    NvMOT_DeInit(ctx);

    ctx = cpu_init();
    objmeta_mask_no_steal(ctx);
    NvMOT_DeInit(ctx);

    ctx = cpu_init();
    segmeta_mask_no_steal(ctx);

    CHECK(NvMOT_RetrieveMiscData(ctx, &p, nullptr) == NvMOTStatus_Error, "misc null -> Error");
    NvMOT_DeInit(ctx);

#ifdef NVMOT_MASKTRACKER_SO
    {
        void *h = dlopen(NVMOT_MASKTRACKER_SO, RTLD_NOW);
        CHECK(h != nullptr, "dlopen libnvds_masktracker.so");
        if (h) {
            CHECK(dlsym(h, "NvMOT_Init") && dlsym(h, "NvMOT_DeInit") && dlsym(h, "NvMOT_Process") &&
                      dlsym(h, "NvMOT_Query") && dlsym(h, "NvMOT_RemoveStreams") &&
                      dlsym(h, "NvMOT_RetrieveMiscData"),
                  "dlsym NvMOT_Init/Process/DeInit");
            dlclose(h);
        }
    }
#endif

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_masktracker: all checks passed\n");
    return 0;
}
