// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// NvDeepSORT contract tests — derived from includes/nvdstracker.h,
// public gst-nvtracker DeepSORT config keys, and the DeepSORT paper's
// appearance+IOU assignment (arXiv:1703.07402). Not mirrored from the impl.
//
// Required: two detections keep a stable id across frames (SORT-class).
// Optional: appearance breaks an IOU-preferred wrong match (histogram, or
// MIGraphX when libmigraphx_c + ONNX exist; else SKIP that path).
#include "nvdstracker.h"
#include "reid_migraphx.h"
#include "provider.h"
#include "reid_crop.h"

#include <dlfcn.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <tuple>
#include <vector>

/* The MIGraphX provider is the model boundary: provider_create is wrapped
 * (linker --wrap) so the test can make it refuse once. */
static bool g_refuse_provider = false;
static int g_run_fault = 0; /* 1=err, 2=nonpos dim, 3=null ptr, 4=zero vec */
static int64_t g_fake_shape[2] = {1, 0};
static float g_fake_zeros[8] = {0.f};
static ProviderTensor g_fake_out{};
extern "C" ProviderStatus __real_provider_create(const ProviderConfig *cfg, ProviderKind kind,
                                                 ProviderCtx **out);
extern "C" ProviderStatus __wrap_provider_create(const ProviderConfig *cfg, ProviderKind kind,
                                                 ProviderCtx **out)
{
    if (g_refuse_provider) {
        g_refuse_provider = false;
        return NV_PROV_ERR_DEVICE;
    }
    return __real_provider_create(cfg, kind, out);
}
extern "C" ProviderStatus __real_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                              const ProviderTensor *in, int32_t n_in,
                                              ProviderTensor **outs, int32_t *n_out);
extern "C" ProviderStatus __wrap_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                              const ProviderTensor *in, int32_t n_in,
                                              ProviderTensor **outs, int32_t *n_out)
{
    int mode = g_run_fault;
    if (mode != 0) {
        g_run_fault = 0;
        if (mode == 1)
            return NV_PROV_ERR_DEVICE;
        memset(&g_fake_out, 0, sizeof g_fake_out);
        if (mode == 2) {
            g_fake_shape[0] = 1;
            g_fake_shape[1] = 0;
            g_fake_out.shape = g_fake_shape;
            g_fake_out.shape_len = 2;
            g_fake_out.ptr = g_fake_zeros;
        }
        else if (mode == 3) {
            g_fake_shape[0] = 1;
            g_fake_shape[1] = 3;
            g_fake_out.shape = g_fake_shape;
            g_fake_out.shape_len = 2;
            g_fake_out.ptr = nullptr;
        }
        else if (mode == 4) {
            g_fake_shape[0] = 1;
            g_fake_shape[1] = 3;
            g_fake_out.shape = g_fake_shape;
            g_fake_out.shape_len = 2;
            g_fake_out.ptr = g_fake_zeros;
        }
        *outs = &g_fake_out;
        *n_out = 1;
        return NV_PROV_OK;
    }
    return __real_provider_run(ctx, prog, in, n_in, outs, n_out);
}
extern "C" void __real_provider_outputs_release(ProviderCtx *ctx, ProviderTensor *outs);
extern "C" void __wrap_provider_outputs_release(ProviderCtx *ctx, ProviderTensor *outs)
{
    if (outs == &g_fake_out)
        return;
    __real_provider_outputs_release(ctx, outs);
}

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

static uint64_t observe_one(NvMOTContextHandle ctx, Batch &b, NvMOTStreamId stream,
                            NvMOTFrameNum number, NvMOTRect box, uint8_t red, uint8_t blue)
{
    RgbaBuf image;
    image.alloc(320, 80);
    image.fill(box, red, 20, blue);
    DetFrame frame;
    frame.set(stream, number, {{0, box, 0.9f}});
    frame.attach(&image);
    NvMOTProcessParams params{1, &frame.f};
    CHECK(NvMOT_Process(ctx, &params, &b.b) == NvMOTStatus_OK, "identity frame processed");
    return id_of(b.lists[0], &frame.dets[0]);
}

/* The documented score weights choose between the spatially closer blue
 * identity and the appearance-matching red identity. Fresh contexts make
 * each choice independent of an earlier assignment. */
static void weight_choice_case()
{
    const NvMOTRect red0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect blue0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect red1{55.f, 10.f, 50.f, 50.f};
    for (int appearance = 0; appearance <= 1; appearance++) {
        NvMOTContextHandle ctx = cpu_init();
        CHECK(NvMOT_UpdateParams(
                  ctx, appearance
                           ? "minMatchingScore4Iou=0\nminMatchingScore4Overall=0\n"
                             "matchingScoreWeight4Iou=0\nmatchingScoreWeight4ReidSimilarity=1\n"
                           : "minMatchingScore4Iou=0\nminMatchingScore4Overall=0\n"
                             "matchingScoreWeight4Iou=1\nmatchingScoreWeight4ReidSimilarity=0\n") ==
                  NvMOTStatus_OK,
              "weight choice config");
        Batch b;
        b.alloc(1);
        RgbaBuf image;
        image.alloc(320, 80);
        image.fill(red0, 220, 20, 20);
        image.fill(blue0, 20, 20, 220);
        DetFrame seed;
        seed.set(1, 1, {{0, red0, 0.9f}, {0, blue0, 0.9f}});
        seed.attach(&image);
        NvMOTProcessParams params{1, &seed.f};
        CHECK(NvMOT_Process(ctx, &params, &b.b) == NvMOTStatus_OK, "weight choice seed");
        uint64_t red_id = id_of(b.lists[0], &seed.dets[0]);
        uint64_t blue_id = id_of(b.lists[0], &seed.dets[1]);
        image.alloc(320, 80);
        image.fill(red1, 220, 20, 20);
        DetFrame next;
        next.set(1, 2, {{0, red1, 0.9f}});
        next.attach(&image);
        params.frameList = &next.f;
        CHECK(NvMOT_Process(ctx, &params, &b.b) == NvMOTStatus_OK, "weight choice frame");
        uint64_t selected = id_of(b.lists[0], &next.dets[0]);
        CHECK(red_id && blue_id && red_id != blue_id, "weight choice seed identities");
        CHECK(selected == (appearance ? red_id : blue_id),
              "score weights alter the selected identity");
        NvMOT_DeInit(ctx);
    }
}

