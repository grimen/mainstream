// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// NvMOT DeepSORT (#196). SORT Kalman + Hungarian, plus appearance ReID.
//
// ReID stand-in: HSV-hue histogram on the bbox crop (CPU). Swap in a ReID
// ONNX with config key onnxFile= (MIGraphX via InferenceProvider). Missing
// libmigraphx_c or a failed compile keeps the histogram. No NVIDIA ReID
// weights. Papers: SORT arXiv:1602.00763; DeepSORT arXiv:1703.07402.
// ll-lib-file=libnvds_nvmot_deepsort.so. Existing IOU remains nvtracker default.
#include "../mot_common.h"
#include "reid_crop.h"
#include "reid_migraphx.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <string>
#include <unordered_map>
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
    std::vector<std::vector<float>> gallery;
};
struct StreamState {
    uint64_t nextId = 1;
    std::unordered_map<uint64_t, Track> tracks;
};
struct Ctx {
    float minIou = 0.3f;
    float minReid = 0.5f;
    float minOverall = 0.f;
    float wIou = 0.45f;
    float wReid = 0.32f;
    float wSize = 0.f;
    float mahaThresh = -1.f;
    float minDetConf = 0.f;
    float minIouDiff4New = 0.5f;
    uint32_t maxShadowTrackingAge = 30;
    uint32_t probationAge = 1;
    uint32_t maxTargets = 150;
    uint32_t maxStreams = 0;
    uint32_t reidHistorySize = 100;
    int inferC = 3, inferH = 256, inferW = 128;
    int featDim = REID_HIST_DIM;
    int reidFeatureSize = 0;
    float netScale = 1.f;
    float offsets[3] = {0.f, 0.f, 0.f};
    std::string onnxFile;
    ReidMgx *mgx = nullptr;
    std::unordered_map<NvMOTStreamId, StreamState> streams;
};

bool reopen_mgx(Ctx *c)
{
    reid_mgx_close(c->mgx);
    c->mgx = nullptr;
    c->featDim = REID_HIST_DIM;
    if (c->onnxFile.empty())
        return true;
    ReidMgx *m = reid_mgx_open(c->onnxFile.c_str(), c->inferC, c->inferH, c->inferW, c->netScale,
                               c->offsets);
    if (!m)
        return false;
    c->mgx = m;
    int d = reid_mgx_feat_dim(m);
    if (c->reidFeatureSize > 0)
        c->featDim = c->reidFeatureSize;
    else
        c->featDim = d > 0 ? d : 256;
    for (auto &kv : c->streams)
        for (auto &t : kv.second.tracks)
            t.second.gallery.clear();
    return true;
}

bool numeric_config_valid(const char *key, float v)
{
    if (!std::isfinite(v))
        return false;
    if (!strcmp(key, "maxShadowTrackingAge") || !strcmp(key, "probationAge") ||
        !strcmp(key, "maxTargetsPerStream") || !strcmp(key, "reidHistorySize") ||
        !strcmp(key, "reidFeatureSize")) {
        if (v < 0.f || v > 100000.f || std::floor(v) != v)
            return false;
        if ((!strcmp(key, "probationAge") || !strcmp(key, "maxTargetsPerStream")) && v == 0.f)
            return false;
    }
    else if (!strcmp(key, "minMatchingScore4Iou") || !strcmp(key, "matchingThreshold") ||
             !strcmp(key, "minMatchingScore4ReidSimilarity") ||
             !strcmp(key, "minMatchingScore4Overall") || !strcmp(key, "minDetectorConfidence") ||
             !strcmp(key, "minIouDiff4NewTarget")) {
        if (v < 0.f || v > 1.f)
            return false;
    }
    else if (!strcmp(key, "matchingScoreWeight4Iou") ||
             !strcmp(key, "matchingScoreWeight4ReidSimilarity") ||
             !strcmp(key, "matchingScoreWeight4SizeSimilarity") || !strcmp(key, "netScaleFactor")) {
        if (v < 0.f || v > 100.f)
            return false;
    }
    return true;
}

