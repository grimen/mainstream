// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// A2 conformance — gst-nvtracker plugin contract (nvdstracker.h + nvtracker_proc.cpp).
#include "nvdstracker.h"
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#ifdef NVMOT_IOU_SO
#include <dlfcn.h>
#endif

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

/* Owns detection storage so two frames in one Process batch cannot alias. */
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
        f.objectsIn.list = dets.data();
        f.objectsIn.numFilled = (uint32_t)dets.size();
        f.objectsIn.numAllocated = (uint32_t)dets.size();
        f.objectsIn.detectionDone = true;
    }
};

static NvMOTContextHandle cpu_init(void)
{
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    cfg.maxStreams = 4;
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "init");
    CHECK(resp.summaryStatus == NvMOTConfigStatus_OK, "cpu config accepted");
    CHECK(ctx != nullptr, "context");
    return ctx;
}

static uint32_t run1(NvMOTContextHandle ctx, Batch *b, DetFrame *g)
{
    NvMOTProcessParams p{1, &g->f};
    CHECK(NvMOT_Process(ctx, &p, &b->b) == NvMOTStatus_OK, "process");
    return b->lists[0].numFilled;
}

/* YAML ll-config-file: probationAge 3 keeps a new target tentative (not
 * reported) until its third associated frame; a tentative target that
 * misses a frame is dropped. maxShadowTrackingAge 1 terminates a confirmed
 * target after its second unseen frame. */
static void yaml_config_probation_and_shadow()
{
    char path[] = "/tmp/nvmot_iou_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp");
    const char *text = "%YAML:1.0\nBaseConfig:\n  minDetectorConfidence: 0\n"
                       "TargetManagement:\n  probationAge: 3\n  maxShadowTrackingAge: 1\n"
                       "DataAssociator:\n  minMatchingScore4Iou: 0.5\n";
    CHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text), "write config");
    close(fd);
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    cfg.customConfigFilePath = path;
    cfg.customConfigFilePathSize = (uint16_t)(strlen(path) + 1);
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "init with YAML");
    unlink(path);
    Batch b;
    b.alloc(1);
    DetFrame g;
    const NvMOTRect r{100, 100, 50, 60};
    g.set(1, 1, {{0, r, 0.9f}});
    CHECK(run1(ctx, &b, &g) == 0, "probation frame 1 not reported");
    g.set(1, 2, {{0, r, 0.9f}});
    CHECK(run1(ctx, &b, &g) == 0, "probation frame 2 not reported");
    g.set(1, 3, {{0, r, 0.9f}});
    CHECK(run1(ctx, &b, &g) == 1, "confirmed on frame 3");
    uint64_t id = b.lists[0].list[0].trackingId;
    g.set(1, 4, {});
    CHECK(run1(ctx, &b, &g) == 1 && b.lists[0].list[0].trackingId == id, "one unseen frame");
    g.set(1, 5, {});
    CHECK(run1(ctx, &b, &g) == 0, "terminated after maxShadowTrackingAge 1");

    g.set(1, 6, {{0, {300, 100, 50, 60}, 0.9f}});
    run1(ctx, &b, &g);
    g.set(1, 7, {});
    run1(ctx, &b, &g);
    for (int fn = 8; fn <= 10; fn++) {
        g.set(1, (NvMOTFrameNum)fn, {{0, {300, 100, 50, 60}, 0.9f}});
        run1(ctx, &b, &g);
    }
    CHECK(b.lists[0].numFilled == 1 && b.lists[0].list[0].age == 3,
          "tentative target that missed a frame restarts its probation");
    NvMOT_DeInit(ctx);
}

/* Two identical detections compete for one target: exactly one keeps the id.
 * Detections with doTracking false are neither matched nor started. */