/* Red gallery versus a half-red, half-blue crop gives an intermediate
 * cosine score; the public similarity threshold must change acceptance. */
static void threshold_choice_case()
{
    const NvMOTRect seed_box{10.f, 10.f, 40.f, 40.f};
    const NvMOTRect next_box{180.f, 10.f, 40.f, 40.f};
    for (int strict = 0; strict <= 1; strict++) {
        NvMOTContextHandle ctx = cpu_init();
        CHECK(NvMOT_UpdateParams(
                  ctx, strict ? "minMatchingScore4Iou=0.3\nminMatchingScore4ReidSimilarity=0.8\n"
                                "minMatchingScore4Overall=0.4\nmatchingScoreWeight4Iou=0\n"
                                "matchingScoreWeight4ReidSimilarity=1\n"
                              : "minMatchingScore4Iou=0.3\nminMatchingScore4ReidSimilarity=0.5\n"
                                "minMatchingScore4Overall=0.4\nmatchingScoreWeight4Iou=0\n"
                                "matchingScoreWeight4ReidSimilarity=1\n") == NvMOTStatus_OK,
              "threshold choice config");
        Batch b;
        b.alloc(1);
        uint64_t old_id = observe_one(ctx, b, 1, 1, seed_box, 220, 20);
        RgbaBuf image;
        image.alloc(320, 80);
        image.fill(next_box, 220, 20, 20);
        NvMOTRect blue_half{next_box.x + 20.f, next_box.y, 20.f, 40.f};
        image.fill(blue_half, 20, 20, 220);
        DetFrame next;
        next.set(1, 2, {{0, next_box, 0.9f}});
        next.attach(&image);
        NvMOTProcessParams params{1, &next.f};
        CHECK(NvMOT_Process(ctx, &params, &b.b) == NvMOTStatus_OK, "threshold choice frame");
        uint64_t selected = id_of(b.lists[0], &next.dets[0]);
        CHECK(old_id && selected, "threshold choice identities exist");
        CHECK((selected == old_id) == !strict,
              "ReID similarity threshold alters identity continuation");
        NvMOT_DeInit(ctx);
    }
}

/* Replacing a red observation with blue at the same box leaves the first
 * descriptor useful only while the configured two-entry history retains it. */
static void history_cap_case()
{
    const NvMOTRect first_box{10.f, 10.f, 40.f, 40.f};
    const NvMOTRect distant_box{180.f, 10.f, 40.f, 40.f};
    for (int history = 1; history <= 2; history++) {
        NvMOTContextHandle ctx = cpu_init();
        char config[256];
        snprintf(config, sizeof config,
                 "reidHistorySize=%d\nminMatchingScore4Iou=0.3\n"
                 "minMatchingScore4ReidSimilarity=0.5\nminMatchingScore4Overall=0.4\n"
                 "matchingScoreWeight4Iou=0.5\nmatchingScoreWeight4ReidSimilarity=0.5\n",
                 history);
        CHECK(NvMOT_UpdateParams(ctx, config) == NvMOTStatus_OK, "history cap config");
        Batch b;
        b.alloc(1);
        uint64_t original = observe_one(ctx, b, 1, 1, first_box, 220, 20);
        uint64_t blue = observe_one(ctx, b, 1, 2, first_box, 20, 220);
        uint64_t red_again = observe_one(ctx, b, 1, 3, distant_box, 220, 20);
        CHECK(original && blue == original && red_again, "history cap setup");
        CHECK((red_again == original) == (history == 2),
              "history cap controls whether older red appearance remains matchable");
        NvMOT_DeInit(ctx);
    }
}

