// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// NvDCF contract tests — derived from includes/nvdstracker.h,
// public gst-nvtracker NvDCF docs (DCF + bbox proximity association,
// RGBA/NV12 visual input, NvMOTBatchMode_Batch), and MOSSE/NCC/HOG/color
// appearance (Bolme CVPR 2010; Dalal-Triggs HOG). Not mirrored from the impl.
//
// Required: two detections keep a stable id across frames.
// Required: a second overlapping box does not steal the id if appearance
// differs (color / HOG / NCC). HIP is a separate test (SKIP without device).
#include "nvdstracker.h"

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <tuple>
#include <vector>

#ifndef NVMOT_NVDCF_SO
#define NVMOT_NVDCF_SO ""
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

/* One surface in any of the layouts nvbufsurface.h defines for the NvDCF
 * visual input. fill() writes the same RGB color in that layout. */
struct Surf {
    std::vector<uint8_t> px;
    NvBufSurfaceParams params{};
    NvBufSurfaceParams *slot = nullptr;
    uint32_t w = 0, h = 0, pitch = 0;
    NvBufSurfaceColorFormat fmt = NVBUF_COLOR_FORMAT_RGBA;
    int bpp = 4;
    void alloc(uint32_t W, uint32_t H, NvBufSurfaceColorFormat f, bool mapped = false)
    {
        w = W;
        h = H;
        fmt = f;
        bpp = 4;
        if (f == NVBUF_COLOR_FORMAT_RGB || f == NVBUF_COLOR_FORMAT_BGR)
            bpp = 3;
        else if (f == NVBUF_COLOR_FORMAT_GRAY8 || f == NVBUF_COLOR_FORMAT_NV12 ||
                 f == NVBUF_COLOR_FORMAT_NV12_ER)
            bpp = 1;
        pitch = W * (uint32_t)bpp;
        size_t bytes = (size_t)pitch * H;
        if (bpp == 1 && f != NVBUF_COLOR_FORMAT_GRAY8)
            bytes += (size_t)pitch * (H / 2);
        px.assign(bytes, 0);
        if (bpp == 1 && f != NVBUF_COLOR_FORMAT_GRAY8)
            std::memset(px.data() + (size_t)pitch * H, 128, (size_t)pitch * (H / 2));
        params = {};
        params.width = W;
        params.height = H;
        params.pitch = pitch;
        params.colorFormat = f;
        params.dataSize = (uint32_t)bytes;
        params.planeParams.num_planes = 1;
        params.planeParams.width[0] = W;
        params.planeParams.height[0] = H;
        params.planeParams.bytesPerPix[0] = (uint32_t)bpp;
        if (mapped) {
            /* CPU mapping (NvBufSurfaceMap): pitch only on the surface, UV
             * plane through mappedAddr.addr[1]. */
            params.mappedAddr.addr[0] = px.data();
            if (bpp == 1 && f != NVBUF_COLOR_FORMAT_GRAY8)
                params.mappedAddr.addr[1] = px.data() + (size_t)pitch * H;
        }
        else {
            params.dataPtr = px.data();
            params.planeParams.pitch[0] = pitch;
        }
        slot = &params;
    }
    void fill(const NvMOTRect &r, uint8_t R, uint8_t G, uint8_t B)
    {
        int x0 = r.x > 0.f ? (int)r.x : 0;
        int y0 = r.y > 0.f ? (int)r.y : 0;
        int x1 = std::min((int)(r.x + r.width), (int)w);
        int y1 = std::min((int)(r.y + r.height), (int)h);
        const float Y = 0.299f * R + 0.587f * G + 0.114f * B;
        for (int y = y0; y < y1; y++) {
            for (int x = x0; x < x1; x++) {
                uint8_t *p = &px[(size_t)y * pitch + (size_t)x * (size_t)bpp];
                switch (fmt) {
                    case NVBUF_COLOR_FORMAT_BGRA:
                    case NVBUF_COLOR_FORMAT_BGRx:
                    case NVBUF_COLOR_FORMAT_BGR:
                        p[0] = B;
                        p[1] = G;
                        p[2] = R;
                        break;
                    case NVBUF_COLOR_FORMAT_GRAY8:
                    case NVBUF_COLOR_FORMAT_NV12:
                    case NVBUF_COLOR_FORMAT_NV12_ER:
                        p[0] = (uint8_t)std::lround(Y);
                        break;
                    default:
                        p[0] = R;
                        p[1] = G;
                        p[2] = B;
                        break;
                }
            }
        }
        if (fmt == NVBUF_COLOR_FORMAT_NV12 || fmt == NVBUF_COLOR_FORMAT_NV12_ER) {
            const float U = (B - Y) / 1.772f + 128.f;
            const float V = (R - Y) / 1.402f + 128.f;
            uint8_t *uv = px.data() + (size_t)pitch * h;
            for (int y = y0 / 2; y < (y1 + 1) / 2; y++) {
                for (int x = x0 / 2; x < (x1 + 1) / 2; x++) {
                    uv[(size_t)y * pitch + (size_t)x * 2] = (uint8_t)std::lround(U);
                    uv[(size_t)y * pitch + (size_t)x * 2 + 1] = (uint8_t)std::lround(V);
                }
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
    void attach(Surf *img)
    {
        f.numBuffers = 1;
        f.bufferList = &img->slot;
        f.srcFrameWidth = img->w;
        f.srcFrameHeight = img->h;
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

/* Geometry is chosen so IoU prefers the wrong (blue) track. Color/HOG/NCC
 * must keep the red id. Public NvDCF: correlation response + bbox proximity. */
static void appearance_case(NvMOTContextHandle ctx)
{
    const NvMOTRect red0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect blue0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect red1{55.f, 10.f, 50.f, 50.f};
    CHECK(iou(red1, blue0) > iou(red1, red0) + 0.3f, "fixture: IoU prefers blue");

    Batch b;
    b.alloc(1);
    RgbaBuf img;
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

/* Center of the detector box is red, the rest of that box is blue, and the
 * frame outside the box is green. The kept id is the tracker's color match.
 * Level 3 is the full box, which is the pre-change extraction. */
struct ColorKeep {
    bool red;
    bool blue;
    bool green;
};

static bool color_keeps_id(const char *level_line, uint8_t R, uint8_t G, uint8_t B)
{
    const NvMOTRect box{16.f, 16.f, 32.f, 32.f};
    const NvMOTRect center{24.f, 24.f, 16.f, 16.f};
    const NvMOTRect probe{0.f, 0.f, 16.f, 16.f};
    NvMOTContextHandle ctx = cpu_init();
    std::string cfg = "useColorNames=1\nuseHog=0\n"
                      "matchingScoreWeight4Iou=0\n"
                      "matchingScoreWeight4Visual=1\n"
                      "matchingScoreWeight4Dcf=0\n"
                      "matchingScoreWeight4Hog=0\n"
                      "minMatchingScore4Iou=1\n"
                      "minMatchingScore4Visual=0.8\n"
                      "minMatchingScore4Overall=0\n"
                      "probationAge=1\n";
    if (level_line)
        cfg += level_line;
    CHECK(ctx && NvMOT_UpdateParams(ctx, cfg) == NvMOTStatus_OK, "feature level config");
    if (!ctx)
        return false;

    Batch b;
    b.alloc(1);
    RgbaBuf img;
    img.alloc(64, 64);
    img.fill({0.f, 0.f, 64.f, 64.f}, 0, 255, 0);
    img.fill(box, 0, 0, 255);
    img.fill(center, 255, 0, 0);
    DetFrame learn;
    learn.set(7, 1, {{0, box, 0.95f}});
    learn.attach(&img);
    NvMOTProcessParams p1{1, &learn.f};
    CHECK(NvMOT_Process(ctx, &p1, &b.b) == NvMOTStatus_OK, "learn feature window");
    uint64_t id = id_of(b.lists[0], &learn.dets[0]);

    RgbaBuf probe_img;
    probe_img.alloc(64, 64);
    probe_img.fill({0.f, 0.f, 64.f, 64.f}, R, G, B);
    DetFrame pr;
    pr.set(7, 2, {{0, probe, 0.95f}});
    pr.attach(&probe_img);
    NvMOTProcessParams p2{1, &pr.f};
    CHECK(NvMOT_Process(ctx, &p2, &b.b) == NvMOTStatus_OK, "probe feature window");
    uint64_t id2 = id_of(b.lists[0], &pr.dets[0]);
    NvMOT_DeInit(ctx);
    return id != 0 && id2 == id;
}

static ColorKeep color_keep(const char *level_line)
{
    ColorKeep k{};
    k.red = color_keeps_id(level_line, 255, 0, 0);
    k.blue = color_keeps_id(level_line, 0, 0, 255);
    k.green = color_keeps_id(level_line, 0, 255, 0);
    return k;
}

static bool same_keep(const ColorKeep &a, const ColorKeep &b)
{
    return a.red == b.red && a.blue == b.blue && a.green == b.green;
}

static void feature_img_size_level()
{
    ColorKeep l1 = color_keep("featureImgSizeLevel=1\n");
    ColorKeep l5 = color_keep("featureImgSizeLevel=5\n");
    ColorKeep l3 = color_keep("featureImgSizeLevel=3\n");
    ColorKeep l0 = color_keep("featureImgSizeLevel=0\n");
    ColorKeep lother = color_keep("featureImgSizeLevel=9\n");
    ColorKeep ldef = color_keep(nullptr);
    CHECK(l1.red && !l1.blue && !l1.green, "level 1 color match follows the center");
    CHECK(l5.green && !l5.red && !l5.blue, "level 5 color match follows the outer ring");
    CHECK(l1.red != l5.red || l1.green != l5.green, "level 1 and level 5 color scores differ");
    CHECK(l3.blue && !l3.red && !l3.green, "level 3 color match follows the full box");
    CHECK(same_keep(l3, ldef), "level 3 matches pre-change full-box extraction");
    CHECK(same_keep(l3, l0), "level 0 is the full detector box");
    CHECK(same_keep(l3, lother), "unspecified levels keep the full detector box");
}

static const char *kVisualCfg = "probationAge=1\nuseColorNames=1\nuseHog=1\n"
                                "matchingScoreWeight4Iou=0.3\n"
                                "matchingScoreWeight4Visual=0.7\n"
                                "minMatchingScore4Iou=0.0\n";

/* appearance_case on any visual-input layout: the same scene must keep the
 * red id whether the frame is RGBA, BGRx, RGB, NV12, GRAY8, ... */
static bool appearance_on(NvBufSurfaceColorFormat fmt, bool mapped)
{
    NvMOTContextHandle ctx = cpu_init();
    if (!ctx)
        return false;
    NvMOT_UpdateParams(ctx, kVisualCfg);
    const NvMOTRect red0{10.f, 10.f, 50.f, 50.f};
    const NvMOTRect blue0{70.f, 10.f, 50.f, 50.f};
    const NvMOTRect red1{55.f, 10.f, 50.f, 50.f};
    Batch b;
    b.alloc(1);
    Surf img;
    uint64_t red_id = 0, blue_id = 0;
    for (int fn = 1; fn <= 3; fn++) {
        img.alloc(320, 80, fmt, mapped);
        img.fill(red0, 220, 20, 20);
        img.fill(blue0, 20, 20, 220);
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{0, red0, 0.9f}, {0, blue0, 0.9f}});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        NvMOT_Process(ctx, &pp, &b.b);
        red_id = id_of(b.lists[0], &g.dets[0]);
        blue_id = id_of(b.lists[0], &g.dets[1]);
    }
    img.alloc(320, 80, fmt, mapped);
    img.fill(red1, 220, 20, 20);
    DetFrame h;
    h.set(1, 4, {{0, red1, 0.9f}});
    h.attach(&img);
    NvMOTProcessParams ph{1, &h.f};
    NvMOT_Process(ctx, &ph, &b.b);
    uint64_t matched = id_of(b.lists[0], &h.dets[0]);
    NvMOT_DeInit(ctx);
    return red_id && blue_id && red_id != blue_id && matched == red_id;
}

static void visual_input_layouts()
{
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_RGBA, true), "RGBA through mappedAddr");
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_RGBx, false), "RGBx");
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_BGRA, false), "BGRA");
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_BGRx, true), "BGRx through mappedAddr");
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_RGB, false), "RGB");
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_BGR, false), "BGR");
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_NV12, false), "NV12 (UV plane after Y)");
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_NV12_ER, true), "NV12_ER (UV plane mapped)");
    CHECK(appearance_on(NVBUF_COLOR_FORMAT_GRAY8, false), "GRAY8 luma");
}

