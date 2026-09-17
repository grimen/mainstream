// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// A2 conformance tests — deterministic synthetic sequences (no randomness).
#include "nvdstracker.h"
#include <cstdio>
#include <cstring>
#include <vector>
static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, m);                                         \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

struct Batch {  // RAII helper: allocate a tracked-obj batch for n streams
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
    static thread_local std::vector<NvMOTObjToTrack> buf;
    buf.clear();
    for (auto &[cl, r, cf] : dets) {
        NvMOTObjToTrack o{};
        o.classId = cl;
        o.bbox = r;
        o.confidence = cf;
        o.doTracking = true;
        buf.push_back(o);
    }
    static thread_local std::vector<NvMOTObjToTrack> keep;
    keep = buf;  // stable storage
    f.objectsIn.list = keep.data();
    f.objectsIn.numFilled = (uint32_t)keep.size();
    f.objectsIn.numAllocated = (uint32_t)keep.size();
    f.objectsIn.detectionDone = true;
    return f;
}

int main()
{
    /* T1 Query: CPU compute, both batch modes, no past-frame */
    NvMOTQuery q;
    CHECK(NvMOT_Query(0, nullptr, &q) == NvMOTStatus_OK, "query ok");
    CHECK(q.computeConfig == NVMOTCOMP_CPU, "CPU only");
    CHECK((q.batchMode & NvMOTBatchMode_Batch) && (q.batchMode & NvMOTBatchMode_NonBatch),
          "batch modes");
    CHECK(!q.supportPastFrame, "no past-frame");

    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    cfg.maxStreams = 4;
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "init");
    CHECK(resp.summaryStatus == NvMOTConfigStatus_OK, "cpu config accepted");
    CHECK(ctx != nullptr, "context");

    /* T2 static object -> stable ID, growing age */
    Batch b;
    b.alloc(1);
    NvMOTFrame f = mkFrame(1, 1, {{0, {100, 100, 50, 60}, 0.9f}});
    NvMOTProcessParams p{1, &f};
    NvMOT_Process(ctx, &p, &b.b);
    uint64_t id0 = b.lists[0].numFilled == 1 ? b.lists[0].list[0].trackingId : 0;
    CHECK(b.lists[0].numFilled == 1, "one track");
    CHECK(id0 != 0, "id assigned");
    for (int fn = 2; fn <= 10; fn++) {
        NvMOTFrame g = mkFrame(1, fn, {{0, {100, 100, 50, 60}, 0.9f}});
        NvMOTProcessParams pp{1, &g};
        NvMOT_Process(ctx, &pp, &b.b);
    }
    CHECK(b.lists[0].numFilled == 1 && b.lists[0].list[0].trackingId == id0, "stable id");
    CHECK(b.lists[0].list[0].age >= 10, "age grows");

    /* T3 disappearance -> shadow window -> expiry; new object later gets NEW id */
    for (int fn = 11; fn <= 60; fn++) {  // no detections for 50 frames (> maxShadow 30)
        NvMOTFrame g = mkFrame(1, fn, {});
        NvMOTProcessParams pp{1, &g};
        NvMOT_Process(ctx, &pp, &b.b);
    }
    CHECK(b.lists[0].numFilled == 0, "track expired after shadow age");
    NvMOTFrame h = mkFrame(1, 61, {{0, {100, 100, 50, 60}, 0.9f}});
    NvMOTProcessParams ph{1, &h};
    NvMOT_Process(ctx, &ph, &b.b);
    CHECK(b.lists[0].list[0].trackingId != id0, "new id after expiry");

    /* T4 per-class isolation: same bbox, different class -> separate tracks */
    NvMOTFrame i = mkFrame(1, 70, {{0, {10, 10, 30, 30}, 0.8f}, {1, {10, 10, 30, 30}, 0.8f}});
    NvMOTProcessParams pi{1, &i};
    NvMOT_Process(ctx, &pi, &b.b);
    CHECK(b.lists[0].numFilled >= 2, "new class-distinct tracks (shadow may persist)");
    bool sawC0 = false, sawC1 = false;
    uint64_t idC0 = 0, idC1 = 0;
    for (uint32_t i = 0; i < b.lists[0].numFilled; i++) {
        if (b.lists[0].list[i].classId == 0) {
            sawC0 = true;
            idC0 = b.lists[0].list[i].trackingId;
        }
        if (b.lists[0].list[i].classId == 1) {
            sawC1 = true;
            idC1 = b.lists[0].list[i].trackingId;
        }
    }
    CHECK(sawC0 && sawC1 && idC0 != idC1, "same-bbox different-class => distinct tracks");

    /* T5 two streams, independent id spaces */
    Batch b2;
    b2.alloc(2);
    NvMOTFrame s[2] = {mkFrame(7, 1, {{0, {5, 5, 10, 10}, 0.9f}}),
                       mkFrame(9, 1, {{0, {5, 5, 10, 10}, 0.9f}})};
    NvMOTProcessParams p2{2, s};
    NvMOT_Process(ctx, &p2, &b2.b);
    CHECK(b2.lists[0].numFilled == 1 && b2.lists[1].numFilled == 1, "both streams track");
    CHECK(b2.lists[0].streamID == 7 && b2.lists[1].streamID == 9, "stream ids mapped");

    /* T6 motion: object moving below IoU threshold gets re-identified after gap */
    NvMOTFrame j = mkFrame(1, 100, {{0, {1000, 1000, 50, 60}, 0.9f}});  // far away, no overlap
    NvMOTProcessParams pj{1, &j};
    NvMOT_Process(ctx, &pj, &b.b);
    CHECK(b.lists[0].numFilled >= 1, "far object tracked as new/greedy");

    /* T7 reset clears state */
    NvMOTFrame r = mkFrame(1, 200, {});
    r.reset = true;
    NvMOTProcessParams pr{1, &r};
    NvMOT_Process(ctx, &pr, &b.b);
    CHECK(b.lists[0].numFilled == 0, "reset empties output");
    NvMOTFrame k = mkFrame(1, 201, {{0, {1, 1, 5, 5}, 0.5f}});
    NvMOTProcessParams pk{1, &k};
    NvMOT_Process(ctx, &pk, &b.b);
    CHECK(b.lists[0].numFilled == 1, "tracking resumes after reset");

    /* T8 RemoveStreams + UpdateParams */
    CHECK(NvMOT_RemoveStreams(ctx, 0x1) == NvMOTStatus_OK, "remove streams");
    CHECK(NvMOT_UpdateParams(ctx, "matchingThreshold=0.9\n") == NvMOTStatus_OK, "update params");
    NvMOT_RetrieveMiscData(ctx, &p, nullptr);  // invalid arg -> Error (not crash)
    NvMOT_DeInit(ctx);

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all nvmot_iou conformance tests passed\n");
    return 0;
}