static void max_streams_case()
{
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    cfg.maxStreams = 1;
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse response{};
    CHECK(NvMOT_Init(&cfg, &ctx, &response) == NvMOTStatus_OK && ctx,
          "one-stream context initializes");
    if (!ctx)
        return;
    Batch b;
    b.alloc(1);
    NvMOTRect box{20.f, 10.f, 40.f, 40.f};
    DetFrame first, second;
    first.set(1, 1, {{0, box, 0.9f}});
    second.set(2, 1, {{0, box, 0.9f}});
    NvMOTProcessParams params{1, &first.f};
    CHECK(NvMOT_Process(ctx, &params, &b.b) == NvMOTStatus_OK, "first stream admitted");
    params.frameList = &second.f;
    CHECK(NvMOT_Process(ctx, &params, &b.b) == NvMOTStatus_Error,
          "configured stream bound rejects second stream");
    CHECK(NvMOT_RemoveStreams(ctx, 1) == NvMOTStatus_OK, "first stream removed");
    CHECK(NvMOT_Process(ctx, &params, &b.b) == NvMOTStatus_OK,
          "released stream capacity admits second stream");
    NvMOT_DeInit(ctx);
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

/* Public NvMOT contract: an unreadable crop uses box association even when
 * another detection in the same batch has a valid appearance descriptor. */
static void missing_crop_case()
{
    NvMOTContextHandle ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "minMatchingScore4Iou=0.3\n"
                                  "matchingScoreWeight4Iou=0.45\n"
                                  "matchingScoreWeight4ReidSimilarity=0.32\n"
                                  "minMatchingScore4Overall=0.7\n") == NvMOTStatus_OK,
          "fallback config");
    Batch b;
    b.alloc(1);
    RgbaBuf img;
    img.alloc(320, 80);
    NvMOTRect a{10.f, 10.f, 40.f, 40.f}, z{180.f, 10.f, 40.f, 40.f};
    img.fill(a, 220, 20, 20);
    img.fill(z, 20, 20, 220);
    DetFrame first;
    first.set(1, 1, {{0, a, 0.9f}, {0, z, 0.9f}});
    first.attach(&img);
    NvMOTProcessParams p{1, &first.f};
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "fallback seed");
    uint64_t a_id = id_of(b.lists[0], &first.dets[0]);
    uint64_t z_id = id_of(b.lists[0], &first.dets[1]);
    img.alloc(320, 80);
    img.fill(z, 20, 20, 220);
    DetFrame second;
    second.set(1, 2, {{0, a, 0.9f}, {0, z, 0.9f}});
    second.attach(&img);
    second.dets[0].bbox = {10.f, 10.f, 0.f, 40.f};
    /* Restore the valid geometry but remove the readable surface for this
     * frame in a separate pass below; zero-size must not crash. */
    p.frameList = &second.f;
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "zero size crop");
    NvMOT_DeInit(ctx);

    ctx = cpu_init();
    first.set(1, 1, {{0, a, 0.9f}, {0, z, 0.9f}});
    first.attach(&img);
    p.frameList = &first.f;
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "missing surface seed");
    a_id = id_of(b.lists[0], &first.dets[0]);
    z_id = id_of(b.lists[0], &first.dets[1]);
    second.set(1, 2, {{0, a, 0.9f}, {0, z, 0.9f}});
    p.frameList = &second.f; /* no surface: both use geometry */
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "missing surface frame");
    CHECK(id_of(b.lists[0], &second.dets[0]) == a_id && a_id != 0,
          "missing surface keeps first identity");
    CHECK(id_of(b.lists[0], &second.dets[1]) == z_id && z_id != 0,
          "missing surface keeps second identity");
    NvMOT_DeInit(ctx);

    /* One crop is outside the surface; the other still supplies a gallery
     * descriptor. The first must use geometry instead of a zero ReID score. */
    ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "minMatchingScore4Iou=0.3\n"
                                  "matchingScoreWeight4Iou=0.45\n"
                                  "matchingScoreWeight4ReidSimilarity=0.32\n"
                                  "minMatchingScore4Overall=0.7\n") == NvMOTStatus_OK,
          "mixed fallback config");
    NvMOTRect outside{400.f, 10.f, 40.f, 40.f};
    first.set(1, 1, {{0, outside, 0.9f}, {0, z, 0.9f}});
    first.attach(&img);
    p.frameList = &first.f;
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "mixed fallback seed");
    uint64_t outside_id = id_of(b.lists[0], &first.dets[0]);
    second.set(1, 2, {{0, outside, 0.9f}, {0, z, 0.9f}});
    second.attach(&img);
    p.frameList = &second.f;
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "mixed fallback frame");
    CHECK(outside_id != 0 && id_of(b.lists[0], &second.dets[0]) == outside_id,
          "unreadable crop uses geometry while another crop is readable");
    NvMOT_DeInit(ctx);
}

static void isolation_and_config_case()
{
    NvMOTContextHandle ctx = cpu_init();
    Batch b;
    b.alloc(2);
    NvMOTRect box{20.f, 10.f, 40.f, 40.f};
    DetFrame f1, f2;
    f1.set(1, 1, {{0, box, 0.9f}});
    f2.set(2, 1, {{1, box, 0.9f}});
    NvMOTFrame frames[2] = {f1.f, f2.f};
    NvMOTProcessParams p{2, frames};
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "two stream batch");
    uint64_t id1 = id_of(b.lists[0], &f1.dets[0]);
    uint64_t id2 = id_of(b.lists[1], &f2.dets[0]);
    CHECK(id1 != 0 && id2 != 0, "both streams have identities");
    CHECK(NvMOT_RemoveStreams(ctx, 1) == NvMOTStatus_OK, "remove selected stream");
    f1.set(1, 2, {{0, box, 0.9f}});
    f2.set(2, 2, {{1, box, 0.9f}});
    frames[0] = f1.f;
    frames[1] = f2.f;
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "process after removal");
    CHECK(id_of(b.lists[1], &f2.dets[0]) == id2, "other stream survives removal");
    CHECK(b.lists[0].list[0].age == 1, "selected stream starts fresh");
    CHECK(NvMOT_UpdateParams(ctx, "reidHistorySize=-1\n") == NvMOTStatus_Error,
          "negative history rejected");
    CHECK(NvMOT_UpdateParams(ctx, "matchingScoreWeight4Iou=nan\n") == NvMOTStatus_Error,
          "nonfinite weight rejected");
    CHECK(NvMOT_UpdateParams(ctx, "minMatchingScore4Iou=1.5\n") == NvMOTStatus_Error,
          "out of range threshold rejected");
    CHECK(NvMOT_UpdateParams(ctx, "maxTargetsPerStream=oops\n") == NvMOTStatus_Error,
          "malformed known numeric config rejected");
    CHECK(NvMOT_UpdateParams(ctx, "maxTargetsPerStream=2\nreidHistorySize=1\n") == NvMOTStatus_OK,
          "finite bounds accepted");
    CHECK(NvMOT_UpdateParams(ctx, "onnxFile=/no/such/reid-model.onnx\n") == NvMOTStatus_Error,
          "missing ONNX reported explicitly");
    NvMOT_DeInit(ctx);

    ctx = cpu_init();
    Batch one;
    one.alloc(1);
    DetFrame human, vehicle;
    human.set(3, 1, {{0, box, 0.9f}});
    NvMOTProcessParams single{1, &human.f};
    CHECK(NvMOT_Process(ctx, &single, &one.b) == NvMOTStatus_OK, "class seed");
    uint64_t human_id = id_of(one.lists[0], &human.dets[0]);
    vehicle.set(3, 2, {{1, box, 0.9f}});
    single.frameList = &vehicle.f;
    CHECK(NvMOT_Process(ctx, &single, &one.b) == NvMOTStatus_OK, "different class frame");
    uint64_t vehicle_id = id_of(one.lists[0], &vehicle.dets[0]);
    CHECK(vehicle_id != 0 && vehicle_id != human_id,
          "same box in another class gets a separate identity");
    NvMOT_DeInit(ctx);
}