/* A non-periodic 2D pattern gives the patch gradients (HOG) and a single
 * correlation peak (DCF). */
static void draw_textured(Surf *img, const NvMOTRect &r)
{
    img->fill(r, 230, 200, 40);
    img->fill({r.x + 4.f, r.y + 4.f, r.width / 3.f, r.height / 3.f}, 30, 60, 200);
    img->fill({r.x + r.width / 2.f, r.y + 2.f * r.height / 3.f, r.width / 2.f - 4.f, 5.f}, 20, 20,
              20);
    img->fill({r.x + 3.f * r.width / 4.f, r.y + 6.f, 4.f, r.height / 2.f}, 200, 30, 30);
}

/* The Apache sample ll-config (config_tracker_NvDCF.yml) tracks a textured
 * object moving at constant velocity under one id. */
static void sample_config_keeps_id()
{
#ifdef NVDCF_SAMPLE_CONFIG
    NvMOTContextHandle ctx = cpu_init(NVDCF_SAMPLE_CONFIG);
    Batch b;
    b.alloc(1);
    uint64_t id = 0;
    bool stable = true;
    for (int fn = 0; fn < 12; fn++) {
        Surf img;
        img.alloc(200, 120, NVBUF_COLOR_FORMAT_RGBA);
        const NvMOTRect r{20.f + 3.f * (float)fn, 30.f, 40.f, 48.f};
        draw_textured(&img, r);
        DetFrame g;
        g.set(2, (NvMOTFrameNum)fn, {{0, r, 0.8f}});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, "sample config process");
        uint64_t now = id_of(b.lists[0], &g.dets[0]);
        if (fn == 0)
            id = now;
        stable = stable && now == id && now != 0;
    }
    CHECK(stable, "sample config keeps one id under constant velocity");
    NvMOT_DeInit(ctx);
