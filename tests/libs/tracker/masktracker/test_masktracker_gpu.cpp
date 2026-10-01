// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// HIP extra for MaskTracker (#197). CTest SKIP_REGULAR_EXPRESSION is ^SKIP.
// Overlapping boxes: IoU prefers the wrong track; mask overlap must keep the id.
#include "mask.h"
#include "mask_hip.h"
#include "nvdstracker.h"

#include <cstdio>
#include <cmath>
#include <cstring>
#include <tuple>
#include <vector>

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

static uint64_t id_of(const NvMOTTrackedObjList &L, const NvMOTObjToTrack *det)
{
    for (uint32_t i = 0; i < L.numFilled; i++)
        if (L.list[i].associatedObjectIn == det)
            return L.list[i].trackingId;
    return 0;
}

int main(int argc, char **argv)
{
    const bool require_hip = argc > 1 && strcmp(argv[1], "--require-hip") == 0;
    if (!masktracker_hip_available()) {
        if (require_hip) {
            fprintf(stderr, "FAIL HIP device prerequisite requested but unavailable\n");
            return 1;
        }
        printf("SKIP no HIP device\n");
        return 0;
    }

    /* Independent asymmetric 3-by-2 fixture: after 32-column nearest-neighbour
     * rasterization, the shared left column is 11/32 of the union. */
    float a[] = {1.f, 0.f, 1.f, 0.f, 0.f, 0.f};
    float second_mask[] = {1.f, 1.f, 0.f, 0.f, 0.f, 0.f};
    MaskSrc sa{a, nullptr, 3, 2, 0.5f, 0, 1};
    MaskSrc sb{second_mask, nullptr, 3, 2, 0.5f, 0, 1};
    float fa[MASKTRACKER_FEAT * MASKTRACKER_FEAT]{};
    float fb[MASKTRACKER_FEAT * MASKTRACKER_FEAT]{};
    masktracker_to_feat(&sa, nullptr, 0, 0, fa);
    masktracker_to_feat(&sb, nullptr, 0, 0, fb);
    float hip_score = -1.f;
    CHECK(masktracker_hip_iou(fa, 1, fb, 1, MASKTRACKER_FEAT, &hip_score),
          "HIP overlap call succeeds");
    CHECK(std::fabs(masktracker_iou(fa, fb, MASKTRACKER_FEAT * MASKTRACKER_FEAT) - 11.f / 32.f) <
              0.00001f,
          "CPU non-square overlap fixture");
    CHECK(std::fabs(hip_score - 11.f / 32.f) < 0.00001f,
          "HIP non-square overlap agrees with independent fixture");

    NvMOTQuery q{};
    CHECK(NvMOT_Query(0, nullptr, &q) == NvMOTStatus_OK, "query");
    CHECK(q.computeConfig & NVMOTCOMP_GPU, "GPU advertised when HIP exists");

    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_GPU;
    cfg.maxStreams = 2;
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "gpu init");
    CHECK(resp.summaryStatus == NvMOTConfigStatus_OK, "gpu summary");
    CHECK(ctx != nullptr, "gpu ctx");

    const NvMOTRect left0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect right0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect left1{55.f, 10.f, 50.f, 50.f};
    TaggedMask mL, mR;
    mL.pattern(8, 8, 1);
    mR.pattern(8, 8, 0);

    Batch b;
    b.alloc(1);
    uint64_t idL = 0, idR = 0;
    unsigned long long hits0 = masktracker_hip_hits();
    for (int fn = 1; fn <= 3; fn++) {
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, left0, 0.9f}, {0, right0, 0.9f}});
        g.dets[0].pPreservedData = &mL.view;
        g.dets[1].pPreservedData = &mR.view;
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "hip gallery");
        idL = id_of(b.lists[0], &g.dets[0]);
        idR = id_of(b.lists[0], &g.dets[1]);
    }
    CHECK(idL != 0 && idR != 0 && idL != idR, "two hip ids");

    DetFrame h;
    h.set(1, 4, {{0, left1, 0.9f}});
    h.dets[0].pPreservedData = &mL.view;
    NvMOTProcessParams ph{1, &h.f};
    CHECK(NvMOT_Process(ctx, &ph, &b.b) == NvMOTStatus_OK, "hip ambiguous");
    uint64_t matched = id_of(b.lists[0], &h.dets[0]);
    CHECK(matched == idL, "HIP mask overlap keeps left id");
    CHECK(matched != idR, "HIP must not steal the right id");
    CHECK(masktracker_hip_hits() > hits0, "HIP mask-IoU path ran");

    NvMOT_DeInit(ctx);
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_masktracker_gpu: HIP path passed (hits=%llu)\n",
           (unsigned long long)masktracker_hip_hits());
    return 0;
}