/* NvDeepSORT ll-config-file: YAML keys and list values load at Init; a
 * missing or malformed file fails Init with an Invalid custom-config status. */
static void config_file_case()
{
    char path[] = "/tmp/deepsort_cfg_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp");
    const char *text = "%YAML:1.0\n"
                       "BaseConfig:\n"
                       "  minDetectorConfidence: 0.5\n"
                       "TargetManagement:\n"
                       "  maxTargetsPerStream: 150\n"
                       "  minIouDiff4NewTarget: 0.5\n"
                       "  probationAge: 1\n"
                       "  maxShadowTrackingAge: 1\n"
                       "DataAssociator:\n"
                       "  minMatchingScore4Overall: 0.0\n"
                       "  minMatchingScore4Iou: 0.3\n"
                       "  matchingScoreWeight4SizeSimilarity: 0.1\n"
                       "  thresholdMahalanobis: 9.4877\n"
                       "ReID:\n"
                       "  reidFeatureSize: 8\n"
                       "  reidHistorySize: 50\n"
                       "  inferDims: [3, 256, 128]\n"
                       "  netScaleFactor: 1.0\n"
                       "  offsets: [0.0, 0.0, 0.0]\n";
    CHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text), "write config");
    close(fd);
    NvMOTContextHandle ctx = cpu_init(path);
    unlink(path);
    if (ctx) {
        Batch b;
        b.alloc(1);
        const NvMOTRect box{20.f, 10.f, 40.f, 40.f};
        DetFrame g;
        g.set(1, 1, {{0, box, 0.3f}});
        NvMOTProcessParams p{1, &g.f};
        NvMOT_Process(ctx, &p, &b.b);
        CHECK(b.lists[0].numFilled == 0, "minDetectorConfidence 0.5 drops a 0.3 detection");
        g.set(1, 2, {{0, box, 0.9f}});
        NvMOT_Process(ctx, &p, &b.b);
        CHECK(b.lists[0].numFilled == 1, "confident detection tracked");
        int reported = 0;
        for (int fn = 3; fn <= 5; fn++) {
            g.set(1, (NvMOTFrameNum)fn, {});
            NvMOT_Process(ctx, &p, &b.b);
            reported += (int)b.lists[0].numFilled;
        }
        CHECK(reported == 1, "maxShadowTrackingAge 1: one shadow frame, then terminated");
        g.set(1, 6, {{0, box, 0.9f}});
        g.f.reset = true;
        NvMOT_Process(ctx, &p, &b.b);
        CHECK(b.lists[0].numFilled == 0, "reset empties the output");
        NvMOT_DeInit(ctx);
    }

    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_CPU;
    cfg.customConfigFilePath = const_cast<char *>("/nonexistent/deepsort.yml");
    cfg.customConfigFilePathSize = (uint16_t)(strlen(cfg.customConfigFilePath) + 1);
    NvMOTConfigResponse resp{};
    ctx = reinterpret_cast<NvMOTContextHandle>(&cfg);
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_Error, "missing config fails Init");
    CHECK(ctx == nullptr, "failed Init returns no context");
    CHECK(resp.customConfigStatus == NvMOTConfigStatus_Invalid &&
              resp.summaryStatus == NvMOTConfigStatus_Invalid,
          "missing config is Invalid");
}

/* Value validation for ReID / association keys. */
static void config_values_case()
{
    NvMOTContextHandle ctx = cpu_init();
    const char *bad[] = {"probationAge=0\n",
                         "matchingScoreWeight4ReidSimilarity=101\n",
                         "netScaleFactor=-1\n",
                         "inferDims: [5, 256, 128]\n",
                         "inferDims=3,0,128\n",
                         "offsets: [nan, 0, 0]\n",
                         "onnxFile: \"/no/such/reid.onnx\"\n",
                         "onnx_file: '/no/such/reid.onnx'\n"};
    for (const char *text : bad)
        CHECK(NvMOT_UpdateParams(ctx, text) == NvMOTStatus_Error, text);
    const char *good[] = {"inferDims: [3, 128, 64]\n", "inferDims=3 , 64 , 32\n",
                          "offsets=1.0,2.0,3.0\n",     "offsets: \"[0.5 , 0.5 , 0.5]\"\n",
                          "netScaleFactor: 0.5\n",     "reidFeatureSize: 16\n",
                          "# comment only\n\n   \n",   "unknownKey: 1\n"};
    for (const char *text : good)
        CHECK(NvMOT_UpdateParams(ctx, text) == NvMOTStatus_OK, text);
    NvMOT_DeInit(ctx);
}

/* Lowering limits at run time applies to live targets: at most
 * maxTargetsPerStream remain, and ReID history is trimmed to reidHistorySize. */