bool numeric_config_key(const char *key)
{
    static const char *keys[] = {"matchingThreshold",
                                 "minMatchingScore4Iou",
                                 "minMatchingScore4ReidSimilarity",
                                 "minMatchingScore4Overall",
                                 "matchingScoreWeight4Iou",
                                 "matchingScoreWeight4ReidSimilarity",
                                 "matchingScoreWeight4SizeSimilarity",
                                 "thresholdMahalanobis",
                                 "minDetectorConfidence",
                                 "minIouDiff4NewTarget",
                                 "maxShadowTrackingAge",
                                 "probationAge",
                                 "maxTargetsPerStream",
                                 "reidHistorySize",
                                 "reidFeatureSize",
                                 "netScaleFactor"};
    for (const char *known : keys)
        if (!strcmp(key, known))
            return true;
    return false;
}

void parseKV(Ctx *c, const char *key, float v)
{
    if (!strcmp(key, "matchingThreshold") || !strcmp(key, "minMatchingScore4Iou"))
        c->minIou = v;
    else if (!strcmp(key, "minMatchingScore4ReidSimilarity"))
        c->minReid = v;
    else if (!strcmp(key, "minMatchingScore4Overall"))
        c->minOverall = v;
    else if (!strcmp(key, "matchingScoreWeight4Iou"))
        c->wIou = v;
    else if (!strcmp(key, "matchingScoreWeight4ReidSimilarity"))
        c->wReid = v;
    else if (!strcmp(key, "matchingScoreWeight4SizeSimilarity"))
        c->wSize = v;
    else if (!strcmp(key, "thresholdMahalanobis"))
        c->mahaThresh = v;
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
    else if (!strcmp(key, "reidHistorySize"))
        c->reidHistorySize = (uint32_t)v;
    else if (!strcmp(key, "reidFeatureSize")) {
        c->reidFeatureSize = (int)v;
        if (c->mgx && c->reidFeatureSize > 0)
            c->featDim = c->reidFeatureSize;
    }
    else if (!strcmp(key, "netScaleFactor"))
        c->netScale = v;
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
    size_t n = strlen(s);
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') || (s[0] == '\'' && s[n - 1] == '\''))) {
        s[n - 1] = 0;
        memmove(s, s + 1, n - 1);
    }
}

bool parseLine(Ctx *c, const char *line)
{
    while (*line == ' ' || *line == '\t')
        line++;
    if (!*line || *line == '#' || *line == '%')
        return true;
    char key[128], rest[512];
    if (sscanf(line, " %127[^:= \t]%*[: = \t]%511[^\n#]", key, rest) != 2)
        return true;
    trim(rest);
    if (!rest[0])
        return true;
    if (!strcmp(key, "onnxFile") || !strcmp(key, "onnx_file")) {
        struct stat st;
        if (stat(rest, &st) != 0 || !S_ISREG(st.st_mode))
            return false;
        c->onnxFile = rest;
        return true;
    }
    if (!strcmp(key, "inferDims")) {
        int cc, hh, ww;
        if (sscanf(rest, " [%d , %d , %d", &cc, &hh, &ww) == 3 ||
            sscanf(rest, "%d , %d , %d", &cc, &hh, &ww) == 3 ||
            sscanf(rest, "%d,%d,%d", &cc, &hh, &ww) == 3) {
            if (cc < 1 || cc > 4 || hh < 1 || hh > 4096 || ww < 1 || ww > 4096)
                return false;
            c->inferC = cc;
            c->inferH = hh;
            c->inferW = ww;
        }
        return true;
    }
    if (!strcmp(key, "offsets")) {
        float a, b, d;
        if (sscanf(rest, " [%f , %f , %f", &a, &b, &d) == 3 ||
            sscanf(rest, "%f , %f , %f", &a, &b, &d) == 3 ||
            sscanf(rest, "%f,%f,%f", &a, &b, &d) == 3) {
            if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(d))
                return false;
            c->offsets[0] = a;
            c->offsets[1] = b;
            c->offsets[2] = d;
        }
        return true;
    }
    if (numeric_config_key(key)) {
        float v;
        int consumed = 0;
        if (sscanf(rest, "%f%n", &v, &consumed) != 1 || rest[consumed] != '\0' ||
            !numeric_config_valid(key, v))
            return false;
        parseKV(c, key, v);
    }
    return true;
}

