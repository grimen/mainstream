// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// NvMOT MaskTracker-class associator. Instance-mask IoU + bbox IoU.
// Consumes NvOSD_MaskParams / NvDsInferSegmentationMeta / MaskTrackerMask
// via NvMOTObjToTrack.pPreservedData (gst-nvtracker stores NvDsObjectMeta*).
// Not a port of closed libnvds_nvmultiobjecttracker.so.
// mainstream change: when MASKTRACKER_SAM2_*_ONNX is set, also run the
// pinned open SAM2 image, memory, and mask-decoder graphs and attach that mask.
// CPU path required; HIP pairwise mask IoU when computeConfig allows.
// ll-lib-file=libnvds_masktracker.so. Existing IOU remains nvtracker default.
#include "../mot_common.h"
#include "mask.h"
#include "mask_hip.h"
#include "sam2_open.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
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
    float confidence = 1.f;
    uint32_t age = 0;
    uint32_t hits = 0;
    uint32_t lostAge = 0;
    int lastDet = -1;
    St state = St::Tentative;
    float canon[MASKTRACKER_FEAT * MASKTRACKER_FEAT]{};
    int hasCanon = 0;
};
struct StreamState {
    uint64_t nextId = 1;
    std::unordered_map<uint64_t, Track> tracks;
};
struct Ctx {
    float minIou = 0.0f;
    float minMask = 0.25f;
    float minOverall = 0.f;
    float wIou = 0.3f;
    float wMask = 0.7f;
    float matchingThreshold = 0.3f;
    float minDetConf = 0.f;
    float minIouDiff4New = 0.5f;
    uint32_t maxShadowTrackingAge = 30;
    uint32_t probationAge = 1;
    uint32_t maxTargets = 150;
    int checkClass = 1;
    int useHip = 0;
    uint32_t gpuId = 0;
    std::unordered_map<NvMOTStreamId, StreamState> streams;
};