static void runtime_limits_case()
{
    NvMOTContextHandle ctx = cpu_init();
    Batch b;
    b.alloc(1);
    RgbaBuf img;
    img.alloc(320, 80);
    const NvMOTRect r0{10.f, 10.f, 40.f, 40.f}, r1{110.f, 10.f, 40.f, 40.f},
        r2{210.f, 10.f, 40.f, 40.f};
    img.fill(r0, 220, 20, 20);
    img.fill(r1, 20, 220, 20);
    img.fill(r2, 20, 20, 220);
    for (int fn = 1; fn <= 3; fn++) {
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, r0, 0.9f}, {0, r1, 0.9f}, {0, r2, 0.9f}});
        g.attach(&img);
        NvMOTProcessParams p{1, &g.f};
        NvMOT_Process(ctx, &p, &b.b);
    }
    CHECK(b.lists[0].numFilled == 3, "three targets");
    CHECK(NvMOT_UpdateParams(ctx, "maxTargetsPerStream=1\nreidHistorySize=1\n") == NvMOTStatus_OK,
          "lower limits");
    DetFrame none;
    none.set(1, 4, {});
    NvMOTProcessParams p{1, &none.f};
    NvMOT_Process(ctx, &p, &b.b);
    CHECK(b.lists[0].numFilled == 1, "lowered maxTargetsPerStream keeps one target");

    /* reidHistorySize 0 keeps no appearance: association is by geometry. */
    CHECK(NvMOT_UpdateParams(ctx, "reidHistorySize=0\nmaxTargetsPerStream=150\n") == NvMOTStatus_OK,
          "history 0");
    DetFrame g;
    g.set(1, 5, {{0, r2, 0.9f}});
    g.attach(&img);
    p.frameList = &g.f;
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK && b.lists[0].numFilled >= 1,
          "tracks without ReID history");
    NvMOT_DeInit(ctx);
}

/* thresholdMahalanobis gates candidate pairs by (normalized) center distance;
 * a new detection overlapping a same-class target by more than
 * minIouDiff4NewTarget does not start a target; class gates ReID pairs. */
static void gating_case()
{
    for (int strict = 0; strict < 2; strict++) {
        NvMOTContextHandle ctx = cpu_init();
        NvMOT_UpdateParams(ctx, strict ? "thresholdMahalanobis=0.1\nminIouDiff4NewTarget=1\n"
                                       : "thresholdMahalanobis=1.0\nminIouDiff4NewTarget=1\n");
        Batch b;
        b.alloc(1);
        uint64_t a = observe_one(ctx, b, 1, 1, {20.f, 10.f, 40.f, 40.f}, 220, 20);
        observe_one(ctx, b, 1, 2, {20.f, 10.f, 40.f, 40.f}, 220, 20);
        uint64_t moved = observe_one(ctx, b, 1, 3, {40.f, 10.f, 40.f, 40.f}, 220, 20);
        CHECK(a != 0 && (moved == a) == (strict == 0),
              "center distance beyond thresholdMahalanobis rejects the pair");
        NvMOT_DeInit(ctx);
    }

    NvMOTContextHandle ctx = cpu_init();
    Batch b;
    b.alloc(1);
    RgbaBuf img;
    img.alloc(320, 80);
    const NvMOTRect r{20.f, 10.f, 40.f, 40.f};
    img.fill(r, 220, 20, 20);
    DetFrame g;
    g.set(1, 1, {{0, r, 0.9f}});
    g.attach(&img);
    NvMOTProcessParams p{1, &g.f};
    NvMOT_Process(ctx, &p, &b.b);
    uint64_t id = id_of(b.lists[0], &g.dets[0]);
    g.set(1, 2, {{0, r, 0.9f}, {0, {22.f, 10.f, 40.f, 40.f}, 0.9f}, {1, r, 0.9f}});
    g.attach(&img);
    NvMOT_Process(ctx, &p, &b.b);
    CHECK(id_of(b.lists[0], &g.dets[0]) == id, "target keeps its id");
    CHECK(id_of(b.lists[0], &g.dets[1]) == 0, "same-class overlap starts no target");
    uint64_t other = id_of(b.lists[0], &g.dets[2]);
    CHECK(other != 0 && other != id, "other class on the same spot is its own target");
    NvMOT_DeInit(ctx);
}

static void api_edges_case()
{
    NvMOTContextHandle ctx = cpu_init();
    Batch b;
    b.alloc(1);
    DetFrame g;
    g.set(1, 1, {});
    NvMOTFrame two[2] = {g.f, g.f};
    NvMOTProcessParams p{2, two};
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_Error, "more frames than output lists");
    NvMOTProcessParams nolist{1, nullptr};
    CHECK(NvMOT_Process(ctx, &nolist, &b.b) == NvMOTStatus_Error, "frames without a list");
    NvMOTTrackerMiscData misc;
    CHECK(NvMOT_RetrieveMiscData(ctx, &p, &misc) == NvMOTStatus_OK, "misc ok");
    CHECK(NvMOT_Query(0, nullptr, nullptr) == NvMOTStatus_Error, "query null");
    CHECK(NvMOT_RemoveStreams(nullptr, 1) == NvMOTStatus_Error, "remove null ctx");
    CHECK(NvMOT_UpdateParams(nullptr, "") == NvMOTStatus_Error, "update null ctx");
    NvMOT_DeInit(ctx);
    NvMOT_DeInit(nullptr);
}

/* reid_crop.h: every documented host layout yields the same colour for a
 * solid crop; NV12 converts through BT.601; layouts whose declared extent
 * exceeds the buffer give no sample. */