bool parseBlob(Ctx *c, const char *text)
{
    if (!text)
        return true;
    Ctx next = *c;
    next.mgx = nullptr;
    size_t pos = 0;
    std::string s(text);
    while (pos < s.size()) {
        size_t eol = s.find('\n', pos);
        std::string line = s.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? s.size() : eol + 1;
        if (!parseLine(&next, line.c_str()))
            return false;
    }
    const bool model_changed = next.onnxFile != c->onnxFile || next.inferC != c->inferC ||
                               next.inferH != c->inferH || next.inferW != c->inferW ||
                               next.netScale != c->netScale ||
                               next.reidFeatureSize != c->reidFeatureSize ||
                               memcmp(next.offsets, c->offsets, sizeof next.offsets) != 0;
    if (model_changed) {
        if (!reopen_mgx(&next))
            return false;
        for (auto &stream : next.streams)
            for (auto &track : stream.second.tracks)
                track.second.gallery.clear();
    }
    else {
        next.mgx = c->mgx;
        next.featDim = c->featDim;
    }
    for (auto &stream : next.streams) {
        auto &tracks = stream.second.tracks;
        for (auto &track : tracks) {
            auto &gallery = track.second.gallery;
            if (gallery.size() > next.reidHistorySize)
                gallery.erase(gallery.begin(), gallery.end() - next.reidHistorySize);
        }
        while (tracks.size() > next.maxTargets)
            tracks.erase(
                std::max_element(tracks.begin(), tracks.end(),
                                 [](const auto &a, const auto &b) { return a.first < b.first; }));
    }
    ReidMgx *old = c->mgx;
    *c = std::move(next);
    if (model_changed)
        reid_mgx_close(old);
    return true;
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

float size_sim(const NvMOTRect &a, const NvMOTRect &b)
{
    float dw = fabsf(a.width - b.width) / (a.width + b.width + 1e-6f);
    float dh = fabsf(a.height - b.height) / (a.height + b.height + 1e-6f);
    float s = 1.f - 0.5f * (dw + dh);
    return s < 0.f ? 0.f : s;
}

bool extract_feat(Ctx *c, const NvMOTFrame *frame, const NvMOTRect &bb, std::vector<float> *out)
{
    out->assign((size_t)c->featDim, 0.f);
    if (c->mgx) {
        int dim = c->featDim;
        if (reid_mgx_extract(c->mgx, frame, bb, out->data(), dim)) {
            return true;
        }
        return false;
    }
    float h[REID_HIST_DIM];
    if (!reid_hist_extract(frame, bb, h))
        return false;
    int n = c->featDim < REID_HIST_DIM ? c->featDim : REID_HIST_DIM;
    memcpy(out->data(), h, (size_t)n * sizeof(float));
    reid_l2norm(out->data(), c->featDim);
    return true;
}

float gallery_sim(const Track &t, const float *feat, int dim)
{
    if (!feat || t.gallery.empty() || dim < 1)
        return 0.f;
    float best = -1.f;
    for (const auto &g : t.gallery) {
        if ((int)g.size() != dim)
            continue;
        float s = reid_dot(g.data(), feat, dim);
        if (s > best)
            best = s;
    }
    return best < 0.f ? 0.f : best;
}

void push_feat(Ctx *c, Track *t, const std::vector<float> &feat, bool ok)
{
    if (!ok || feat.empty())
        return;
    if (c->reidHistorySize == 0)
        return;
    if (t->gallery.size() >= c->reidHistorySize)
        t->gallery.erase(t->gallery.begin());
    t->gallery.push_back(feat);
}

void emit(NvMOTTrackedObjList *out, const NvMOTFrame *frame, StreamState *s, uint32_t maxShadow)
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
            o.confidence = t.confidence;
            o.age = t.age;
            o.associatedObjectIn = (t.lastDet >= 0) ? &frame->objectsIn.list[t.lastDet] : nullptr;
            o.reid = reid;
            o.visibility = 1.f;
            o.convexHull = hull;
            o.mask = mask;
        }
    }
    out->numFilled = n;
}
}  // namespace