static void duplicates_and_skipped_detections()
{
    NvMOTContextHandle ctx = cpu_init();
    Batch b;
    b.alloc(1);
    DetFrame g;
    const NvMOTRect r{100, 100, 50, 60};
    g.set(1, 1, {{0, r, 0.9f}});
    run1(ctx, &b, &g);
    uint64_t id = b.lists[0].list[0].trackingId;
    g.set(1, 2, {{0, r, 0.9f}, {0, r, 0.8f}});
    CHECK(run1(ctx, &b, &g) == 2, "duplicate starts a second target");
    uint64_t a = 0, c = 0;
    for (uint32_t i = 0; i < b.lists[0].numFilled; i++) {
        if (b.lists[0].list[i].associatedObjectIn == &g.dets[0])
            a = b.lists[0].list[i].trackingId;
        if (b.lists[0].list[i].associatedObjectIn == &g.dets[1])
            c = b.lists[0].list[i].trackingId;
    }
    CHECK((a == id) != (c == id) && a && c, "exactly one duplicate keeps the id");
    g.set(1, 3, {{0, r, 0.9f}, {0, {300, 300, 20, 20}, 0.9f}});
    g.dets[0].doTracking = false;
    g.dets[1].doTracking = false;
    run1(ctx, &b, &g);
    bool none = true;
    for (uint32_t i = 0; i < b.lists[0].numFilled; i++)
        none = none && b.lists[0].list[i].associatedObjectIn == nullptr;
    CHECK(none, "doTracking false detections are not associated");
    CHECK(b.lists[0].numFilled == 2, "no target started from doTracking false");

    NvMOTTrackerMiscData misc;
    NvMOTProcessParams pp{0, nullptr};
    CHECK(NvMOT_RetrieveMiscData(ctx, &pp, &misc) == NvMOTStatus_OK, "misc ok");
    CHECK(NvMOT_Process(nullptr, &pp, &b.b) == NvMOTStatus_Error, "process null ctx");
    CHECK(NvMOT_RemoveStreams(nullptr, 1) == NvMOTStatus_Error, "remove null ctx");
    CHECK(NvMOT_UpdateParams(nullptr, "") == NvMOTStatus_Error, "update null ctx");
    CHECK(NvMOT_Query(0, nullptr, nullptr) == NvMOTStatus_Error, "query null");
    NvMOT_DeInit(ctx);
}

/* An unreadable ll-config-file keeps the defaults. Each target keeps the
 * detection it overlaps most, whether the two overlaps are equal or not. */
static void missing_config_and_overlap_order()
{
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    char missing[] = "/nonexistent/nvmot_iou.yml";
    cfg.customConfigFilePath = missing;
    cfg.customConfigFilePathSize = (uint16_t)sizeof missing;
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK && ctx, "missing config keeps defaults");
    Batch b;
    b.alloc(1);
    DetFrame g;
    g.set(1, 1, {{0, {0, 0, 100, 100}, 0.9f}, {0, {300, 0, 100, 100}, 0.9f}});
    CHECK(run1(ctx, &b, &g) == 2, "two targets");
    uint64_t left = b.lists[0].list[0].trackingId, right = b.lists[0].list[1].trackingId;
    if (b.lists[0].list[0].associatedObjectIn != &g.dets[0])
        std::swap(left, right);
    struct Step {
        float lx, rx;
    } steps[] = {{5, 295}, {10, 285}};
    NvMOTFrameNum fn = 2;
    for (const Step &st : steps) {
        g.set(1, fn++, {{0, {st.lx, 0, 100, 100}, 0.9f}, {0, {st.rx, 0, 100, 100}, 0.9f}});
        CHECK(run1(ctx, &b, &g) == 2, "no new target");
        uint64_t l = 0, r = 0;
        for (uint32_t i = 0; i < b.lists[0].numFilled; i++) {
            if (b.lists[0].list[i].associatedObjectIn == &g.dets[0])
                l = b.lists[0].list[i].trackingId;
            if (b.lists[0].list[i].associatedObjectIn == &g.dets[1])
                r = b.lists[0].list[i].trackingId;
        }
        CHECK(l == left && r == right, "each target keeps its overlapping detection");
    }
    NvMOT_DeInit(ctx);
}