static void crop_layouts_case()
{
    const int W = 8, H = 4;
    NvBufSurfaceParams p{};
    p.width = W;
    p.height = H;
    NvBufSurfaceParams *slot = &p;
    NvMOTFrame f{};
    f.numBuffers = 1;
    f.bufferList = &slot;
    float r = 0, g = 0, b = 0;
    struct Fmt {
        NvBufSurfaceColorFormat fmt;
        unsigned ch;
        uint8_t px[4];
    } fmts[] = {{NVBUF_COLOR_FORMAT_RGBA, 4, {200, 50, 10, 255}},
                {NVBUF_COLOR_FORMAT_BGRx, 4, {10, 50, 200, 0}},
                {NVBUF_COLOR_FORMAT_RGB, 3, {200, 50, 10, 0}},
                {NVBUF_COLOR_FORMAT_BGR, 3, {10, 50, 200, 0}}};
    for (const Fmt &fm : fmts) {
        std::vector<uint8_t> buf((size_t)W * H * fm.ch);
        for (size_t i = 0; i < buf.size(); i++)
            buf[i] = fm.px[i % fm.ch];
        p.colorFormat = fm.fmt;
        p.pitch = 0;
        p.planeParams = {};
        p.dataPtr = buf.data();
        p.dataSize = (uint32_t)buf.size();
        p.mappedAddr = {};
        CHECK(reid_sample_rgb(&p, 3, 2, &r, &g, &b) && r == 200 && g == 50 && b == 10,
              "packed layout gives RGB");
        float out[3 * 2 * 2];
        float off[3] = {100.f, 0.f, 0.f};
        CHECK(reid_chw_extract(&f, {0.f, 0.f, 8.f, 4.f}, 3, 2, 2, 0.5f, off, out) &&
                  out[0] == 50.f && out[4] == 25.f,
              "CHW crop scales and offsets channels");
        float hist[REID_HIST_DIM];
        CHECK(reid_hist_extract(&f, {0.f, 0.f, 8.f, 4.f}, hist), "histogram from packed crop");
        p.dataSize -= 1;
        CHECK(!reid_sample_rgb(&p, 0, 0, &r, &g, &b), "short buffer gives no sample");
        /* The same bytes reached through a mapped plane. */
        p.dataPtr = nullptr;
        p.dataSize = 0;
        p.mappedAddr.addr[0] = buf.data();
        p.planeParams.psize[0] = (uint32_t)buf.size();
        CHECK(reid_sample_rgb(&p, 7, 3, &r, &g, &b) && r == 200, "mapped plane");
        p.planeParams.psize[0] -= 1;
        CHECK(!reid_sample_rgb(&p, 7, 3, &r, &g, &b), "short mapped plane gives no sample");
    }

    /* GRAY8 and NV12 (Y then interleaved UV), contiguous and mapped. */
    std::vector<uint8_t> nv((size_t)W * H + (size_t)W * H / 2, 0);
    std::fill(nv.begin(), nv.begin() + W * H, (uint8_t)100);
    for (size_t i = (size_t)W * H; i < nv.size(); i += 2) {
        nv[i] = 128;
        nv[i + 1] = 178;
    }
    p = {};
    p.width = W;
    p.height = H;
    p.colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    p.dataPtr = nv.data();
    p.dataSize = (uint32_t)nv.size();
    CHECK(reid_sample_rgb(&p, 1, 1, &r, &g, &b) && r == 100 && g == 100 && b == 100, "GRAY8");
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    CHECK(reid_sample_rgb(&p, 1, 1, &r, &g, &b) && std::fabs(r - 170.1f) < 0.5f &&
              std::fabs(g - 64.3f) < 0.5f && b == 100.f,
          "NV12 BT.601 conversion");
    p.dataSize = (uint32_t)(W * H + 1);
    CHECK(!reid_sample_rgb(&p, 1, 1, &r, &g, &b), "NV12 without a whole UV plane");
    p.dataPtr = nullptr;
    p.dataSize = 0;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12_ER;
    p.planeParams.num_planes = 2;
    p.mappedAddr.addr[0] = nv.data();
    p.mappedAddr.addr[1] = nv.data() + W * H;
    p.planeParams.psize[0] = W * H;
    p.planeParams.psize[1] = W * H / 2;
    p.planeParams.pitch[0] = p.planeParams.pitch[1] = W;
    CHECK(reid_sample_rgb(&p, 6, 3, &r, &g, &b) && std::fabs(r - 170.1f) < 0.5f, "mapped NV12");
    p.mappedAddr.addr[1] = nullptr;
    CHECK(!reid_sample_rgb(&p, 6, 3, &r, &g, &b), "no contiguous UV behind mapped Y");

    p.colorFormat = NVBUF_COLOR_FORMAT_YUV420;
    CHECK(!reid_sample_rgb(&p, 0, 0, &r, &g, &b), "unsupported format");
    CHECK(!reid_sample_rgb(&p, -1, 0, &r, &g, &b) && !reid_sample_rgb(&p, W, 0, &r, &g, &b),
          "outside the frame");
    p.colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    p.planeParams.pitch[0] = 4;
    CHECK(!reid_sample_rgb(&p, 0, 0, &r, &g, &b), "pitch below the row width");

    /* Crop clipping and degenerate inputs. */
    int x0, y0, x1, y1;
    CHECK(reid_clip(&p, {-5.f, -5.f, 100.f, 100.f}, &x0, &y0, &x1, &y1) && x0 == 0 && y0 == 0 &&
              x1 == W && y1 == H,
          "box clipped to the frame");
    CHECK(!reid_clip(&p, {1.f, 1.f, 0.f, 2.f}, &x0, &y0, &x1, &y1), "empty box");
    CHECK(!reid_clip(&p, {NAN, 1.f, 2.f, 2.f}, &x0, &y0, &x1, &y1), "non-finite box");
    CHECK(!reid_clip(&p, {20.f, 1.f, 2.f, 2.f}, &x0, &y0, &x1, &y1), "box outside the frame");
    CHECK(reid_first_buf(nullptr) == nullptr, "null frame");
    float out[4];
    CHECK(!reid_chw_extract(&f, {0.f, 0.f, 8.f, 4.f}, 0, 2, 2, 1.f, nullptr, out), "zero channels");
    p.colorFormat = NVBUF_COLOR_FORMAT_YUV420;
    float hist[REID_HIST_DIM];
    CHECK(!reid_hist_extract(&f, {0.f, 0.f, 8.f, 4.f}, hist), "no readable pixel, no histogram");
    CHECK(!reid_chw_extract(&f, {0.f, 0.f, 8.f, 4.f}, 1, 1, 1, 1.f, nullptr, out),
          "no readable pixel, no CHW crop");
    CHECK(reid_hue_bin(10.f, 10.f, 10.f) == 0, "grey has hue bin 0");
    CHECK(reid_hue_bin(10.f, 200.f, 10.f) != reid_hue_bin(10.f, 10.f, 200.f), "green vs blue");
    float zero[2] = {0.f, 0.f};
    reid_l2norm(zero, 2);
    CHECK(zero[0] == 0.f, "zero vector stays zero");
}