#endif
}

/* NvDCF: a target that misses its detection is localized by the visual
 * tracker while it is still in the image; once it leaves, it is terminated
 * after maxShadowTrackingAge unseen frames. */
static void visual_tracker_bridges_missed_detections()
{
    NvMOTContextHandle ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "probationAge=1\nmaxShadowTrackingAge=2\n"
                                  "searchRegionPaddingScale=0.01\n"
                                  "minMatchingScore4Visual=0.3\n") == NvMOTStatus_OK,
          "bridge config");
    Batch b;
    b.alloc(1);
    const NvMOTRect r{40.f, 20.f, 48.f, 48.f};
    uint64_t id = 0;
    for (int fn = 0; fn < 4; fn++) {
        Surf img;
        img.alloc(160, 100, NVBUF_COLOR_FORMAT_RGBA);
        draw_textured(&img, r);
        DetFrame g;
        g.set(3, (NvMOTFrameNum)fn, {{0, r, 0.9f}});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        NvMOT_Process(ctx, &pp, &b.b);
        id = id_of(b.lists[0], &g.dets[0]);
    }
    CHECK(id != 0, "target established");
    for (int fn = 4; fn < 8; fn++) {
        Surf img;
        img.alloc(160, 100, NVBUF_COLOR_FORMAT_RGBA);
        draw_textured(&img, r);
        DetFrame g;
        g.set(3, (NvMOTFrameNum)fn, {});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        NvMOT_Process(ctx, &pp, &b.b);
        const NvMOTTrackedObjList &L = b.lists[0];
        bool seen = L.numFilled == 1 && L.list[0].trackingId == id &&
                    L.list[0].associatedObjectIn == nullptr &&
                    std::fabs(L.list[0].bbox.x - r.x) < 3.f &&
                    std::fabs(L.list[0].bbox.y - r.y) < 3.f;
        CHECK(seen, "visual tracker keeps the target without a detection");
    }
    int reported = 0;
    for (int fn = 8; fn < 12; fn++) {
        Surf img;
        img.alloc(160, 100, NVBUF_COLOR_FORMAT_RGBA);
        DetFrame g;
        g.set(3, (NvMOTFrameNum)fn, {});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        NvMOT_Process(ctx, &pp, &b.b);
        reported += (int)b.lists[0].numFilled;
    }
    CHECK(reported == 2, "gone target is shadow-tracked for maxShadowTrackingAge frames");
    NvMOT_DeInit(ctx);
}

