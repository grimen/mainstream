// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// NvDeepSORT contract tests (#196) — derived from includes/nvdstracker.h,
// public gst-nvtracker DeepSORT config keys, and the DeepSORT paper's
// appearance+IOU assignment (arXiv:1703.07402). Not mirrored from the impl.
//
// Required: two detections keep a stable id across frames (SORT-class).
// Optional: appearance breaks an IOU-preferred wrong match (histogram, or
// MIGraphX when libmigraphx_c + ONNX exist; else SKIP that path).
#include "nvdstracker.h"

#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>
#include <vector>

#ifndef NVMOT_DEEPSORT_SO
#define NVMOT_DEEPSORT_SO ""
#endif
#ifndef TINY_REID_ONNX
#define TINY_REID_ONNX ""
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

struct RgbaBuf {
    std::vector<uint8_t> px;
    NvBufSurfaceParams params{};
    NvBufSurfaceParams *slot = nullptr;
    uint32_t w = 0, h = 0;
    void alloc(uint32_t W, uint32_t H)
    {
        w = W;
        h = H;
        px.assign((size_t)W * H * 4u, 0);
        params = {};
        params.width = W;
        params.height = H;
        params.pitch = W * 4u;
        params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        params.dataPtr = px.data();
        params.dataSize = (uint32_t)px.size();
        params.planeParams.num_planes = 1;
        params.planeParams.width[0] = W;
        params.planeParams.height[0] = H;
        params.planeParams.pitch[0] = W * 4u;
        params.planeParams.bytesPerPix[0] = 4;
        slot = &params;
    }
    void fill(const NvMOTRect &r, uint8_t R, uint8_t G, uint8_t B)
    {
        int x0 = r.x > 0.f ? (int)r.x : 0;
        int y0 = r.y > 0.f ? (int)r.y : 0;
        int x1 = (int)(r.x + r.width);
        int y1 = (int)(r.y + r.height);
        if (x1 > (int)w)
            x1 = (int)w;
        if (y1 > (int)h)
            y1 = (int)h;
        for (int y = y0; y < y1; y++) {
            for (int x = x0; x < x1; x++) {
                uint8_t *p = &px[((size_t)y * w + (size_t)x) * 4u];
                p[0] = R;
                p[1] = G;
                p[2] = B;
                p[3] = 255;
            }
        }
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
    void attach(RgbaBuf *img)
    {
        f.numBuffers = 1;
        f.bufferList = &img->slot;
        f.srcFrameWidth = img->w;
        f.srcFrameHeight = img->h;
    }
};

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

static void *load_mgx(void)
{
    static const char *cands[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                                  "/opt/rocm/lib/libmigraphx_c.so.3", NULL};
    const char *env = getenv("MIGRAPHX_LIB");
    if (env && env[0]) {
        void *h = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    for (int i = 0; cands[i]; i++) {
        void *h = dlopen(cands[i], RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    return NULL;
}

/* Two same-class boxes; the new red crop sits closer (higher IoU) to the
 * blue track. Appearance (red vs blue) must keep the red id. */
static void appearance_case(NvMOTContextHandle ctx)
{
    const NvMOTRect red0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect blue0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect red1{55.f, 10.f, 50.f, 50.f};

    Batch b;
    b.alloc(1);
    RgbaBuf img;
    img.alloc(320, 80);
    uint64_t red_id = 0, blue_id = 0;
    for (int fn = 1; fn <= 3; fn++) {
        img.alloc(320, 80);
        img.fill(red0, 220, 20, 20);
        img.fill(blue0, 20, 20, 220);
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, red0, 0.9f}, {0, blue0, 0.9f}});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "process gallery");
        red_id = id_of(b.lists[0], &g.dets[0]);
        blue_id = id_of(b.lists[0], &g.dets[1]);
    }
    CHECK(red_id != 0 && blue_id != 0 && red_id != blue_id, "two ids after gallery");

    img.alloc(320, 80);
    img.fill(red1, 220, 20, 20);
    DetFrame h;
    h.set(1, 4, {{0, red1, 0.9f}});
    h.attach(&img);
    NvMOTProcessParams ph{1, &h.f};
    CHECK(NvMOT_Process(ctx, &ph, &b.b) == NvMOTStatus_OK, "process ambiguous");
    uint64_t matched = id_of(b.lists[0], &h.dets[0]);
    CHECK(matched == red_id, "appearance keeps red id despite higher IoU with blue");
    CHECK(matched != blue_id, "must not steal the blue id");
}

