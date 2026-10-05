// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// NvMOT NvDCF-class visual tracker (#195). MOSSE/NCC + color/HOG on a patch,
// Kalman motion, Hungarian on combined score. HIP crop+NCC when available.
// Public DS semantics (gst-nvtracker NvDCF): correlation response + bbox
// proximity. Not a port of libnvds_nvmultiobjecttracker.so.
// ll-lib-file=libnvds_nvdcf.so. Existing IOU remains nvtracker default.
#include "../mot_common.h"
#include "dcf.h"
#include "dcf_hip.h"
#include "sv3dt.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
enum class St { Tentative, Confirmed, Lost };
struct Track {
    uint64_t id = 0;
    NvMOTClassId classId = 0;
    MotKalman kf{};
    float confidence = 0.f;
    uint32_t age = 0;
    uint32_t hits = 0;
    uint32_t lostAge = 0;
    int lastDet = -1;
    St state = St::Tentative;
    DcfFilter filt{};
};
struct StreamState {
    uint64_t nextId = 1;
    std::unordered_map<uint64_t, Track> tracks;
};
struct Ctx {
    float minIou = 0.1f;
    float minVisual = 0.35f;
    float minOverall = 0.f;
    float wIou = 0.35f;
    float wVis = 0.40f;
    float wDcf = 0.15f;
    float wHog = 0.10f;
    float filterLr = 0.075f;
    float gaussianSigma = 2.0f;
    float padScale = 1.0f;
    float minDetConf = 0.f;
    float minIouDiff4New = 0.5f;
    uint32_t maxShadowTrackingAge = 30;
    uint32_t probationAge = 1;
    uint32_t maxTargets = 150;
    int useColor = 1;
    int useHog = 1;
    int featureLevel = 3; /* 3/0/other: detector box. 1/2 crop, 4/5 expand. */
    int useHip = 0;
    uint32_t gpuId = 0;
    Sv3dt *sv3dt = nullptr;
    std::unordered_map<NvMOTStreamId, StreamState> streams;
    /* mainstream change (#468): persisted cross-view id for (stream, local id). */
    std::map<std::pair<uint32_t, uint64_t>, uint64_t> fused_id;
    uint64_t next_fused = 1;
};

void parseKV(Ctx *c, const char *key, float v)
{
    if (!strcmp(key, "matchingThreshold") || !strcmp(key, "minMatchingScore4Iou"))
        c->minIou = v;
    else if (!strcmp(key, "minMatchingScore4Visual") ||
             !strcmp(key, "minMatchingScore4ReidSimilarity"))
        c->minVisual = v;
    else if (!strcmp(key, "minMatchingScore4Overall"))
        c->minOverall = v;
    else if (!strcmp(key, "matchingScoreWeight4Iou"))
        c->wIou = v;
    else if (!strcmp(key, "matchingScoreWeight4Visual") ||
             !strcmp(key, "matchingScoreWeight4ReidSimilarity"))
        c->wVis = v;
    else if (!strcmp(key, "matchingScoreWeight4Dcf") || !strcmp(key, "matchingScoreWeight4Ncc"))
        c->wDcf = v;
    else if (!strcmp(key, "matchingScoreWeight4Hog"))
        c->wHog = v;
    else if (!strcmp(key, "filterLr"))
        c->filterLr = v;
    else if (!strcmp(key, "gaussianSigma"))
        c->gaussianSigma = v;
    else if (!strcmp(key, "searchRegionPaddingScale"))
        c->padScale = v;
    else if (!strcmp(key, "minDetectorConfidence"))
        c->minDetConf = v;
    else if (!strcmp(key, "minIouDiff4NewTarget"))
        c->minIouDiff4New = v;
    else if (!strcmp(key, "maxShadowTrackingAge"))
        c->maxShadowTrackingAge = (uint32_t)v;
    else if (!strcmp(key, "probationAge"))
        c->probationAge = (uint32_t)v;
    else if (!strcmp(key, "maxTargetsPerStream"))
        c->maxTargets = (uint32_t)v;
    else if (!strcmp(key, "useColorNames"))
        c->useColor = v != 0.f;
    else if (!strcmp(key, "useHog"))
        c->useHog = v != 0.f;
    else if (!strcmp(key, "featureImgSizeLevel"))
        c->featureLevel = (int)v; /* source window; MOSSE grid stays DCF_FEAT. */
}