/* Single-frame helper without pixels. Returns the output list. */
static const NvMOTTrackedObjList &step(NvMOTContextHandle ctx, Batch *b, DetFrame *g)
{
    NvMOTProcessParams pp{1, &g->f};
    CHECK(NvMOT_Process(ctx, &pp, &b->b) == NvMOTStatus_OK, "process step");
    return b->lists[0];
}

/* Gst-nvtracker TargetManagement / BaseConfig keys without pixels. */
static void target_management()
{
    Batch b;
    b.alloc(1);
    const NvMOTRect a{10.f, 10.f, 40.f, 40.f};

    NvMOTContextHandle ctx = cpu_init();
    NvMOT_UpdateParams(ctx, "maxShadowTrackingAge: 1\n");
    DetFrame g;
    g.set(1, 1, {{0, a, 0.9f}});
    CHECK(step(ctx, &b, &g).numFilled == 1, "target created");
    g.set(1, 2, {});
    const NvMOTTrackedObjList &l2 = step(ctx, &b, &g);
    CHECK(l2.numFilled == 1 && l2.list[0].associatedObjectIn == nullptr,
          "unseen target shadow-tracked for one frame");
    g.set(1, 3, {});
    CHECK(step(ctx, &b, &g).numFilled == 0, "terminated after maxShadowTrackingAge");
    NvMOT_DeInit(ctx);

    /* IoU(a, a2) = 0.6: a new detection that close to a target is dropped. */
    const NvMOTRect a2{10.f, 10.f, 40.f, 24.f};
    for (int loose = 0; loose < 2; loose++) {
        ctx = cpu_init();
        NvMOT_UpdateParams(ctx,
                           loose ? "minIouDiff4NewTarget: 0.9\n" : "minIouDiff4NewTarget: 0.5\n");
        g.set(1, 1, {{0, a, 0.9f}});
        step(ctx, &b, &g);
        g.set(1, 2, {{0, a, 0.9f}, {0, a2, 0.9f}});
        uint32_t n = step(ctx, &b, &g).numFilled;
        CHECK(n == (loose ? 2u : 1u), "minIouDiff4NewTarget gates new targets");
        NvMOT_DeInit(ctx);
    }

    ctx = cpu_init();
    NvMOT_UpdateParams(ctx, "maxTargetsPerStream: 2\n");
    g.set(
        1, 1,
        {{0, a, 0.9f}, {0, {100.f, 10.f, 40.f, 40.f}, 0.9f}, {0, {200.f, 10.f, 40.f, 40.f}, 0.9f}});
    CHECK(step(ctx, &b, &g).numFilled == 2, "maxTargetsPerStream caps targets");
    NvMOT_DeInit(ctx);

    ctx = cpu_init();
    NvMOT_UpdateParams(ctx, "minDetectorConfidence: 0.5\n");
    g.set(1, 1, {{0, a, 0.3f}});
    CHECK(step(ctx, &b, &g).numFilled == 0, "low-confidence detection is not tracked");
    g.set(1, 2, {{0, a, 0.6f}});
    CHECK(step(ctx, &b, &g).numFilled == 1, "confident detection is tracked");
    NvMOT_DeInit(ctx);

    /* reset clears the stream; class gates association. */
    ctx = cpu_init();
    NvMOT_UpdateParams(ctx, "minIouDiff4NewTarget: 1\n");
    g.set(1, 1, {{0, a, 0.9f}});
    uint64_t id = id_of(step(ctx, &b, &g), &g.dets[0]);
    g.set(1, 2, {{0, a, 0.9f}});
    g.f.reset = true;
    CHECK(step(ctx, &b, &g).numFilled == 0, "reset frame empties the output");
    g.set(1, 3, {{0, a, 0.9f}});
    uint64_t id2 = id_of(step(ctx, &b, &g), &g.dets[0]);
    CHECK(id2 != 0 && id2 != id, "after reset the object is a new target");
    g.set(1, 4, {{1, a, 0.9f}});
    uint64_t id3 = id_of(step(ctx, &b, &g), &g.dets[0]);
    CHECK(id3 != 0 && id3 != id2, "another class never takes the id");
    NvMOT_DeInit(ctx);

    /* RemoveStreams(mask): streams whose id contains every mask bit go. */
    ctx = cpu_init();
    Batch two;
    two.alloc(2);
    for (int fn = 1; fn <= 3; fn++) {
        if (fn == 3)
            CHECK(NvMOT_RemoveStreams(ctx, 3) == NvMOTStatus_OK, "remove streams");
        DetFrame s1, s3;
        s1.set(1, (NvMOTFrameNum)fn, {{0, a, 0.9f}});
        s3.set(3, (NvMOTFrameNum)fn, {{0, a, 0.9f}});
        NvMOTFrame fr[2] = {s1.f, s3.f};
        NvMOTProcessParams pp{2, fr};
        NvMOT_Process(ctx, &pp, &two.b);
    }
    CHECK(two.lists[0].numFilled == 1 && two.lists[0].list[0].age >= 3, "stream 1 continues");
    CHECK(two.lists[1].numFilled == 1 && two.lists[1].list[0].age == 1, "stream 3 restarted");
    NvMOT_DeInit(ctx);
}

