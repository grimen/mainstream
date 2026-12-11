// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// A11 ByteTrack tests — high/low confidence two-stage association.
#include "nvdstracker.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>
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

static std::string write_cfg(const char *text)
{
    char path[] = "/tmp/nvmot_cfg_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0)
        return "";
    FILE *f = fdopen(fd, "w");
    fputs(text, f);
    fclose(f);
    return path;
}

static NvMOTContextHandle init_with(const std::string &path, NvMOTConfigResponse *resp = nullptr)
{
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    if (!path.empty()) {
        cfg.customConfigFilePath = const_cast<char *>(path.c_str());
        cfg.customConfigFilePathSize = (uint16_t)(path.size() + 1);
    }
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse r{};
    CHECK(NvMOT_Init(&cfg, &ctx, resp ? resp : &r) == NvMOTStatus_OK && ctx, "init with config");
    return ctx;
}

static uint32_t run1(NvMOTContextHandle ctx, Batch *b, NvMOTFrame f)
{
    NvMOTProcessParams p{1, &f};
    CHECK(NvMOT_Process(ctx, &p, &b->b) == NvMOTStatus_OK, "process");
    return b->lists[0].numFilled;
}

/* ll-config-file YAML: ByteTrack keys under a section header. A 0.9 detection
 * is below track_high_thresh 0.95, so it never starts a target. */
static void config_file_forms()
{
    const char *forms[] = {"%YAML:1.0\nByteTrack:\n  track_high_thresh: 0.95\n"
                           "  track_low_thresh: 0.1\n  match_thresh: 0.8\n  buffer_size: 30\n"
                           "  min_box_area: 10\n  probationAge: 1\n",
                           "track_high_thresh = 0.95\n"};
    for (const char *text : forms) {
        std::string path = write_cfg(text);
        NvMOTContextHandle ctx = init_with(path);
        Batch b;
        b.alloc(1);
        CHECK(run1(ctx, &b, mkFrame(1, 1, {{0, {50, 50, 40, 40}, 0.9f}})) == 0,
              "detection below track_high_thresh starts no target");
        CHECK(run1(ctx, &b, mkFrame(1, 2, {{0, {50, 50, 40, 40}, 0.97f}})) == 1,
              "detection above track_high_thresh starts a target");
        NvMOT_DeInit(ctx);
        unlink(path.c_str());
    }
    NvMOTContextHandle ctx = init_with("/nonexistent/bytetrack.yml");
    Batch b;
    b.alloc(1);
    CHECK(run1(ctx, &b, mkFrame(1, 1, {{0, {50, 50, 40, 40}, 0.9f}})) == 1,
          "missing config keeps the defaults");
    NvMOT_DeInit(ctx);
}