bool parseKV(Ctx *c, const char *key, float v)
{
    if (!std::isfinite(v))
        return false;
    const bool unit =
        !strcmp(key, "matchingThreshold") || !strcmp(key, "minMatchingScore4Iou") ||
        !strcmp(key, "minMatchingScore4Mask") ||
        !strcmp(key, "minMatchingScore4VisualSimilarity") ||
        !strcmp(key, "minMatchingScore4Visual") || !strcmp(key, "minMatchingScore4Overall") ||
        !strcmp(key, "matchingScoreWeight4Iou") || !strcmp(key, "matchingScoreWeight4Mask") ||
        !strcmp(key, "matchingScoreWeight4VisualSimilarity") ||
        !strcmp(key, "matchingScoreWeight4Visual") || !strcmp(key, "minDetectorConfidence") ||
        !strcmp(key, "minIouDiff4NewTarget");
    const bool count = !strcmp(key, "maxShadowTrackingAge") || !strcmp(key, "probationAge") ||
                       !strcmp(key, "maxTargetsPerStream");
    if ((unit && (v < 0.f || v > 1.f)) ||
        (count && (v < (!strcmp(key, "maxShadowTrackingAge") ? 0.f : 1.f) || v > 100000.f ||
                   std::floor(v) != v)) ||
        (!strcmp(key, "checkClassMatch") && v != 0.f && v != 1.f))
        return false;
    if (!strcmp(key, "matchingThreshold"))
        c->matchingThreshold = v;
    else if (!strcmp(key, "minMatchingScore4Iou"))
        c->minIou = v;
    else if (!strcmp(key, "minMatchingScore4Mask") ||
             !strcmp(key, "minMatchingScore4VisualSimilarity") ||
             !strcmp(key, "minMatchingScore4Visual"))
        c->minMask = v;
    else if (!strcmp(key, "minMatchingScore4Overall"))
        c->minOverall = v;
    else if (!strcmp(key, "matchingScoreWeight4Iou"))
        c->wIou = v;
    else if (!strcmp(key, "matchingScoreWeight4Mask") ||
             !strcmp(key, "matchingScoreWeight4VisualSimilarity") ||
             !strcmp(key, "matchingScoreWeight4Visual"))
        c->wMask = v;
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
    else if (!strcmp(key, "checkClassMatch"))
        c->checkClass = v != 0.f;
    else if (!strcmp(key, "segmenterType"))
        return v == 0.f;
    else
        return false;
    return true;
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

bool known_heading(const char *line)
{
    std::string heading(line);
    while (!heading.empty() &&
           (heading.back() == ' ' || heading.back() == '\t' || heading.back() == '\r'))
        heading.pop_back();
    return heading == "BaseConfig:" || heading == "TargetManagement:" ||
           heading == "DataAssociator:" || heading == "Segmenter:";
}

bool parseLine(Ctx *c, const char *line)
{
    while (*line == ' ' || *line == '\t')
        line++;
    if (!*line || *line == '#' || *line == '%')
        return true;
    char key[128], rest[512];
    if (sscanf(line, " %127[^:= \t]%*[: = \t]%511[^\n#]", key, rest) != 2)
        return known_heading(line);
    trim(rest);
    /* mainstream change: a CRLF heading leaves only "\r" after the colon. */
    if (!rest[0])
        return known_heading(line);
    char *end = nullptr;
    errno = 0;
    float v = strtof(rest, &end);
    if (end == rest || errno == ERANGE || *end)
        return false;
    return parseKV(c, key, v);
}

bool parseBlob(Ctx *c, const char *text)
{
    if (!text)
        return true;
    size_t pos = 0;
    std::string s(text);
    while (pos < s.size()) {
        size_t eol = s.find('\n', pos);
        std::string line = s.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? s.size() : eol + 1;
        if (!parseLine(c, line.c_str()))
            return false;
    }
    float combined = c->wIou + c->wMask;
    return combined > 0.f && combined <= 1.f + 0.000001f;
}

bool parseFile(Ctx *c, const char *path)
{
    if (!path)
        return true;
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    char line[512];
    std::string acc;
    while (fgets(line, sizeof line, f))
        acc += line;
    fclose(f);
    return parseBlob(c, acc.c_str());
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

bool emit(NvMOTTrackedObjList *out, const NvMOTFrame *frame, StreamState *s, uint32_t maxShadow)
{
    uint32_t n = 0;
    std::vector<uint64_t> ids;
    ids.reserve(s->tracks.size());
    for (auto &kv : s->tracks)
        ids.push_back(kv.first);
    std::sort(ids.begin(), ids.end());
    for (uint64_t id : ids) {
        Track &t = s->tracks[id];
        if (t.lostAge > maxShadow) {
            s->tracks.erase(id);
            continue;
        }
        if (n < out->numAllocated) {
            NvMOTTrackedObj &o = out->list[n++];
            NvMOTMask mask = o.mask;
            NvDsObjReid reid = o.reid;
            NvDsObjConvexHull hull = o.convexHull;
            o.classId = t.classId;
            o.trackingId = t.id;
            o.bbox = t.kf.rect();
            o.confidence = 1.f;
            o.age = t.age;
            o.associatedObjectIn = (t.lastDet >= 0) ? &frame->objectsIn.list[t.lastDet] : nullptr;
            o.reid = reid;
            o.visibility = 1.f;
            o.convexHull = hull;
            o.mask = mask;
            if (sam2_open_active()) {
                uint32_t mw = 0;
                uint32_t mh = 0;
                if (!o.mask.data ||
                    sam2_open_segment(o.bbox.x, o.bbox.y, o.bbox.width, o.bbox.height, o.mask.data,
                                      o.mask.allocatedSize, &mw, &mh) != 0)
                    return false;
                o.mask.width = mw;
                o.mask.height = mh;
            }
        }
    }
    out->numFilled = n;
    return true;
}
}  // namespace

NvMOTStatus NvMOT_Init(NvMOTConfig *pConfigIn, NvMOTContextHandle *pContextHandle,
                       NvMOTConfigResponse *pConfigResponse)
{
    if (!pConfigIn || !pContextHandle)
        return NvMOTStatus_Error;
    Ctx *c = new Ctx();
    if (sam2_open_prepare() < 0) {
        delete c;
        return NvMOTStatus_Error;
    }
    if (pConfigIn->customConfigFilePath && !parseFile(c, pConfigIn->customConfigFilePath)) {
        delete c;
        if (pConfigResponse) {
            *pConfigResponse = {};
            pConfigResponse->summaryStatus = NvMOTConfigStatus_Invalid;
            pConfigResponse->customConfigStatus = NvMOTConfigStatus_Invalid;
        }
        return NvMOTStatus_Error;
    }
    c->gpuId = pConfigIn->miscConfig.gpuId;
    masktracker_hip_set_gpu((int)c->gpuId);
    /* CPU-only computeConfig must not enable HIP (cpu-ci / CPU tests). */
    c->useHip = masktracker_hip_available() && ((pConfigIn->computeConfig & NVMOTCOMP_GPU) != 0 ||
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
    delete reinterpret_cast<Ctx *>(h);
}

NvMOTStatus NvMOT_Process(NvMOTContextHandle h, NvMOTProcessParams *pParams,
                          NvMOTTrackedObjBatch *pTrackedObjectsBatch)
{
    Ctx *c = reinterpret_cast<Ctx *>(h);
    if (!c || !pParams || !pTrackedObjectsBatch)
        return NvMOTStatus_Error;
    const int feat = MASKTRACKER_FEAT;
    const int nfeat = feat * feat;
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
        std::vector<float> dfeat((size_t)drects.size() * (size_t)nfeat, 0.f);
        std::vector<char> dvalid(drects.size(), 0);
        bool any_mask = false;
        for (size_t j = 0; j < drects.size(); ++j) {
            MaskSrc src{};
            if (!masktracker_extract(&frame->objectsIn.list[didx[j]], &src) || !src.valid)
                continue;
            masktracker_to_feat(&src, &drects[j], frame->srcFrameWidth, frame->srcFrameHeight,
                                dfeat.data() + j * (size_t)nfeat);
            const float *feat_data = dfeat.data() + j * (size_t)nfeat;
            dvalid[j] = std::any_of(feat_data, feat_data + nfeat, [](float v) { return v > 0.5f; });
            any_mask = any_mask || dvalid[j];
        }
        bool any_gal = false;
        for (uint64_t id : ids)
            if (s.tracks[id].hasCanon)
                any_gal = true;

        std::vector<float> hip_iou;
        if (c->useHip && any_mask && any_gal && !ids.empty() && !drects.empty()) {
            std::vector<float> tmpls(ids.size() * (size_t)nfeat, 0.f);
            for (size_t i = 0; i < ids.size(); ++i)
                memcpy(tmpls.data() + i * (size_t)nfeat, s.tracks[ids[i]].canon,
                       sizeof(float) * (size_t)nfeat);
            hip_iou.assign(ids.size() * drects.size(), 0.f);
            if (!masktracker_hip_iou(tmpls.data(), (int)ids.size(), dfeat.data(),
                                     (int)drects.size(), feat, hip_iou.data()))
                hip_iou.clear();
        }

        std::vector<int> assign;
        std::vector<char> detUsed(drects.size(), 0);
        if (any_mask && any_gal && !ids.empty() && !drects.empty()) {
            std::vector<std::vector<float>> cost(ids.size(),
                                                 std::vector<float>(drects.size(), 1e3f));
            for (size_t i = 0; i < ids.size(); ++i) {
                Track &t = s.tracks[ids[i]];
                for (size_t j = 0; j < drects.size(); ++j) {
                    const NvMOTObjToTrack &o = frame->objectsIn.list[didx[j]];
                    if (c->checkClass && o.classId != t.classId)
                        continue;
                    float biou = mot_iou(trects[i], drects[j]);
                    float miou = 0.f;
                    int have = t.hasCanon && dvalid[j];
                    if (have) {
                        if (!hip_iou.empty())
                            miou = hip_iou[i * drects.size() + j];
                        else
                            miou =
                                masktracker_iou(t.canon, dfeat.data() + j * (size_t)nfeat, nfeat);
                    }
                    float score = c->wIou * biou + (have ? c->wMask * miou : 0.f);
                    bool ok = score >= c->minOverall;
                    if (have) {
                        if (miou < c->minMask)
                            ok = false;
                    }
                    else if (biou < (c->minIou > 0.f ? c->minIou : c->matchingThreshold)) {
                        ok = false;
                    }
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
            float thr = c->matchingThreshold > 0.f ? c->matchingThreshold : 0.3f;
            mot_hungarian_iou(trects, drects, thr, &assign);
            for (size_t i = 0; i < ids.size(); ++i) {
                int a = assign[i];
                if (a >= 0 && c->checkClass &&
                    frame->objectsIn.list[didx[a]].classId != s.tracks[ids[i]].classId)
                    assign[i] = -1;
            }
        }
        for (size_t i = 0; i < ids.size(); ++i) {
            Track &t = s.tracks[ids[i]];
            int a = i < assign.size() ? assign[i] : -1;
            if (a >= 0) {
                const NvMOTObjToTrack &o = frame->objectsIn.list[didx[a]];
                t.kf.update(o.bbox);
                t.confidence = 1.f;
                t.hits++;
                t.age++;
                t.lostAge = 0;
                t.lastDet = didx[a];
                if (t.hits >= c->probationAge)
                    t.state = St::Confirmed;
                detUsed[a] = 1;
                if (dvalid[a]) {
                    memcpy(t.canon, dfeat.data() + a * (size_t)nfeat,
                           sizeof(float) * (size_t)nfeat);
                    t.hasCanon = 1;
                }
                else {
                    std::fill(t.canon, t.canon + nfeat, 0.f);
                    t.hasCanon = 0;
                }
            }
            else {
                t.lostAge++;
                t.state = St::Lost;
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
            t.confidence = 1.f;
            t.age = t.hits = 1;
            t.lastDet = didx[j];
            t.state = (c->probationAge <= 1) ? St::Confirmed : St::Tentative;
            if (dvalid[j]) {
                memcpy(t.canon, dfeat.data() + j * (size_t)nfeat, sizeof(float) * (size_t)nfeat);
                t.hasCanon = 1;
            }
            s.tracks[t.id] = t;
        }
        if (!emit(&out, frame, &s, c->maxShadowTrackingAge))
            return NvMOTStatus_Error;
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
    if (masktracker_hip_available())
        q->computeConfig = (NvMOTCompute)(NVMOTCOMP_CPU | NVMOTCOMP_GPU);
    q->numTransforms = 0;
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
    Ctx candidate = *c;
    if (!parseBlob(&candidate, configStr.c_str()))
        return NvMOTStatus_Error;
    *c = std::move(candidate);
    return NvMOTStatus_OK;
}