int main()
{
    NvMOTQuery q;
    CHECK(NvMOT_Query(0, nullptr, &q) == NvMOTStatus_OK, "query ok");
    CHECK(q.computeConfig == NVMOTCOMP_CPU, "CPU advertised");
    CHECK(q.batchMode == NvMOTBatchMode_Batch, "plugin requires NvMOTBatchMode_Batch");

    NvMOTConfig gpu{};
    gpu.computeConfig = NVMOTCOMP_GPU;
    gpu.maxStreams = 1;
    NvMOTContextHandle gctx = nullptr;
    NvMOTConfigResponse gresp{};
    CHECK(NvMOT_Init(&gpu, &gctx, &gresp) == NvMOTStatus_OK, "gpu init returns OK");
    CHECK(gresp.computeStatus == NvMOTConfigStatus_Unsupported, "GPU compute rejected");
    CHECK(gresp.summaryStatus == NvMOTConfigStatus_Unsupported, "GPU summary rejected");
    NvMOT_DeInit(gctx);

    CHECK(NvMOT_Init(nullptr, &gctx, nullptr) == NvMOTStatus_Error, "null init is Error");

    NvMOTContextHandle ctx = cpu_init();

    /* Two detections across frames keep stable ids (SORT-class, no pixels). */
    Batch b;
    b.alloc(1);
    const NvMOTRect a0{20.f, 10.f, 40.f, 50.f};
    const NvMOTRect b0{200.f, 10.f, 40.f, 50.f};
    DetFrame f1;
    f1.set(1, 1, {{0, a0, 0.9f}, {0, b0, 0.9f}});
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
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "process motion");
        CHECK(id_of(b.lists[0], &g.dets[0]) == idA, "left id stable under motion");
        CHECK(id_of(b.lists[0], &g.dets[1]) == idB, "right id stable under motion");
        CHECK(b.lists[0].list[0].associatedObjectIn != nullptr ||
                  b.lists[0].list[1].associatedObjectIn != nullptr,
              "matched associatedObjectIn");
    }

    /* Caller-owned mask.data survives Process. */
    float mask_store[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    b.lists[0].list[0].mask.data = mask_store;
    b.lists[0].list[0].mask.width = 2;
    b.lists[0].list[0].mask.height = 2;
    DetFrame um;
    um.set(1, 11, {{0, {56.f, 10.f, 40.f, 50.f}, 0.9f}, {0, {227.f, 10.f, 40.f, 50.f}, 0.9f}});
    p.frameList = &um.f;
    NvMOT_Process(ctx, &p, &b.b);
    bool mask_ok = false;
    for (uint32_t i = 0; i < b.lists[0].numFilled; i++)
        if (b.lists[0].list[i].mask.data == mask_store)
            mask_ok = true;
    CHECK(mask_ok, "mask.data not clobbered");

    /* Histogram ReID: red crop closer to blue box still keeps the red id. */
    NvMOT_DeInit(ctx);
    ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "probationAge=1\nminMatchingScore4Iou=0.0\n"
                                  "matchingScoreWeight4Iou=0.45\n"
                                  "matchingScoreWeight4ReidSimilarity=0.32\n"
                                  "minMatchingScore4ReidSimilarity=0.5\n") == NvMOTStatus_OK,
          "reid weights");
    appearance_case(ctx);

    CHECK(NvMOT_RetrieveMiscData(ctx, &p, nullptr) == NvMOTStatus_Error, "misc null -> Error");
    NvMOT_DeInit(ctx);

#ifdef NVMOT_DEEPSORT_SO
    {
        void *h = dlopen(NVMOT_DEEPSORT_SO, RTLD_NOW);
        CHECK(h != nullptr, "dlopen libnvds_nvmot_deepsort.so");
        if (h) {
            CHECK(dlsym(h, "NvMOT_Init") && dlsym(h, "NvMOT_DeInit") && dlsym(h, "NvMOT_Process") &&
                      dlsym(h, "NvMOT_Query") && dlsym(h, "NvMOT_RemoveStreams") &&
                      dlsym(h, "NvMOT_RetrieveMiscData") && dlsym(h, "NvMOT_UpdateParams"),
                  "dlsym all NvMOT_*");
            dlclose(h);
        }
    }
#endif

    /* MGX ReID: SKIP without libmigraphx_c or the tiny ONNX fixture. */
    {
        void *mgx = load_mgx();
        const char *onnx = TINY_REID_ONNX;
        if (!mgx) {
            printf("SKIP MGX ReID without libmigraphx_c\n");
        }
        else if (!onnx || !onnx[0]) {
            dlclose(mgx);
            printf("SKIP MGX ReID (no ReID ONNX; histogram stand-in active)\n");
        }
        else {
            dlclose(mgx);
            char cfg[768];
            snprintf(cfg, sizeof cfg,
                     "probationAge=1\nminMatchingScore4Iou=0.0\n"
                     "matchingScoreWeight4Iou=0.45\n"
                     "matchingScoreWeight4ReidSimilarity=0.32\n"
                     "minMatchingScore4ReidSimilarity=0.5\n"
                     "inferDims=3,32,16\nreidFeatureSize=3\n"
                     "netScaleFactor=1.0\noffsets=0,0,0\n"
                     "onnxFile=%s\n",
                     onnx);
            NvMOTContextHandle mx = cpu_init();
            CHECK(NvMOT_UpdateParams(mx, cfg) == NvMOTStatus_OK, "mgx config");
            appearance_case(mx);
            NvMOT_DeInit(mx);
            printf("MGX ReID path exercised with %s\n", onnx);
        }
    }

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_deepsort: all checks passed\n");
    return 0;
}
