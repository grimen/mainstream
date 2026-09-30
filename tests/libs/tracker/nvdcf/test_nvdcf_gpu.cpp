// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// HIP extra for NvDCF (#195). CTest SKIP_REGULAR_EXPRESSION is ^SKIP.
// Appearance fixture: IoU prefers the wrong box; DCF/color must keep the id.
#include "nvdstracker.h"
#include "dcf_hip.h"

#include <hip/hip_runtime.h>

#include <cstdio>
#include <cstring>
#include <string>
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

static uint64_t id_of(const NvMOTTrackedObjList &L, const NvMOTObjToTrack *det)
{
    for (uint32_t i = 0; i < L.numFilled; i++)
        if (L.list[i].associatedObjectIn == det)
            return L.list[i].trackingId;
    return 0;
}

int main()
{
    if (!nvdcf_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }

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

    const NvMOTRect red0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect blue0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect red1{55.f, 10.f, 50.f, 50.f};

    Batch b;
    b.alloc(1);
    RgbaBuf img;
    uint64_t red_id = 0, blue_id = 0;
    unsigned long long hits0 = nvdcf_hip_hits();
    for (int fn = 1; fn <= 3; fn++) {
        img.alloc(320, 80);
        img.fill(red0, 220, 20, 20);
        img.fill(blue0, 20, 20, 220);
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, red0, 0.9f}, {0, blue0, 0.9f}});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "hip gallery");
        red_id = id_of(b.lists[0], &g.dets[0]);
        blue_id = id_of(b.lists[0], &g.dets[1]);
    }
    CHECK(red_id != 0 && blue_id != 0 && red_id != blue_id, "two hip ids");

    img.alloc(320, 80);
    img.fill(red1, 220, 20, 20);
    DetFrame h;
    h.set(1, 4, {{0, red1, 0.9f}});
    h.attach(&img);
    NvMOTProcessParams ph{1, &h.f};
    CHECK(NvMOT_Process(ctx, &ph, &b.b) == NvMOTStatus_OK, "hip ambiguous");
    uint64_t matched = id_of(b.lists[0], &h.dets[0]);
    CHECK(matched == red_id, "HIP appearance keeps red id");
    CHECK(matched != blue_id, "HIP must not steal the blue id");
    CHECK(nvdcf_hip_hits() > hits0, "HIP correlation path ran");

    NvMOT_DeInit(ctx);

    /* Same center/ring fixture as the CPU test. Pixels live in CUDA_DEVICE
     * memory (cudaPtr); the host map is only so the CPU color score can run. */
    struct DevPixels {
        void *ptr = nullptr;
        size_t cap = 0;
        ~DevPixels()
        {
            if (ptr)
                (void)hipFree(ptr);
        }
        bool upload(RgbaBuf &img)
        {
            if (cap < img.px.size()) {
                if (ptr)
                    (void)hipFree(ptr);
                ptr = nullptr;
                cap = 0;
                if (hipMalloc(&ptr, img.px.size()) != hipSuccess)
                    return false;
                cap = img.px.size();
            }
            if (hipMemcpy(ptr, img.px.data(), img.px.size(), hipMemcpyHostToDevice) != hipSuccess)
                return false;
            img.params.dataPtr = ptr;
            img.params.mappedAddr.cudaPtr = ptr;
            img.params.mappedAddr.addr[0] = img.px.data();
            return img.params.mappedAddr.cudaPtr != nullptr;
        }
    };
    DevPixels dev;
    const NvMOTRect box{16.f, 16.f, 32.f, 32.f};
    const NvMOTRect center{24.f, 24.f, 16.f, 16.f};
    const NvMOTRect probe{0.f, 0.f, 16.f, 16.f};
    auto gpu_keeps = [&](const char *level_line, uint8_t R, uint8_t G, uint8_t B) {
        NvMOTConfig cfg{};
        cfg.computeConfig = NVMOTCOMP_GPU;
        cfg.maxStreams = 2;
        NvMOTContextHandle gctx = nullptr;
        NvMOTConfigResponse resp{};
        CHECK(NvMOT_Init(&cfg, &gctx, &resp) == NvMOTStatus_OK, "gpu feature init");
        std::string s = "useColorNames=1\nuseHog=0\n"
                        "matchingScoreWeight4Iou=0\n"
                        "matchingScoreWeight4Visual=1\n"
                        "matchingScoreWeight4Dcf=0\n"
                        "matchingScoreWeight4Hog=0\n"
                        "minMatchingScore4Iou=1\n"
                        "minMatchingScore4Visual=0.8\n"
                        "minMatchingScore4Overall=0\n"
                        "probationAge=1\n";
        if (level_line)
            s += level_line;
        CHECK(gctx && NvMOT_UpdateParams(gctx, s) == NvMOTStatus_OK, "gpu feature cfg");
        if (!gctx)
            return false;
        Batch gb;
        gb.alloc(1);
        RgbaBuf img;
        img.alloc(64, 64);
        img.fill({0.f, 0.f, 64.f, 64.f}, 0, 255, 0);
        img.fill(box, 0, 0, 255);
        img.fill(center, 255, 0, 0);
        CHECK(dev.upload(img), "upload learn CUDA_DEVICE");
        DetFrame learn;
        learn.set(7, 1, {{0, box, 0.95f}});
        learn.attach(&img);
        NvMOTProcessParams p1{1, &learn.f};
        CHECK(NvMOT_Process(gctx, &p1, &gb.b) == NvMOTStatus_OK, "gpu learn");
        uint64_t id = id_of(gb.lists[0], &learn.dets[0]);
        RgbaBuf probe_img;
        probe_img.alloc(64, 64);
        probe_img.fill({0.f, 0.f, 64.f, 64.f}, R, G, B);
        CHECK(dev.upload(probe_img), "upload probe CUDA_DEVICE");
        DetFrame pr;
        pr.set(7, 2, {{0, probe, 0.95f}});
        pr.attach(&probe_img);
        NvMOTProcessParams p2{1, &pr.f};
        CHECK(NvMOT_Process(gctx, &p2, &gb.b) == NvMOTStatus_OK, "gpu probe");
        uint64_t id2 = id_of(gb.lists[0], &pr.dets[0]);
        NvMOT_DeInit(gctx);
        return id != 0 && id2 == id;
    };
    unsigned long long hits_before = nvdcf_hip_hits();
    bool l1_red = gpu_keeps("featureImgSizeLevel=1\n", 255, 0, 0);
    bool l1_blue = gpu_keeps("featureImgSizeLevel=1\n", 0, 0, 255);
    bool l1_green = gpu_keeps("featureImgSizeLevel=1\n", 0, 255, 0);
    bool l5_red = gpu_keeps("featureImgSizeLevel=5\n", 255, 0, 0);
    bool l5_blue = gpu_keeps("featureImgSizeLevel=5\n", 0, 0, 255);
    bool l5_green = gpu_keeps("featureImgSizeLevel=5\n", 0, 255, 0);
    bool l3_red = gpu_keeps("featureImgSizeLevel=3\n", 255, 0, 0);
    bool l3_blue = gpu_keeps("featureImgSizeLevel=3\n", 0, 0, 255);
    bool l3_green = gpu_keeps("featureImgSizeLevel=3\n", 0, 255, 0);
    bool def_red = gpu_keeps(nullptr, 255, 0, 0);
    bool def_blue = gpu_keeps(nullptr, 0, 0, 255);
    bool def_green = gpu_keeps(nullptr, 0, 255, 0);
    CHECK(l1_red && !l1_blue && !l1_green, "GPU level 1 follows the center");
    CHECK(l5_green && !l5_red && !l5_blue, "GPU level 5 follows the outer ring");
    CHECK(l1_red != l5_red || l1_green != l5_green, "GPU level 1 and 5 color scores differ");
    CHECK(l3_blue && !l3_red && !l3_green, "GPU level 3 follows the full box");
    CHECK(l3_red == def_red && l3_blue == def_blue && l3_green == def_green,
          "GPU level 3 matches pre-change full-box extraction");
    CHECK(nvdcf_hip_hits() > hits_before, "HIP crop ran on the CUDA_DEVICE surface");

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_nvdcf_gpu: HIP path passed (hits=%llu)\n", (unsigned long long)nvdcf_hip_hits());
    return 0;
}
