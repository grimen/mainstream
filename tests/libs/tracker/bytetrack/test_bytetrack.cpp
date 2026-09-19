// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// A11 ByteTrack tests — high/low confidence two-stage association.
#include "nvdstracker.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <tuple>
#include <vector>
static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, m);                                         \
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
static NvMOTFrame mkFrame(NvMOTStreamId sid, NvMOTFrameNum fn,
                          std::initializer_list<std::tuple<NvMOTClassId, NvMOTRect, float>> dets)
{
    NvMOTFrame f{};
    f.streamID = sid;
    f.frameNum = fn;
    f.doTracking = true;
    static thread_local std::vector<NvMOTObjToTrack> keep;
    keep.clear();
    for (auto &[cl, r, cf] : dets) {
        NvMOTObjToTrack o{};
        o.classId = cl;
        o.bbox = r;
        o.confidence = cf;
        o.doTracking = true;
        keep.push_back(o);
    }
    f.objectsIn.list = keep.data();
    f.objectsIn.numFilled = (uint32_t)keep.size();
    f.objectsIn.numAllocated = (uint32_t)keep.size();
    f.objectsIn.detectionDone = true;
    return f;
}

int main()
{
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK && ctx, "init");

    Batch b;
    b.alloc(1);
    /* seed with high-conf */
    NvMOTFrame f = mkFrame(1, 1, {{0, {50, 50, 40, 40}, 0.9f}});
    NvMOTProcessParams p{1, &f};
    NvMOT_Process(ctx, &p, &b.b);
    uint64_t id0 = b.lists[0].numFilled ? b.lists[0].list[0].trackingId : 0;
    CHECK(id0 != 0, "id");
    /* next frame: same box, LOW confidence — stage-2 should keep the ID */
    NvMOTFrame g = mkFrame(1, 2, {{0, {52, 50, 40, 40}, 0.2f}});
    NvMOTProcessParams pg{1, &g};
    NvMOT_Process(ctx, &pg, &b.b);
    CHECK(b.lists[0].numFilled == 1 && b.lists[0].list[0].trackingId == id0,
          "ByteTrack low-conf stage-2 keeps id");

    /* tiny box below min_box_area=10 should be ignored as a new track */
    NvMOTFrame h = mkFrame(1, 3, {{0, {200, 200, 2, 2}, 0.95f}});
    NvMOTProcessParams ph{1, &h};
    NvMOT_Process(ctx, &ph, &b.b);
    /* original track may still exist (lost or matched); no extra tiny track */
    uint32_t tiny = 0;
    for (uint32_t i = 0; i < b.lists[0].numFilled; i++)
        if (b.lists[0].list[i].bbox.width <= 2.f)
            tiny++;
    CHECK(tiny == 0, "min_box_area filters tiny dets");

    NvMOT_DeInit(ctx);
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "reinit");
    b.alloc(1, 64);
    auto t0 = std::chrono::steady_clock::now();
    for (int fn = 1; fn <= 1000; fn++) {
        static thread_local std::vector<NvMOTObjToTrack> keep;
        keep.clear();
        NvMOTFrame fr{};
        fr.streamID = 1;
        fr.frameNum = fn;
        fr.doTracking = true;
        for (int k = 0; k < 64; k++) {
            NvMOTObjToTrack o{};
            o.classId = 0;
            o.bbox = {float(k * 10), 10.f, 8.f, 8.f};
            o.confidence = 0.9f;
            o.doTracking = true;
            keep.push_back(o);
        }
        fr.objectsIn.list = keep.data();
        fr.objectsIn.numFilled = 64;
        fr.objectsIn.numAllocated = 64;
        NvMOTProcessParams pp{1, &fr};
        NvMOT_Process(ctx, &pp, &b.b);
    }
    double per =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() /
        1000.0;
    printf("ByteTrack 1000 frames x 64 tracks: %.3f ms/frame\n", per);
    CHECK(per < 2.0, "CPU budget");
    NvMOT_DeInit(ctx);
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("nvmot_bytetrack: all checks passed\n");
    return 0;
}