/* Config text: trailing blanks and inline comments end a value, an empty
 * quoted value is no setting, and a new target is not started beyond
 * maxTargetsPerStream. A readable file that is not a ReID model is refused
 * and the running context is kept. */
/* Galleries across a feature-size reload and across failed extractions:
 * a reidFeatureSize change while tracks hold galleries keeps tracking, and
 * a detection whose crop lies outside a narrower image is matched by box
 * only and adds nothing to its track's gallery. Appearance matching works
 * afterwards. */
static void gallery_reload_and_failed_crop_case()
{
    const NvMOTRect red0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect blue0{70.f, 10.f, 50.f, 50.f};
    NvMOTContextHandle ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "minMatchingScore4Iou=0.3\n"
                                  "matchingScoreWeight4Iou=0.45\n"
                                  "matchingScoreWeight4ReidSimilarity=0.32\n"
                                  "minMatchingScore4ReidSimilarity=0.5\n") == NvMOTStatus_OK,
          "appearance config");
    Batch b;
    b.alloc(1);
    uint64_t red_id = 0, blue_id = 0;
    NvMOTFrameNum fn = 1;
    auto frame = [&](uint32_t width, uint64_t *r, uint64_t *bl) {
        RgbaBuf img;
        img.alloc(width, 80);
        img.fill(red0, 220, 20, 20);
        img.fill(blue0, 20, 20, 220);
        DetFrame g;
        g.set(1, fn++, {{0, red0, 0.9f}, {0, blue0, 0.9f}});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "gallery frame");
        *r = id_of(b.lists[0], &g.dets[0]);
        *bl = id_of(b.lists[0], &g.dets[1]);
    };
    for (int i = 0; i < 3; i++)
        frame(320, &red_id, &blue_id);
    CHECK(red_id && blue_id && red_id != blue_id, "two identities with galleries");

    CHECK(NvMOT_UpdateParams(ctx, "reidFeatureSize=5\n") == NvMOTStatus_OK,
          "feature size change accepted");
    uint64_t r = 0, bl = 0;
    for (int i = 0; i < 2; i++) {
        frame(320, &r, &bl);
        CHECK(r == red_id && bl == blue_id, "identities survive a feature size change");
    }

    /* Blue's crop lies outside a 65-pixel-wide image. */
    for (int i = 0; i < 2; i++) {
        frame(65, &r, &bl);
        CHECK(r == red_id && bl == blue_id, "failed crop is matched by box");
    }
    frame(320, &r, &bl);
    CHECK(r == red_id && bl == blue_id, "appearance matching continues after a failed crop");
    NvMOT_DeInit(ctx);
}

static void config_text_case()
{
    NvMOTContextHandle ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx,
                             "probationAge=1\nmaxTargetsPerStream: 1   # one\nonnxFile: \"\"\n") ==
              NvMOTStatus_OK,
          "trailing blanks and empty quoted value accepted");
    Batch b;
    b.alloc(1);
    DetFrame g;
    g.set(1, 1, {{0, {10.f, 10.f, 40.f, 40.f}, 0.9f}, {0, {200.f, 10.f, 40.f, 40.f}, 0.9f}});
    NvMOTProcessParams p{1, &g.f};
    CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK && b.lists[0].numFilled == 1,
          "second detection does not exceed maxTargetsPerStream");
    char path[] = "/tmp/deepsort_notmodel_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp");
    if (fd >= 0) {
        CHECK(write(fd, "not an onnx graph", 17) == 17, "write junk model");
        close(fd);
        std::string cfg = std::string("onnxFile=") + path + "\n";
        CHECK(NvMOT_UpdateParams(ctx, cfg.c_str()) == NvMOTStatus_Error,
              "file that is not a ReID model is refused");
        CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK && b.lists[0].numFilled == 1,
              "context keeps tracking after a refused model");
        unlink(path);
    }
    NvMOT_DeInit(ctx);
}

/* reid_crop.h edges: hue that rounds up to 360 degrees stays in the last
 * bin, red-over-blue hue wraps below zero, large crops still histogram, a
 * mapped plane offset past dataSize has no pixels, extra CHW channels are
 * zero, and a sample position that float rounding puts on the far edge is
 * the last crop row/column. */