/* A class-1 detection on a class-0 target's spot with the same appearance is
 * still a new target (visual association is per class). */
static void class_gate_with_appearance()
{
    NvMOTContextHandle ctx = cpu_init();
    NvMOT_UpdateParams(ctx, kVisualCfg);
    NvMOT_UpdateParams(ctx, "minIouDiff4NewTarget: 1\n");
    Batch b;
    b.alloc(1);
    const NvMOTRect r{20.f, 10.f, 40.f, 40.f};
    uint64_t id = 0;
    for (int fn = 1; fn <= 3; fn++) {
        Surf img;
        img.alloc(160, 80, NVBUF_COLOR_FORMAT_RGBA);
        draw_textured(&img, r);
        DetFrame g;
        g.set(1, (NvMOTFrameNum)fn, {{fn == 3 ? 1u : 0u, r, 0.9f}});
        g.attach(&img);
        NvMOTProcessParams pp{1, &g.f};
        NvMOT_Process(ctx, &pp, &b.b);
        uint64_t now = id_of(b.lists[0], &g.dets[0]);
        if (fn == 2)
            id = now;
        if (fn == 3)
            CHECK(now != 0 && now != id, "class 1 detection does not take the class 0 id");
    }
    NvMOT_DeInit(ctx);
}

/* dcf.h: a surface that is not a CPU-readable span is never sampled; the
 * tracker still tracks the detection boxes. */