NvMOTStatus NvMOT_Init(NvMOTConfig *pConfigIn, NvMOTContextHandle *pContextHandle,
                       NvMOTConfigResponse *pConfigResponse)
{
    if (!pConfigIn || !pContextHandle)
        return NvMOTStatus_Error;
    Ctx *c = new Ctx();
    c->maxStreams = pConfigIn->maxStreams;
    bool config_ok =
        !pConfigIn->customConfigFilePath || parseFile(c, pConfigIn->customConfigFilePath);
    *pContextHandle = reinterpret_cast<NvMOTContextHandle>(c);
    if (pConfigResponse) {
        NvMOTConfigResponse r{};
        r.summaryStatus = r.computeStatus = r.transformBatchStatus = r.miscConfigStatus =
            r.customConfigStatus = NvMOTConfigStatus_OK;
        if (!(pConfigIn->computeConfig & NVMOTCOMP_CPU)) {
            r.computeStatus = NvMOTConfigStatus_Unsupported;
            r.summaryStatus = NvMOTConfigStatus_Unsupported;
        }
        if (!config_ok) {
            r.customConfigStatus = NvMOTConfigStatus_Invalid;
            r.summaryStatus = NvMOTConfigStatus_Invalid;
        }
        *pConfigResponse = r;
    }
    if (!config_ok) {
        reid_mgx_close(c->mgx);
        delete c;
        *pContextHandle = nullptr;
        return NvMOTStatus_Error;
    }
    return NvMOTStatus_OK;
}

void NvMOT_DeInit(NvMOTContextHandle h)
{
    Ctx *c = reinterpret_cast<Ctx *>(h);
    if (!c)
        return;
    reid_mgx_close(c->mgx);
    delete c;
}

NvMOTStatus NvMOT_Process(NvMOTContextHandle h, NvMOTProcessParams *pParams,
                          NvMOTTrackedObjBatch *pTrackedObjectsBatch)
{
    Ctx *c = reinterpret_cast<Ctx *>(h);
    if (!c || !pParams || !pTrackedObjectsBatch ||
        (pParams->numFrames && (!pParams->frameList || !pTrackedObjectsBatch->list)) ||
        pParams->numFrames > pTrackedObjectsBatch->numAllocated)
        return NvMOTStatus_Error;
    for (uint32_t f = 0; f < pParams->numFrames; ++f) {
        NvMOTFrame *frame = &pParams->frameList[f];
        if (c->streams.find(frame->streamID) == c->streams.end() && c->maxStreams &&
            c->streams.size() >= c->maxStreams)
            return NvMOTStatus_Error;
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
        std::vector<std::vector<float>> dfeat(drects.size());
        std::vector<char> dvalid(drects.size(), 0);
        bool any_feat = false;
        for (size_t j = 0; j < drects.size(); ++j) {
            if (extract_feat(c, frame, drects[j], &dfeat[j])) {
                dvalid[j] = 1;
                any_feat = true;
            }
        }
        bool any_gal = false;
        for (uint64_t id : ids)
            if (!s.tracks[id].gallery.empty())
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
                    float reid = 0.f;
                    if (dvalid[j])
                        reid = gallery_sim(t, dfeat[j].data(), c->featDim);
                    float sz = size_sim(trects[i], drects[j]);
                    const bool geometry_only = !dvalid[j] || t.gallery.empty();
                    float score =
                        geometry_only ? iou : c->wIou * iou + c->wReid * reid + c->wSize * sz;
                    bool ok = geometry_only ? iou >= c->minIou : score >= c->minOverall;
                    if (!geometry_only && iou < c->minIou && reid < c->minReid)
                        ok = false;
                    if (c->mahaThresh > 0.f) {
                        float tcx = trects[i].x + trects[i].width * 0.5f;
                        float tcy = trects[i].y + trects[i].height * 0.5f;
                        float dcx = drects[j].x + drects[j].width * 0.5f;
                        float dcy = drects[j].y + drects[j].height * 0.5f;
                        float nh = trects[i].height > 1.f ? trects[i].height : 1.f;
                        float dx = (tcx - dcx) / nh, dy = (tcy - dcy) / nh;
                        if (dx * dx + dy * dy > c->mahaThresh)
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
            mot_hungarian_iou(trects, drects, c->minIou, &assign);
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
                    push_feat(c, &t, dfeat[a], true);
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
                if (kv.second.classId == o.classId &&
                    mot_iou(kv.second.kf.rect(), o.bbox) > c->minIouDiff4New) {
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
                push_feat(c, &t, dfeat[j], true);
            s.tracks[t.id] = t;
        }
        emit(&out, frame, &s, c->maxShadowTrackingAge);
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
    q->numTransforms = 0;
    q->colorFormats[0] = NVBUF_COLOR_FORMAT_RGBA;
    q->memType = NVBUF_MEM_DEFAULT;
    q->maxTargetsPerStream = 1024;
    q->maxShadowTrackingAge = 30;
    q->reidFeatureSize = REID_HIST_DIM;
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
    return parseBlob(c, configStr.c_str()) ? NvMOTStatus_OK : NvMOTStatus_Error;
}