/* Level selects the rect resampled into the 32x32 patch. 3/0/other leave the
 * detector box alone (today's full-box extract). 4 and 5 clip to the frame. */
NvMOTRect feature_window(const NvMOTRect &bb, int level, int fw, int fh)
{
    NvMOTRect r = bb;
    if (!(bb.width > 0.f) || !(bb.height > 0.f))
        return r;
    if (level == 1) {
        r.x = bb.x + 0.25f * bb.width;
        r.y = bb.y + 0.25f * bb.height;
        r.width = 0.5f * bb.width;
        r.height = 0.5f * bb.height;
    }
    else if (level == 2) {
        r.x = bb.x + 0.125f * bb.width;
        r.y = bb.y + 0.125f * bb.height;
        r.width = 0.75f * bb.width;
        r.height = 0.75f * bb.height;
    }
    else if (level == 4) {
        r.x = bb.x - 0.25f * bb.width;
        r.y = bb.y - 0.25f * bb.height;
        r.width = 1.5f * bb.width;
        r.height = 1.5f * bb.height;
    }
    else if (level == 5) {
        r.x = bb.x - 0.5f * bb.width;
        r.y = bb.y - 0.5f * bb.height;
        r.width = 2.f * bb.width;
        r.height = 2.f * bb.height;
    }
    else
        return bb;
    if (fw > 0 && fh > 0) {
        float x1 = r.x + r.width;
        float y1 = r.y + r.height;
        if (r.x < 0.f)
            r.x = 0.f;
        if (r.y < 0.f)
            r.y = 0.f;
        if (x1 > (float)fw)
            x1 = (float)fw;
        if (y1 > (float)fh)
            y1 = (float)fh;
        r.width = x1 > r.x ? x1 - r.x : 0.f;
        r.height = y1 > r.y ? y1 - r.y : 0.f;
    }
    return r;
}

void trim(char *s)
{
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
        *--e = 0;
    char *p = s;
    while (*p == ' ' || *p == '\t')
        p++;
    if (p != s)
        memmove(s, p, strlen(p) + 1);
}

void parseLine(Ctx *c, const char *line)
{
    while (*line == ' ' || *line == '\t')
        line++;
    if (!*line || *line == '#' || *line == '%')
        return;
    char key[128], rest[512];
    if (sscanf(line, " %127[^:= \t]%*[: = \t]%511[^\n#]", key, rest) != 2)
        return;
    trim(rest);
    if (!rest[0])
        return;
    float v;
    if (sscanf(rest, "%f", &v) == 1)
        parseKV(c, key, v);
}

void parseBlob(Ctx *c, const char *text)
{
    if (!text)
        return;
    size_t pos = 0;
    std::string s(text);
    while (pos < s.size()) {
        size_t eol = s.find('\n', pos);
        std::string line = s.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? s.size() : eol + 1;
        parseLine(c, line.c_str());
    }
}

void parseFile(Ctx *c, const char *path)
{
    if (!path)
        return;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[512];
    std::string acc;
    while (fgets(line, sizeof line, f))
        acc += line;
    fclose(f);
    parseBlob(c, acc.c_str());
}