static void unreadable_surfaces_track_by_box()
{
    struct Case {
        const char *what;
        uint32_t w, h, pitch;
        NvBufSurfaceColorFormat fmt;
        bool bogus;
    } cases[] = {
        {"unmapped pointer", 64, 64, 256, NVBUF_COLOR_FORMAT_RGBA, true},
        {"pitch below the row", 64, 64, 100, NVBUF_COLOR_FORMAT_RGBA, false},
        {"pitch beyond 64 KiB", 64, 64, 70000, NVBUF_COLOR_FORMAT_RGB, false},
        {"width beyond 16384", 20000, 4, 0, NVBUF_COLOR_FORMAT_GRAY8, false},
        {"unsupported layout", 64, 64, 256, NVBUF_COLOR_FORMAT_YUV420, false},
        {"empty surface", 0, 0, 0, NVBUF_COLOR_FORMAT_RGBA, false},
    };
    static uint8_t small[64 * 64 * 4];
    for (const Case &c : cases) {
        NvMOTContextHandle ctx = cpu_init();
        NvMOT_UpdateParams(ctx, kVisualCfg);
        NvBufSurfaceParams sp{};
        sp.width = c.w;
        sp.height = c.h;
        sp.pitch = c.pitch;
        sp.colorFormat = c.fmt;
        sp.dataPtr = c.bogus ? reinterpret_cast<void *>(uintptr_t(0x1000)) : small;
        NvBufSurfaceParams *slot = &sp;
        Batch b;
        b.alloc(1);
        uint64_t id = 0;
        bool stable = true;
        for (int fn = 1; fn <= 3; fn++) {
            DetFrame g;
            g.set(1, (NvMOTFrameNum)fn, {{0, {8.f + fn, 8.f, 30.f, 30.f}, 0.9f}});
            g.f.numBuffers = 1;
            g.f.bufferList = &slot;
            NvMOTProcessParams pp{1, &g.f};
            CHECK(NvMOT_Process(ctx, &pp, &b.b) == NvMOTStatus_OK, c.what);
            uint64_t now = id_of(b.lists[0], &g.dets[0]);
            if (fn == 1)
                id = now;
            stable = stable && now && now == id;
        }
        CHECK(stable, c.what);
        NvMOT_DeInit(ctx);
    }
}