int main()
{
    /* T1 Query: plugin equality-checks Batch only; metadata-only => 0 transforms. */
    NvMOTQuery q;
    CHECK(NvMOT_Query(0, nullptr, &q) == NvMOTStatus_OK, "query ok");
    CHECK(q.computeConfig == NVMOTCOMP_CPU, "CPU only");
    CHECK(q.batchMode == NvMOTBatchMode_Batch, "plugin requires NvMOTBatchMode_Batch");
    CHECK(q.numTransforms == 0, "metadata-only: numTransforms 0");
    CHECK(!q.supportPastFrame, "no past-frame");

    NvMOTConfig gpu{};
    gpu.computeConfig = NVMOTCOMP_GPU;
    gpu.maxStreams = 1;
    NvMOTContextHandle gctx = nullptr;
    NvMOTConfigResponse gresp{};
    CHECK(NvMOT_Init(&gpu, &gctx, &gresp) == NvMOTStatus_OK, "gpu init returns OK with status");
    CHECK(gresp.computeStatus == NvMOTConfigStatus_Unsupported, "GPU compute rejected");
    CHECK(gresp.summaryStatus == NvMOTConfigStatus_Unsupported, "GPU summary rejected");
    NvMOT_DeInit(gctx);

    CHECK(NvMOT_Init(nullptr, &gctx, nullptr) == NvMOTStatus_Error, "null init is Error");

    NvMOTContextHandle ctx = cpu_init();

    /* T2 static object -> stable ID, growing age; associatedObjectIn = input slot. */
    Batch b;
    b.alloc(1);
    DetFrame f1;
    f1.set(1, 1, {{0, {100, 100, 50, 60}, 0.9f}});
    NvMOTProcessParams p{1, &f1.f};
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "process");
    uint64_t id0 = b.lists[0].numFilled == 1 ? b.lists[0].list[0].trackingId : 0;
    CHECK(b.lists[0].numFilled == 1, "one track");
    CHECK(id0 != 0, "id assigned");
    CHECK(b.lists[0].list[0].associatedObjectIn == &f1.dets[0],
          "matched associatedObjectIn points at input det");
    for (int fn = 2; fn <= 10; fn++) {
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, {100, 100, 50, 60}, 0.9f}});
        NvMOTProcessParams pp{1, &g.f};
        NvMOT_Process(ctx, &pp, &b.b);
        CHECK(b.lists[0].list[0].associatedObjectIn == &g.dets[0], "associatedObjectIn each frame");
    }
    CHECK(b.lists[0].numFilled == 1 && b.lists[0].list[0].trackingId == id0, "stable id");
    CHECK(b.lists[0].list[0].age >= 10, "age grows");

    /* T3 disappearance -> shadow (NULL associatedObjectIn) -> expiry; new id later. */
    for (int fn = 11; fn <= 60; fn++) {
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {});
        NvMOTProcessParams pp{1, &g.f};
        NvMOT_Process(ctx, &pp, &b.b);
        if (fn == 11 && b.lists[0].numFilled == 1)
            CHECK(b.lists[0].list[0].associatedObjectIn == nullptr,
                  "shadow has NULL associatedObjectIn");
    }
    CHECK(b.lists[0].numFilled == 0, "track expired after shadow age");
    DetFrame h;
    h.set(1, 61, {{0, {100, 100, 50, 60}, 0.9f}});
    NvMOTProcessParams ph{1, &h.f};
    NvMOT_Process(ctx, &ph, &b.b);
    CHECK(b.lists[0].list[0].trackingId != id0, "new id after expiry");

    /* T4 per-class isolation */
    DetFrame i;
    i.set(1, 70, {{0, {10, 10, 30, 30}, 0.8f}, {1, {10, 10, 30, 30}, 0.8f}});
    NvMOTProcessParams pi{1, &i.f};
    NvMOT_Process(ctx, &pi, &b.b);
    CHECK(b.lists[0].numFilled >= 2, "class-distinct tracks");
    bool sawC0 = false, sawC1 = false;
    uint64_t idC0 = 0, idC1 = 0;
    for (uint32_t k = 0; k < b.lists[0].numFilled; k++) {
        if (b.lists[0].list[k].classId == 0) {
            sawC0 = true;
            idC0 = b.lists[0].list[k].trackingId;
        }
        if (b.lists[0].list[k].classId == 1) {
            sawC1 = true;
            idC1 = b.lists[0].list[k].trackingId;
        }
    }
    CHECK(sawC0 && sawC1 && idC0 != idC1, "same-bbox different-class => distinct tracks");

    /* T5 two streams, independent storage + ids */
    Batch b2;
    b2.alloc(2);
    DetFrame s0, s1;
    s0.set(7, 1, {{0, {5, 5, 10, 10}, 0.9f}});
    s1.set(9, 1, {{0, {50, 50, 10, 10}, 0.9f}});
    NvMOTFrame sframes[2] = {s0.f, s1.f};
    NvMOTProcessParams p2{2, sframes};
    NvMOT_Process(ctx, &p2, &b2.b);
    CHECK(b2.lists[0].numFilled == 1 && b2.lists[1].numFilled == 1, "both streams track");
    CHECK(b2.lists[0].streamID == 7 && b2.lists[1].streamID == 9, "stream ids mapped");
    CHECK(b2.lists[0].list[0].associatedObjectIn == &s0.dets[0], "stream 7 associatedObjectIn");
    CHECK(b2.lists[1].list[0].associatedObjectIn == &s1.dets[0], "stream 9 associatedObjectIn");
    CHECK(b2.lists[0].list[0].bbox.x == 5.f && b2.lists[1].list[0].bbox.x == 50.f,
          "frames do not alias detection storage");

    /* T6 far bbox is a new id, not a reuse of a nearby track. */
    uint64_t before_far = b.lists[0].list[0].trackingId;
    DetFrame j;
    j.set(1, 100, {{0, {1000, 1000, 50, 60}, 0.9f}});
    NvMOTProcessParams pj{1, &j.f};
    NvMOT_Process(ctx, &pj, &b.b);
    bool saw_new = false;
    for (uint32_t k = 0; k < b.lists[0].numFilled; k++)
        if (b.lists[0].list[k].trackingId != before_far && b.lists[0].list[k].bbox.x > 500.f)
            saw_new = true;
    CHECK(saw_new, "far object gets a new id");

    /* T7 reset clears state */
    DetFrame r;
    r.set(1, 200, {});
    r.f.reset = true;
    NvMOTProcessParams pr{1, &r.f};
    NvMOT_Process(ctx, &pr, &b.b);
    CHECK(b.lists[0].numFilled == 0, "reset empties output");
    DetFrame k;
    k.set(1, 201, {{0, {1, 1, 5, 5}, 0.5f}});
    NvMOTProcessParams pk{1, &k.f};
    NvMOT_Process(ctx, &pk, &b.b);
    CHECK(b.lists[0].numFilled == 1, "tracking resumes after reset");

    /* T8 RemoveStreams: header predicate (id & mask) == mask, not != 0. */
    NvMOT_DeInit(ctx);
    ctx = cpu_init();
    Batch br;
    br.alloc(2);
    DetFrame a, c;
    a.set(1, 1, {{0, {0, 0, 10, 10}, 0.9f}});
    c.set(3, 1, {{0, {0, 0, 10, 10}, 0.9f}});
    NvMOTFrame ac[2] = {a.f, c.f};
    NvMOTProcessParams pac{2, ac};
    NvMOT_Process(ctx, &pac, &br.b);
    CHECK(NvMOT_RemoveStreams(ctx, 3) == NvMOTStatus_OK, "remove mask 3");
    a.set(1, 2, {{0, {0, 0, 10, 10}, 0.9f}});
    c.set(3, 2, {{0, {0, 0, 10, 10}, 0.9f}});
    ac[0] = a.f;
    ac[1] = c.f;
    NvMOT_Process(ctx, &pac, &br.b);
    uint32_t age1 = 0, age3 = 0;
    uint32_t filled1 = 0, filled3 = 0;
    for (uint32_t si = 0; si < 2; si++) {
        if (br.lists[si].streamID == 1) {
            filled1 = br.lists[si].numFilled;
            if (filled1)
                age1 = br.lists[si].list[0].age;
        }
        if (br.lists[si].streamID == 3) {
            filled3 = br.lists[si].numFilled;
            if (filled3)
                age3 = br.lists[si].list[0].age;
        }
    }
    CHECK(filled1 == 1 && age1 >= 2, "stream 1 kept (1&3)!=3; age continues");
    CHECK(filled3 == 1 && age3 == 1, "stream 3 removed and restarted at age 1");

    /* T9 UpdateParams actually changes association. IoU( (0,0,100,100), (20,0,100,100) )=0.667 */
    NvMOT_DeInit(ctx);
    ctx = cpu_init();
    Batch bu;
    bu.alloc(1);
    DetFrame u0;
    u0.set(1, 1, {{0, {0, 0, 100, 100}, 0.9f}});
    NvMOTProcessParams pu{1, &u0.f};
    NvMOT_Process(ctx, &pu, &bu.b);
    uint64_t uid = bu.lists[0].list[0].trackingId;
    CHECK(NvMOT_UpdateParams(ctx, "matchingThreshold=0.9\n") == NvMOTStatus_OK, "update params");
    DetFrame u1;
    u1.set(1, 2, {{0, {20, 0, 100, 100}, 0.9f}});
    pu.frameList = &u1.f;
    NvMOT_Process(ctx, &pu, &bu.b);
    bool det_kept_old_id = false;
    for (uint32_t n = 0; n < bu.lists[0].numFilled; n++) {
        if (bu.lists[0].list[n].associatedObjectIn == &u1.dets[0] &&
            bu.lists[0].list[n].trackingId == uid)
            det_kept_old_id = true;
    }
    CHECK(!det_kept_old_id, "threshold 0.9 rejects IoU 0.667 (shadow may remain)");

    /* T10 caller-owned mask.data survives Process (plugin allocateMaskMemory). */
    float mask_store[8] = {0.1f, 0.2f, 0.3f, 0.4f};
    bu.lists[0].list[0].mask.data = mask_store;
    bu.lists[0].list[0].mask.width = 2;
    bu.lists[0].list[0].mask.height = 2;
    bu.lists[0].list[0].mask.allocatedSize = 8;
    DetFrame um;
    um.set(1, 3, {{0, {20, 0, 100, 100}, 0.9f}});
    pu.frameList = &um.f;
    NvMOT_Process(ctx, &pu, &bu.b);
    CHECK(bu.lists[0].list[0].mask.data == mask_store, "mask.data not clobbered");
    CHECK(bu.lists[0].list[0].mask.width == 2 && bu.lists[0].list[0].mask.height == 2,
          "mask dims not clobbered");

    CHECK(NvMOT_RetrieveMiscData(ctx, &pu, nullptr) == NvMOTStatus_Error, "misc null -> Error");
    NvMOT_DeInit(ctx);

#ifdef NVMOT_IOU_SO
    {
        void *h = dlopen(NVMOT_IOU_SO, RTLD_NOW);
        CHECK(h != nullptr, "dlopen libnvds_nvmot_iou.so");
        if (h) {
            CHECK(dlsym(h, "NvMOT_Init") && dlsym(h, "NvMOT_DeInit") && dlsym(h, "NvMOT_Process") &&
                      dlsym(h, "NvMOT_Query") && dlsym(h, "NvMOT_RemoveStreams") &&
                      dlsym(h, "NvMOT_RetrieveMiscData") && dlsym(h, "NvMOT_UpdateParams"),
                  "dlsym all NvMOT_*");
            dlclose(h);
        }
    }
#endif

    yaml_config_probation_and_shadow();
    duplicates_and_skipped_detections();
    missing_config_and_overlap_order();
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all nvmot_iou conformance tests passed\n");
    return 0;
}