void hungarian_min(const std::vector<std::vector<float>> &cost, std::vector<int> *t2d)
{
    const int T = (int)cost.size();
    const int D = T ? (int)cost[0].size() : 0;
    t2d->assign(T, -1);
    if (!T || !D)
        return;
    const float INF = 1e6f;
    int n = std::max(T, D);
    std::vector<std::vector<float>> a(n, std::vector<float>(n, 1e3f));
    for (int i = 0; i < T; i++)
        for (int j = 0; j < D; j++)
            a[i][j] = cost[i][j];
    std::vector<float> u(n + 1, 0), v(n + 1, 0);
    std::vector<int> p(n + 1, 0), way(n + 1, 0);
    for (int i = 1; i <= n; i++) {
        p[0] = i;
        int j0 = 0;
        std::vector<float> minv(n + 1, INF);
        std::vector<char> used(n + 1, 0);
        do {
            used[j0] = 1;
            int i0 = p[j0], j1 = 0;
            float delta = INF;
            for (int j = 1; j <= n; j++) {
                if (used[j])
                    continue;
                float cur = a[i0 - 1][j - 1] - u[i0] - v[j];
                if (cur < minv[j]) {
                    minv[j] = cur;
                    way[j] = j0;
                }
                if (minv[j] < delta) {
                    delta = minv[j];
                    j1 = j;
                }
            }
            for (int j = 0; j <= n; j++) {
                if (used[j]) {
                    u[p[j]] += delta;
                    v[j] -= delta;
                }
                else
                    minv[j] -= delta;
            }
            j0 = j1;
        } while (p[j0] != 0);
        do {
            int j1 = way[j0];
            p[j0] = p[j1];
            j0 = j1;
        } while (j0);
    }
    for (int j = 1; j <= n; j++) {
        int i = p[j];
        if (i >= 1 && i <= T && j <= D)
            (*t2d)[i - 1] = j - 1;
    }
}

const NvBufSurfaceParams *frame_buf(const NvMOTFrame *frame)
{
    if (!frame || !frame->numBuffers || !frame->bufferList || !frame->bufferList[0])
        return nullptr;
    return frame->bufferList[0];
}

const uint8_t *rgba_for_hip(const NvBufSurfaceParams *p, int *pitch, int *is_dev)
{
    *is_dev = 0;
    if (!p)
        return nullptr;
    if (p->colorFormat != NVBUF_COLOR_FORMAT_RGBA && p->colorFormat != NVBUF_COLOR_FORMAT_RGBx)
        return nullptr;
    *pitch = p->planeParams.pitch[0] ? (int)p->planeParams.pitch[0] : (int)p->pitch;
    if (*pitch <= 0)
        *pitch = (int)p->width * 4;
    /* CUDA_DEVICE: mappedAddr.cudaPtr, or dataPtr that HIP reports as device. */
    if (p->mappedAddr.cudaPtr) {
        *is_dev = 1;
        return static_cast<const uint8_t *>(p->mappedAddr.cudaPtr);
    }
    if (p->dataPtr && nvdcf_hip_ptr_is_device(p->dataPtr)) {
        *is_dev = 1;
        return static_cast<const uint8_t *>(p->dataPtr);
    }
    if (p->mappedAddr.addr[0])
        return static_cast<const uint8_t *>(p->mappedAddr.addr[0]);
    return static_cast<const uint8_t *>(p->dataPtr);
}

float visual_score(const Ctx *c, const Track &t, const DcfAppearance &det, float ncc_hip)
{
    float vis = 0.f;
    if (c->useColor)
        vis += c->wVis * dcf_color_sim(t.filt.tmpl, det);
    if (c->useHog)
        vis += c->wHog * dcf_hog_sim(t.filt.tmpl, det);
    float ncc = ncc_hip;
    if (ncc < 0.f)
        ncc = dcf_ncc(t.filt.tmpl.gray, det.gray, DCF_FEAT * DCF_FEAT);
    float peak = dcf_peak_response(t.filt, det);
    float dcfv = ncc;
    if (peak > dcfv)
        dcfv = peak;
    vis += c->wDcf * dcfv;
    return vis;
}

