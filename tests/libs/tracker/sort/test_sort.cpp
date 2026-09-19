// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// A11 SORT tests — synthetic sequences, no datasets.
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
    NvMOTQuery q;
    CHECK(NvMOT_Query(0, nullptr, &q) == NvMOTStatus_OK, "query");
    CHECK(q.computeConfig == NVMOTCOMP_CPU, "CPU");

    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK && ctx, "init");

    Batch b;
    b.alloc(1);
    NvMOTFrame f = mkFrame(1, 1, {{0, {100, 100, 50, 60}, 0.9f}});
    NvMOTProcessParams p{1, &f};
    NvMOT_Process(ctx, &p, &b.b);
    uint64_t id0 = b.lists[0].numFilled ? b.lists[0].list[0].trackingId : 0;
    CHECK(id0 != 0, "id");
    /* constant-velocity motion: +5 px/frame — Kalman should keep ID */
    for (int fn = 2; fn <= 20; fn++) {
        float x = 100.f + 5.f * (fn - 1);
        NvMOTFrame g = mkFrame(1, fn, {{0, {x, 100, 50, 60}, 0.9f}});
        NvMOTProcessParams pp{1, &g};
        NvMOT_Process(ctx, &pp, &b.b);
    }
    CHECK(b.lists[0].numFilled == 1 && b.lists[0].list[0].trackingId == id0,
          "SORT stable id under motion");

    /* 1000-frame 64-track budget */
    NvMOT_DeInit(ctx);
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "reinit");
    b.alloc(1, 64);
    auto t0 = std::chrono::steady_clock::now();
    for (int fn = 1; fn <= 1000; fn++) {
        std::vector<std::tuple<NvMOTClassId, NvMOTRect, float>> dets;
        dets.reserve(64);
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
    double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    double per = ms / 1000.0;
    printf("SORT 1000 frames x 64 tracks: %.3f ms/frame\n", per);
    CHECK(per < 2.0, "CPU budget < 2 ms/frame @64 tracks");
    NvMOT_DeInit(ctx);
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("nvmot_sort: all checks passed\n");
    return 0;
}