static void crop_edges_case()
{
    CHECK(reid_hue_bin(255.f, 0.f, 1e-5f) == REID_HIST_BINS - 1, "hue just below 360");
    CHECK(reid_hue_bin(220.f, 20.f, 100.f) == REID_HIST_BINS - 1, "magenta wraps to last bin");

    RgbaBuf img;
    img.alloc(200, 100);
    img.fill({0.f, 0.f, 200.f, 100.f}, 220, 20, 20);
    NvMOTFrame f{};
    f.numBuffers = 1;
    f.bufferList = &img.slot;
    float hist[REID_HIST_DIM];
    CHECK(reid_hist_extract(&f, {0.f, 0.f, 200.f, 100.f}, hist) && hist[0] > 0.99f,
          "large crop histogram");

    float out[4 * 2 * 2];
    CHECK(reid_chw_extract(&f, {0.f, 0.f, 8.f, 8.f}, 4, 2, 2, 1.f, nullptr, out) &&
              out[0] == 220.f && out[12] == 0.f && out[15] == 0.f,
          "fourth CHW channel is zero");

    NvBufSurfaceParams m = *img.slot;
    m.dataPtr = nullptr;
    m.mappedAddr.addr[0] = img.px.data();
    m.planeParams.offset[0] = m.dataSize + 1;
    float r, g, bl;
    CHECK(!reid_sample_rgb(&m, 0, 0, &r, &g, &bl), "mapped offset beyond dataSize");

    /* (H - 1) + 0.5 rounds to H in float above 2^24 rows. */
    RgbaBuf one;
    one.alloc(1, 1);
    one.fill({0.f, 0.f, 1.f, 1.f}, 7, 8, 9);
    NvMOTFrame f1{};
    f1.numBuffers = 1;
    f1.bufferList = &one.slot;
    const int big = (1 << 25) + 1;
    std::vector<float> tall((size_t)big);
    CHECK(reid_chw_extract(&f1, {0.f, 0.f, 1.f, 1.f}, 1, big, 1, 1.f, nullptr, tall.data()) &&
              tall[(size_t)big - 1] == 7.f,
          "last of 2^25+1 rows samples the crop");
    CHECK(reid_chw_extract(&f1, {0.f, 0.f, 1.f, 1.f}, 1, 1, big, 1.f, nullptr, tall.data()) &&
              tall[(size_t)big - 1] == 7.f,
          "last of 2^25+1 columns samples the crop");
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
    weight_choice_case();
    threshold_choice_case();
    history_cap_case();
    max_streams_case();
    missing_crop_case();
    isolation_and_config_case();
    config_file_case();
    config_values_case();
    runtime_limits_case();
    gating_case();
    api_edges_case();
    crop_layouts_case();
    config_text_case();
    gallery_reload_and_failed_crop_case();
    crop_edges_case();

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

    /* Explicit opt-in only: the default CPU gate must never load MIGraphX. */
    if (const char *opt = getenv("MAINSTREAM_TEST_REID_MIGRAPHX"); opt && !strcmp(opt, "1")) {
        void *mgx = load_mgx();
        const char *onnx = TINY_REID_ONNX;
        struct stat model_stat {};
        if (!mgx) {
            CHECK(false, "requested MIGraphX runtime missing");
        }
        else if (!onnx || !onnx[0] || stat(onnx, &model_stat) != 0 ||
                 !S_ISREG(model_stat.st_mode)) {
            dlclose(mgx);
            CHECK(false, "requested ReID ONNX missing");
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
            uint64_t before = reid_mgx_success_count();
            if (NvMOT_UpdateParams(mx, cfg) == NvMOTStatus_OK) {
                if (access("/dev/kfd", F_OK) == 0) {
                    CHECK(!strcmp(provider_compile_target(), "gpu"),
                          "requested AMD ReID must compile for gpu, not reference fallback");
                    appearance_case(mx);
                    CHECK(reid_mgx_success_count() > before, "MIGraphX produced a model embedding");
                }
                else {
                    /* Without an AMD GPU the provider compiles for the
                     * reference target and keeps host tensors on the host:
                     * the model still produces an embedding. */
                    CHECK(!strcmp(provider_compile_target(), "ref"),
                          "no GPU device: reference compile target");
                    Batch b;
                    b.alloc(1);
                    for (NvMOTFrameNum fn = 1; fn <= 2; fn++)
                        CHECK(observe_one(mx, b, 1, fn, {10.f, 10.f, 50.f, 50.f}, 220, 20) != 0,
                              "tracking on the reference target");
                    CHECK(reid_mgx_success_count() > before,
                          "the reference target produced a model embedding");
                }
                /* A changed model shape reloads the model; tracks remain. */
                CHECK(NvMOT_UpdateParams(mx, "inferDims=3,16,8\nreidFeatureSize=0\n") ==
                          NvMOTStatus_OK,
                      "model shape change reloads the ReID model");
                Batch b;
                b.alloc(1);
                CHECK(observe_one(mx, b, 1, 9, {10.f, 10.f, 50.f, 50.f}, 220, 20) != 0,
                      "tracking continues after a model reload");
                /* A box off the image has no model input; it is still tracked. */
                CHECK(observe_one(mx, b, 2, 10, {400.f, 10.f, 50.f, 50.f}, 220, 20) != 0,
                      "box off the image tracks without an embedding");
                /* Provider run faults (error, non-positive dim, null ptr, zero norm) degrade
                 * gracefully without aborting tracking. */
                for (int mode = 1; mode <= 4; ++mode) {
                    g_run_fault = mode;
                    CHECK(observe_one(mx, b, 2, (NvMOTFrameNum)(10 + mode),
                                      {10.f, 10.f, 50.f, 50.f}, 220, 20) != 0,
                          "provider_run fault degrades cleanly");
                    CHECK(g_run_fault == 0, "provider_run fault was observed");
                }
                /* A model the provider refuses is refused by the config. */
                g_refuse_provider = true;
                CHECK(NvMOT_UpdateParams(mx, "inferDims=3,32,16\n") != NvMOTStatus_OK,
                      "provider refusal fails the model reload");
                CHECK(!g_refuse_provider, "provider was asked for the model");
            }
            else
                CHECK(false, "requested MIGraphX model did not initialize");
            NvMOT_DeInit(mx);
            if (reid_mgx_success_count() > before)
                printf("MGX ReID target=%s embeddings=%llu model=%s\n", provider_compile_target(),
                       (unsigned long long)(reid_mgx_success_count() - before), onnx);
        }
    }
    else
        printf("SKIP MGX ReID (set MAINSTREAM_TEST_REID_MIGRAPHX=1 to require)\n");

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_deepsort: all checks passed\n");
    return 0;
}