void emit(NvMOTTrackedObjList *out, const NvMOTFrame *frame, StreamState *s, Ctx *c)
{
    uint32_t n = 0;
    const double fusion = c->sv3dt ? sv3dt_fusion_distance(c->sv3dt) : -1.0;
    const bool fuse = fusion >= 0.0;
    std::vector<uint64_t> ids;
    ids.reserve(s->tracks.size());
    for (auto &kv : s->tracks)
        ids.push_back(kv.first);
    std::sort(ids.begin(), ids.end());
    for (uint64_t id : ids) {
        Track &t = s->tracks[id];
        if (t.lostAge > c->maxShadowTrackingAge) {
            s->tracks.erase(id);
            continue;
        }
        if (n < out->numAllocated) {
            NvMOTTrackedObj &o = out->list[n++];
            NvMOTMask mask = o.mask;
            NvDsObjReid reid = o.reid;
            NvDsObjConvexHull hull = o.convexHull;
            const NvMOTRect rect = t.kf.rect();
            o.classId = t.classId;
            o.trackingId = t.id;
            if (fuse) {
                auto it = c->fused_id.find({frame->streamID, t.id});
                if (it != c->fused_id.end())
                    o.trackingId = it->second;
                else
                    o.trackingId = ((uint64_t)frame->streamID + 1ull) * 100000ull + t.id;
            }
            o.bbox = rect;
            o.confidence = t.confidence;
            o.age = t.age;
            o.associatedObjectIn = (t.lastDet >= 0) ? &frame->objectsIn.list[t.lastDet] : nullptr;
            o.reid = reid;
            o.visibility = 1.f;
            o.convexHull = hull;
            o.mask = mask;
            /* Slots are reused across frames. xLen > 0 is the only 3D flag. */
            o.bbox3DWorld.xLen = 0.f;
            if (fuse && c->sv3dt) {
                double wx = 0, wy = 0;
                if (sv3dt_project(c->sv3dt, frame->streamID, rect.x, rect.y, rect.width, rect.height,
                                  &wx, &wy)) {
                    o.ptImgFeet[0] = rect.x + 0.5f * rect.width;
                    o.ptImgFeet[1] = rect.y + rect.height;
                    o.ptWorldFeet[0] = (float)wx;
                    o.ptWorldFeet[1] = (float)wy;
                    o.bbox3DWorld.xCentre = (float)wx;
                    o.bbox3DWorld.yCentre = (float)wy;
                    o.bbox3DWorld.zCentre = 0.f;
                    o.bbox3DWorld.xLen = 1.f;
                    o.bbox3DWorld.yLen = 1.f;
                    o.bbox3DWorld.zLen = 1.f;
                }
            }
        }
    }
    out->numFilled = n;
}

/* mainstream change (#468): one global id for confirmed people whose ground
 * feet are within maxPeerToPredDistance4Fusion. Absent key leaves local ids. */
void fuse_mv3dt(Ctx *c, NvMOTProcessParams *pParams)
{
    if (!c->sv3dt || !pParams)
        return;
    const double maxd = sv3dt_fusion_distance(c->sv3dt);
    if (!(maxd >= 0.0))
        return;
    struct Item {
        uint32_t stream;
        uint64_t local;
        int cls;
        double x, y;
        int parent;
    };
    std::vector<Item> items;
    for (uint32_t f = 0; f < pParams->numFrames; ++f) {
        NvMOTFrame *frame = &pParams->frameList[f];
        StreamState &s = c->streams[frame->streamID];
        for (auto &kv : s.tracks) {
            const Track &t = kv.second;
            if (t.state != St::Confirmed)
                continue;
            const NvMOTRect rect = t.kf.rect();
            double wx = 0, wy = 0;
            if (!sv3dt_project(c->sv3dt, frame->streamID, rect.x, rect.y, rect.width, rect.height,
                               &wx, &wy))
                continue;
            Item item;
            item.stream = frame->streamID;
            item.local = t.id;
            item.cls = (int)t.classId;
            item.x = wx;
            item.y = wy;
            item.parent = (int)items.size();
            items.push_back(item);
        }
    }
    auto find = [&](int i) {
        while (items[i].parent != i) {
            items[i].parent = items[items[i].parent].parent;
            i = items[i].parent;
        }
        return i;
    };
    const double max2 = maxd * maxd;
    for (size_t i = 0; i < items.size(); ++i) {
        for (size_t j = i + 1; j < items.size(); ++j) {
            if (items[i].cls != items[j].cls)
                continue;
            const double dx = items[i].x - items[j].x;
            const double dy = items[i].y - items[j].y;
            if (dx * dx + dy * dy > max2)
                continue;
            const int a = find((int)i);
            const int b = find((int)j);
            if (a != b)
                items[b].parent = a;
        }
    }
    std::map<int, std::vector<int>> comp;
    for (int i = 0; i < (int)items.size(); ++i)
        comp[find(i)].push_back(i);
    for (auto &group : comp) {
        uint64_t gid = 0;
        bool have = false;
        for (int idx : group.second) {
            auto it = c->fused_id.find({items[idx].stream, items[idx].local});
            if (it == c->fused_id.end())
                continue;
            gid = have ? std::min(gid, it->second) : it->second;
            have = true;
        }
        if (!have)
            gid = c->next_fused++;
        for (int idx : group.second)
            c->fused_id[{items[idx].stream, items[idx].local}] = gid;
    }
}
}  // namespace