static void lifecycle()
{
    NvMOTContextHandle ctx = init_with("");
    Batch b;
    b.alloc(1);
    /* buffer_size 0: a target that misses one frame is removed. Detections
     * under track_low_thresh are ignored even for association. */
    CHECK(NvMOT_UpdateParams(ctx, "buffer_size: 0\ntrack_low_thresh: 0.3\n") == NvMOTStatus_OK,
          "update");
    run1(ctx, &b, mkFrame(1, 1, {{0, {50, 50, 40, 40}, 0.9f}}));
    CHECK(run1(ctx, &b, mkFrame(1, 2, {{0, {50, 50, 40, 40}, 0.2f}})) == 0,
          "below track_low_thresh: unmatched target removed at buffer_size 0");
    NvMOT_UpdateParams(ctx, "track_low_thresh = 0.1\nmaxShadowTrackingAge: 1\n");
    run1(ctx, &b, mkFrame(1, 3, {{0, {50, 50, 40, 40}, 0.9f}}));
    uint64_t id = b.lists[0].numFilled ? b.lists[0].list[0].trackingId : 0;
    CHECK(run1(ctx, &b, mkFrame(1, 4, {{0, {50, 50, 40, 40}, 0.2f}})) == 1 &&
              b.lists[0].list[0].trackingId == id,
          "low-confidence detection keeps the target (stage 2)");
    run1(ctx, &b, mkFrame(1, 5, {{1, {50, 50, 40, 40}, 0.9f}}));
    bool other = false;
    for (uint32_t i = 0; i < b.lists[0].numFilled; i++)
        other = other || (b.lists[0].list[i].classId == 1 && b.lists[0].list[i].trackingId != id);
    CHECK(other, "another class never takes the id");
    CHECK(run1(ctx, &b, mkFrame(1, 6, {})) == 1,
          "class-0 target gone after 2 misses; class 1 kept");
    CHECK(run1(ctx, &b, mkFrame(1, 7, {})) == 0, "two misses terminate it");
    NvMOTFrame skip = mkFrame(1, 9, {{0, {300, 100, 50, 60}, 0.9f}});
    const_cast<NvMOTObjToTrack *>(skip.objectsIn.list)[0].doTracking = false;
    CHECK(run1(ctx, &b, skip) == 0, "doTracking false is not tracked");
    run1(ctx, &b, mkFrame(1, 10, {{0, {10, 10, 20, 20}, 0.9f}, {0, {300, 10, 20, 20}, 0.9f}}));
    b.lists[0].numAllocated = 1;
    run1(ctx, &b, mkFrame(1, 11, {{0, {10, 10, 20, 20}, 0.9f}, {0, {300, 10, 20, 20}, 0.9f}}));
    CHECK(b.lists[0].numFilled == 1, "output never exceeds numAllocated");
    b.alloc(1);
    NvMOTFrame r = mkFrame(1, 12, {{0, {10, 10, 20, 20}, 0.9f}});
    r.reset = true;
    CHECK(run1(ctx, &b, r) == 0, "reset empties the stream");
    CHECK(run1(ctx, &b, mkFrame(1, 13, {})) == 0, "reset dropped every target");

    Batch two;
    two.alloc(2);
    for (int fn = 1; fn <= 3; fn++) {
        if (fn == 3)
            CHECK(NvMOT_RemoveStreams(ctx, 3) == NvMOTStatus_OK, "remove streams");
        NvMOTFrame fr[2] = {mkFrame(1, fn, {{0, {50, 50, 20, 20}, 0.9f}}), {}};
        std::vector<NvMOTObjToTrack> keep(fr[0].objectsIn.list, fr[0].objectsIn.list + 1);
        fr[0].objectsIn.list = keep.data();
        fr[1] = mkFrame(3, fn, {{0, {50, 50, 20, 20}, 0.9f}});
        NvMOTProcessParams pp{2, fr};
        NvMOT_Process(ctx, &pp, &two.b);
    }
    CHECK(two.lists[0].numFilled == 1 && two.lists[0].list[0].age >= 3, "stream 1 continues");
    CHECK(two.lists[1].numFilled == 1 && two.lists[1].list[0].age == 1, "stream 3 restarted");

    NvMOTTrackerMiscData misc;
    NvMOTProcessParams none{0, nullptr};
    CHECK(NvMOT_RetrieveMiscData(ctx, &none, &misc) == NvMOTStatus_OK, "misc ok");
    CHECK(NvMOT_RetrieveMiscData(ctx, &none, nullptr) == NvMOTStatus_Error, "misc null");
    CHECK(NvMOT_Process(ctx, nullptr, &b.b) == NvMOTStatus_Error, "process null");
    CHECK(NvMOT_RemoveStreams(nullptr, 1) == NvMOTStatus_Error, "remove null ctx");
    CHECK(NvMOT_UpdateParams(nullptr, "") == NvMOTStatus_Error, "update null ctx");
    NvMOTQuery q;
    CHECK(NvMOT_Query(0, nullptr, &q) == NvMOTStatus_OK && (q.computeConfig & NVMOTCOMP_CPU),
          "query CPU");
    CHECK(NvMOT_Query(0, nullptr, nullptr) == NvMOTStatus_Error, "query null");
    NvMOT_DeInit(ctx);

    NvMOTConfig gpu{};
    gpu.computeConfig = NVMOTCOMP_GPU;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&gpu, &ctx, &resp) == NvMOTStatus_OK, "gpu init returns status");
    CHECK(resp.computeStatus == NvMOTConfigStatus_Unsupported, "GPU-only is unsupported");
    NvMOT_DeInit(ctx);
    CHECK(NvMOT_Init(nullptr, &ctx, nullptr) != NvMOTStatus_OK, "null config fails");
}

/* matchingThreshold (the gst-nvtracker name for match_thresh) is the least
 * IoU a target accepts: a box moved to IoU 0.9 keeps its id at the default
 * and starts a new target at 0.95. */
static void matching_threshold_alias()
{
    for (const char *cfg : {"", "matchingThreshold: 0.95\n"}) {
        NvMOTContextHandle ctx = init_with("");
        if (cfg[0])
            CHECK(NvMOT_UpdateParams(ctx, cfg) == NvMOTStatus_OK, "update matchingThreshold");
        Batch b;
        b.alloc(1);
        run1(ctx, &b, mkFrame(1, 1, {{0, {50, 50, 40, 40}, 0.9f}}));
        CHECK(b.lists[0].numFilled == 1, "one target");
        /* Without association the moved box starts a second target. */
        CHECK(run1(ctx, &b, mkFrame(1, 2, {{0, {52, 50, 40, 40}, 0.9f}})) == (cfg[0] ? 2u : 1u),
              "matchingThreshold decides whether IoU 0.9 associates");
        NvMOT_DeInit(ctx);
    }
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
    config_file_forms();
    lifecycle();
    matching_threshold_alias();
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("nvmot_bytetrack: all checks passed\n");
    return 0;
}