static void api_edges()
{
    CHECK(NvMOT_Query(0, nullptr, nullptr) == NvMOTStatus_Error, "query null -> Error");
    NvMOTConfig cfg{};
    cfg.computeConfig = 0;
    NvMOTContextHandle ctx = nullptr;
    NvMOTConfigResponse resp{};
    CHECK(NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK, "init without compute target");
    CHECK(resp.computeStatus == NvMOTConfigStatus_Unsupported &&
              resp.summaryStatus == NvMOTConfigStatus_Unsupported,
          "no compute target is unsupported");
    NvMOTTrackerMiscData misc;
    NvMOTProcessParams pp{0, nullptr};
    CHECK(NvMOT_RetrieveMiscData(ctx, &pp, &misc) == NvMOTStatus_OK, "misc data ok");
    CHECK(misc.pPastFrameObjBatch == nullptr, "no past-frame data (supportPastFrame false)");
    Batch b;
    b.alloc(1);
    CHECK(NvMOT_Process(nullptr, &pp, &b.b) == NvMOTStatus_Error, "process null ctx -> Error");
    CHECK(NvMOT_Process(ctx, nullptr, &b.b) == NvMOTStatus_Error, "process null params -> Error");
    CHECK(NvMOT_RemoveStreams(nullptr, 1) == NvMOTStatus_Error, "remove null ctx -> Error");
    CHECK(NvMOT_UpdateParams(nullptr, "probationAge=1") == NvMOTStatus_Error,
          "update null ctx -> Error");
    NvMOT_DeInit(ctx);
    NvMOT_DeInit(nullptr);
}

/* Levels 2 and 4 select 0.75x and 1.5x windows: the 0.75x window of the
 * blue box with a red centre matches neither pure red nor green, and the
 * 1.5x window is mostly the green background. A window past the frame edge
 * is clipped, an empty detector box has no window, and an unreadable
 * ll-config-file keeps the defaults. */