NvMOTStatus NvMOT_Init(NvMOTConfig *pConfigIn, NvMOTContextHandle *pContextHandle,
                       NvMOTConfigResponse *pConfigResponse)
{
    if (!pConfigIn || !pContextHandle)
        return NvMOTStatus_Error;
    Ctx *c = new Ctx();
    if (pConfigIn->customConfigFilePath)
        parseFile(c, pConfigIn->customConfigFilePath);
    if (!sv3dt_open(pConfigIn->customConfigFilePath, &c->sv3dt)) {
        delete c;
        return NvMOTStatus_Error;
    }
    c->gpuId = pConfigIn->miscConfig.gpuId;
    nvdcf_hip_set_gpu((int)c->gpuId);
    /* CPU-only computeConfig must not enable HIP (cpu-ci / CPU tests). */
    c->useHip = nvdcf_hip_available() && ((pConfigIn->computeConfig & NVMOTCOMP_GPU) != 0 ||
                                          pConfigIn->computeConfig == NVMOTCOMP_ANY ||
                                          pConfigIn->computeConfig == NVMOTCOMP_DEFAULT);
    *pContextHandle = reinterpret_cast<NvMOTContextHandle>(c);
    if (pConfigResponse) {
        NvMOTConfigResponse r{};
        r.summaryStatus = r.computeStatus = r.transformBatchStatus = r.miscConfigStatus =
            r.customConfigStatus = NvMOTConfigStatus_OK;
        if (!(pConfigIn->computeConfig & (NVMOTCOMP_CPU | NVMOTCOMP_GPU | NVMOTCOMP_ANY))) {
            r.computeStatus = NvMOTConfigStatus_Unsupported;
            r.summaryStatus = NvMOTConfigStatus_Unsupported;
        }
        *pConfigResponse = r;
    }
    return NvMOTStatus_OK;
}

void NvMOT_DeInit(NvMOTContextHandle h)
{
    Ctx *c = reinterpret_cast<Ctx *>(h);
    if (!c)
        return;
    sv3dt_close(c->sv3dt);
    c->sv3dt = nullptr;
    delete c;
}

