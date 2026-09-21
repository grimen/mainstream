// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// MaskTracker contract tests (#197) — derived from includes/nvdstracker.h,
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
#include <cstdio>
#include <cstring>
#include <tuple>
#include <vector>

#ifndef NVMOT_MASKTRACKER_SO
#define NVMOT_MASKTRACKER_SO ""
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

int main()
{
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