static void feature_windows_and_edges()
{
    ColorKeep l2 = color_keep("featureImgSizeLevel=2\n");
    ColorKeep l4 = color_keep("featureImgSizeLevel=4\n");
    CHECK(!l2.red && !l2.green, "level 2 window mixes centre and box");
    CHECK(l4.green && !l4.red && !l4.blue, "level 4 window follows the background");

    NvMOTContextHandle ctx = cpu_init("/nonexistent/nvdcf_config.yml");
    CHECK(NvMOT_UpdateParams(ctx, "probationAge=1\nfeatureImgSizeLevel=4\n") == NvMOTStatus_OK,
          "level 4 config");
    Batch b;
    b.alloc(1);
    RgbaBuf img;
    img.alloc(64, 64);
    img.fill({40.f, 40.f, 24.f, 24.f}, 200, 30, 30);
    uint64_t ids[2] = {0, 0};
    for (int fn = 1; fn <= 2; fn++) {
        DetFrame g;
        g.set(3, (NvMOTFrameNum)fn,
              {{0, {40.f, 40.f, 24.f, 24.f}, 0.9f}, {0, {5.f, 5.f, 0.f, 8.f}, 0.9f}});
        g.attach(&img);
        NvMOTProcessParams p{1, &g.f};
        CHECK(NvMOT_Process(ctx, &p, &b.b) == NvMOTStatus_OK, "corner and empty boxes processed");
        ids[fn - 1] = id_of(b.lists[0], &g.dets[0]);
    }
    CHECK(ids[0] != 0 && ids[1] == ids[0], "corner box keeps its id with a clipped window");
    NvMOT_DeInit(ctx);
}

int main()
{
    NvMOTQuery q;
    CHECK(NvMOT_Query(0, nullptr, &q) == NvMOTStatus_OK, "query ok");
    CHECK(q.computeConfig & NVMOTCOMP_CPU, "CPU advertised");
    CHECK(q.batchMode == NvMOTBatchMode_Batch, "plugin requires NvMOTBatchMode_Batch");
    CHECK(q.numTransforms == 1, "visual tracker: one RGBA transform");
    CHECK(q.colorFormats[0] == NVBUF_COLOR_FORMAT_RGBA, "RGBA visual input");

    CHECK(NvMOT_Init(nullptr, nullptr, nullptr) == NvMOTStatus_Error, "null init is Error");

    NvMOTContextHandle ctx = cpu_init();

    /* Two detections across frames keep stable ids (motion + Kalman; no pixels). */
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
    }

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

    NvMOT_DeInit(ctx);
    ctx = cpu_init();
    CHECK(NvMOT_UpdateParams(ctx, "probationAge=1\nuseColorNames=1\nuseHog=1\n"
                                  "matchingScoreWeight4Iou=0.3\n"
                                  "matchingScoreWeight4Visual=0.7\n"
                                  "minMatchingScore4Iou=0.0\n") == NvMOTStatus_OK,
          "visual weights");
    appearance_case(ctx);
    NvMOT_DeInit(ctx);

    feature_img_size_level();
    feature_windows_and_edges();
    visual_input_layouts();
    sample_config_keeps_id();
    visual_tracker_bridges_missed_detections();
    target_management();
    class_gate_with_appearance();
    unreadable_surfaces_track_by_box();
    api_edges();

    ctx = cpu_init();
    CHECK(NvMOT_RetrieveMiscData(ctx, &p, nullptr) == NvMOTStatus_Error, "misc null -> Error");
    NvMOT_DeInit(ctx);

#ifdef NVMOT_NVDCF_SO
    {
        void *h = dlopen(NVMOT_NVDCF_SO, RTLD_NOW);
        CHECK(h != nullptr, "dlopen libnvds_nvdcf.so");
        if (h) {
            CHECK(dlsym(h, "NvMOT_Init") && dlsym(h, "NvMOT_DeInit") && dlsym(h, "NvMOT_Process") &&
                      dlsym(h, "NvMOT_Query") && dlsym(h, "NvMOT_RemoveStreams") &&
                      dlsym(h, "NvMOT_RetrieveMiscData") && dlsym(h, "NvMOT_UpdateParams"),
                  "dlsym all NvMOT_*");
            dlclose(h);
        }
    }
#endif

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_nvdcf: all checks passed\n");
    return 0;
}