NvMOTStatus NvMOT_Process(NvMOTContextHandle h, NvMOTProcessParams *pParams,
                          NvMOTTrackedObjBatch *pTrackedObjectsBatch)
{
    Ctx *c = reinterpret_cast<Ctx *>(h);
    if (!c || !pParams || !pTrackedObjectsBatch)
        return NvMOTStatus_Error;
    for (uint32_t f = 0; f < pParams->numFrames; ++f) {
        NvMOTFrame *frame = &pParams->frameList[f];
        StreamState &s = c->streams[frame->streamID];
        auto &out = pTrackedObjectsBatch->list[f];
        out.streamID = frame->streamID;
        out.frameNum = frame->frameNum;
        if (frame->reset) {
            s.tracks.clear();
            out.numFilled = 0;
            continue;
        }
        std::vector<uint64_t> ids;
        std::vector<NvMOTRect> trects;
        for (auto &kv : s.tracks) {
            kv.second.kf.predict();
            kv.second.lastDet = -1;
            ids.push_back(kv.first);
            trects.push_back(kv.second.kf.rect());
        }
        std::vector<int> didx;
        std::vector<NvMOTRect> drects;
        for (uint32_t d = 0; d < frame->objectsIn.numFilled; ++d) {
            const NvMOTObjToTrack &o = frame->objectsIn.list[d];
            if (!o.doTracking || o.confidence < c->minDetConf)
                continue;
            drects.push_back(o.bbox);
            didx.push_back((int)d);
        }
        const NvBufSurfaceParams *bp = frame_buf(frame);
        int fw = bp ? (int)bp->width : 0;
        int fh = bp ? (int)bp->height : 0;
        std::vector<uint8_t> host_copy;
        NvBufSurfaceParams host_params{};
        NvBufSurfaceParams *host_slot = nullptr;
        NvMOTFrame pix_storage{};
        const NvMOTFrame *pix = frame;
        if (bp) {
            const void *cpu = bp->mappedAddr.addr[0] ? bp->mappedAddr.addr[0] : bp->dataPtr;
            if (cpu && nvdcf_hip_ptr_is_device(cpu)) {
                int pitch =
                    bp->planeParams.pitch[0] ? (int)bp->planeParams.pitch[0] : (int)bp->pitch;
                if (pitch <= 0)
                    pitch = (int)bp->width * 4;
                size_t nbytes = (size_t)pitch * (size_t)bp->height;
                host_copy.resize(nbytes);
                pix_storage = *frame;
                pix_storage.bufferList = nullptr;
                pix_storage.numBuffers = 0;
                pix = &pix_storage;
                if (nbytes && nvdcf_hip_d2h(cpu, host_copy.data(), nbytes)) {
                    host_params = *bp;
                    host_params.dataPtr = host_copy.data();
                    std::memset(&host_params.mappedAddr, 0, sizeof host_params.mappedAddr);
                    host_slot = &host_params;
                    pix_storage.numBuffers = 1;
                    pix_storage.bufferList = &host_slot;
                }
            }
        }
        std::vector<NvMOTRect> frects(drects.size());
        for (size_t j = 0; j < drects.size(); ++j)
            frects[j] = feature_window(drects[j], c->featureLevel, fw, fh);
        std::vector<DcfAppearance> dfeat(drects.size());
        std::vector<char> dvalid(drects.size(), 0);
        bool any_feat = false;
        for (size_t j = 0; j < drects.size(); ++j) {
            if (dcf_extract(pix, frects[j], &dfeat[j])) {
                dvalid[j] = 1;
                any_feat = true;
            }
        }
        std::vector<float> hip_ncc;
        if (c->useHip && any_feat && !ids.empty() && !drects.empty()) {
            int pitch = 0, is_dev = 0;
            const uint8_t *rgba = rgba_for_hip(bp, &pitch, &is_dev);
            if (rgba && bp) {
                std::vector<float> boxes(drects.size() * 4);
                for (size_t j = 0; j < drects.size(); ++j) {
                    boxes[j * 4 + 0] = frects[j].x;
                    boxes[j * 4 + 1] = frects[j].y;
                    boxes[j * 4 + 2] = frects[j].width;
                    boxes[j * 4 + 3] = frects[j].height;
                }
                std::vector<float> crops(drects.size() * DCF_FEAT * DCF_FEAT);
                if (nvdcf_hip_crop_gray(rgba, pitch, (int)bp->width, (int)bp->height, is_dev,
                                        boxes.data(), (int)drects.size(), DCF_FEAT, crops.data())) {
                    std::vector<float> tmpls(ids.size() * DCF_FEAT * DCF_FEAT);
                    for (size_t i = 0; i < ids.size(); ++i)
                        memcpy(tmpls.data() + i * DCF_FEAT * DCF_FEAT,
                               s.tracks[ids[i]].filt.tmpl.gray,
                               sizeof(float) * DCF_FEAT * DCF_FEAT);
                    hip_ncc.assign(ids.size() * drects.size(), 0.f);
                    if (!nvdcf_hip_ncc(tmpls.data(), (int)ids.size(), crops.data(),
                                       (int)drects.size(), DCF_FEAT, hip_ncc.data()))
                        hip_ncc.clear();
                }
            }
        }
        bool any_gal = false;
        for (uint64_t id : ids)
            if (s.tracks[id].filt.inited)
                any_gal = true;
        std::vector<int> assign;
        std::vector<char> detUsed(drects.size(), 0);
        if (any_feat && any_gal && !ids.empty() && !drects.empty()) {
            std::vector<std::vector<float>> cost(ids.size(),
                                                 std::vector<float>(drects.size(), 1e3f));
            for (size_t i = 0; i < ids.size(); ++i) {
                Track &t = s.tracks[ids[i]];
                for (size_t j = 0; j < drects.size(); ++j) {
                    const NvMOTObjToTrack &o = frame->objectsIn.list[didx[j]];
                    if (o.classId != t.classId)
                        continue;
                    float iou = mot_iou(trects[i], drects[j]);
                    float ncc_h = -1.f;
                    if (!hip_ncc.empty())
                        ncc_h = hip_ncc[i * drects.size() + j];
                    float vis = 0.f;
                    if (dvalid[j])
                        vis = visual_score(c, t, dfeat[j], ncc_h);
                    float score = c->wIou * iou + vis;
                    bool ok = score >= c->minOverall;
                    if (iou < c->minIou && vis < c->minVisual)
                        ok = false;
                    if (ok)
                        cost[i][j] = 1.f - score;
                }
            }
            hungarian_min(cost, &assign);
            for (size_t i = 0; i < ids.size(); ++i) {
                int a = assign[i];
                if (a < 0 || cost[i][a] >= 100.f)
                    assign[i] = -1;
            }
        }
        else {
            mot_hungarian_iou(trects, drects, c->minIou > 0.f ? c->minIou : 0.3f, &assign);
            for (size_t i = 0; i < ids.size(); ++i) {
                int a = assign[i];
                if (a >= 0 && frame->objectsIn.list[didx[a]].classId != s.tracks[ids[i]].classId)
                    assign[i] = -1;
            }
        }
        for (size_t i = 0; i < ids.size(); ++i) {
            Track &t = s.tracks[ids[i]];
            int a = i < assign.size() ? assign[i] : -1;
            if (a >= 0) {
                const NvMOTObjToTrack &o = frame->objectsIn.list[didx[a]];
                t.kf.update(o.bbox);
                t.confidence = o.confidence;
                t.hits++;
                t.age++;
                t.lostAge = 0;
                t.lastDet = didx[a];
                if (t.hits >= c->probationAge)
                    t.state = St::Confirmed;
                detUsed[a] = 1;
                if (dvalid[a])
                    dcf_filter_update(&t.filt, dfeat[a], c->filterLr, c->gaussianSigma);
            }
            else {
                float conf = 0.f;
                NvMOTRect loc = t.kf.rect();
                if (t.filt.inited &&
                    dcf_localize(t.filt, pix, t.kf.rect(), c->padScale, &loc, &conf) &&
                    conf >= c->minVisual) {
                    t.kf.update(loc);
                    t.confidence = conf;
                    t.age++;
                    t.lastDet = -1;
                }
                else {
                    t.lostAge++;
                    t.state = St::Lost;
                }
            }
        }
        for (size_t j = 0; j < drects.size(); ++j) {
            if (detUsed[j])
                continue;
            const NvMOTObjToTrack &o = frame->objectsIn.list[didx[j]];
            bool too_close = false;
            for (auto &kv : s.tracks) {
                if (mot_iou(kv.second.kf.rect(), o.bbox) > c->minIouDiff4New) {
                    too_close = true;
                    break;
                }
            }
            if (too_close)
                continue;
            if (s.tracks.size() >= c->maxTargets)
                continue;
            Track t{};
            t.id = s.nextId++;
            t.classId = o.classId;
            t.kf.init(o.bbox);
            t.confidence = o.confidence;
            t.age = t.hits = 1;
            t.lastDet = didx[j];
            t.state = (c->probationAge <= 1) ? St::Confirmed : St::Tentative;
            if (dvalid[j])
                dcf_filter_init(&t.filt, dfeat[j], c->gaussianSigma);
            s.tracks[t.id] = t;
        }
        if (c->sv3dt) {
            int pix_pitch = 0, pix_w = 0, pix_h = 0, pix_fmt = -1;
            const uint8_t *pixels = nullptr;
            if (host_slot && !host_copy.empty()) {
                pixels = host_copy.data();
                pix_pitch = host_params.planeParams.pitch[0] ? (int)host_params.planeParams.pitch[0]
                                                             : (int)host_params.pitch;
                pix_w = (int)host_params.width;
                pix_h = (int)host_params.height;
                pix_fmt = (int)host_params.colorFormat;
            }
            else if (bp) {
                const void *cpu = bp->mappedAddr.addr[0] ? bp->mappedAddr.addr[0] : bp->dataPtr;
                if (cpu && !nvdcf_hip_ptr_is_device(cpu) && dcf_surface_host_readable(bp)) {
                    pixels = static_cast<const uint8_t *>(cpu);
                    pix_pitch = bp->planeParams.pitch[0] ? (int)bp->planeParams.pitch[0]
                                                         : (int)bp->pitch;
                    pix_w = (int)bp->width;
                    pix_h = (int)bp->height;
                    pix_fmt = (int)bp->colorFormat;
                }
            }
            std::vector<Sv3dtTarget> targets;
            targets.reserve(s.tracks.size());
            for (auto &kv : s.tracks) {
                const Track &t = kv.second;
                const NvMOTRect r = t.kf.rect();
                Sv3dtTarget one{};
                one.id = t.id;
                one.class_id = (int)t.classId;
                one.x = r.x;
                one.y = r.y;
                one.w = r.width;
                one.h = r.height;
                one.confidence = t.confidence;
                one.confirmed = t.state == St::Confirmed;
                targets.push_back(one);
            }
            sv3dt_observe(c->sv3dt, (uint32_t)frame->streamID, (uint32_t)frame->frameNum, pixels,
                          pix_pitch, pix_w, pix_h, pix_fmt, targets.data(), (int)targets.size());
        }
    }
    fuse_mv3dt(c, pParams);
    for (uint32_t f = 0; f < pParams->numFrames; ++f) {
        NvMOTFrame *frame = &pParams->frameList[f];
        StreamState &s = c->streams[frame->streamID];
        emit(&pTrackedObjectsBatch->list[f], frame, &s, c);
    }
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_RetrieveMiscData(NvMOTContextHandle, NvMOTProcessParams *,
                                   NvMOTTrackerMiscData *p)
{
    if (!p)
        return NvMOTStatus_Error;
    memset(p, 0, sizeof *p);
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_Query(uint16_t, char *, NvMOTQuery *q)
{
    if (!q)
        return NvMOTStatus_Error;
    memset(q, 0, sizeof *q);
    q->computeConfig = NVMOTCOMP_CPU;
    if (nvdcf_hip_available())
        q->computeConfig = (NvMOTCompute)(NVMOTCOMP_CPU | NVMOTCOMP_GPU);
    q->numTransforms = 1;
    q->colorFormats[0] = NVBUF_COLOR_FORMAT_RGBA;
    q->memType = NVBUF_MEM_DEFAULT;
    q->maxTargetsPerStream = 150;
    q->maxShadowTrackingAge = 30;
    q->batchMode = NvMOTBatchMode_Batch;
    q->supportPastFrame = false;
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_RemoveStreams(NvMOTContextHandle h, NvMOTStreamId mask)
{
    Ctx *c = reinterpret_cast<Ctx *>(h);
    if (!c)
        return NvMOTStatus_Error;
    for (auto it = c->streams.begin(); it != c->streams.end();)
        if ((it->first & mask) == mask)
            it = c->streams.erase(it);
        else
            ++it;
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_UpdateParams(NvMOTContextHandle h, const std::string &configStr)
{
    Ctx *c = reinterpret_cast<Ctx *>(h);
    if (!c)
        return NvMOTStatus_Error;
    parseBlob(c, configStr.c_str());
    return NvMOTStatus_OK;
}
