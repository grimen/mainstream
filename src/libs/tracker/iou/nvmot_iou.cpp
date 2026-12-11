// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// NvMOT IOU tracker (packet A2). Contract: includes/nvdstracker.h (frozen).
// CPU-only, license-clean (see docs/research/TRACKER-LICENSES.md).
// Association: greedy by IoU descending, per-class, >= matchingThreshold.
// Plugin-facing: NvMOTBatchMode_Batch only, numTransforms 0, associatedObjectIn
// is the matched NvMOTObjToTrack*, never memset client NvMOTTrackedObj.
#include "nvdstracker.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
struct Track {
    uint64_t id = 0;
    NvMOTClassId classId = 0;
    NvMOTRect bbox{};
    float confidence = 0.f;
    uint32_t age = 0;
    uint32_t lostAge = 0;
    int lastDet = -1;
};
struct StreamState {
    uint64_t nextId = 1;
    std::unordered_map<uint64_t, Track> tracks;
};
struct Ctx {
    float matchingThreshold = 0.5f;
    uint32_t maxShadowTrackingAge = 30;
    uint32_t probationAge = 1;
    std::unordered_map<NvMOTStreamId, StreamState> streams;
};
inline float iou(const NvMOTRect &a, const NvMOTRect &b)
{
    float x1 = a.x > b.x ? a.x : b.x, y1 = a.y > b.y ? a.y : b.y;
    float x2 = a.x + a.width < b.x + b.width ? a.x + a.width : b.x + b.width;
    float y2 = a.y + a.height < b.y + b.height ? a.y + a.height : b.y + b.height;
    if (x2 <= x1 || y2 <= y1)
        return 0.f;
    float inter = (x2 - x1) * (y2 - y1);
    float ua = a.width * a.height, ub = b.width * b.height;
    return inter / (ua + ub - inter);
}
void parseKV(Ctx *c, const char *key, float v)
{
    if (!strcmp(key, "matchingThreshold") || !strcmp(key, "minMatchingScore4Iou"))
        c->matchingThreshold = v;
    else if (!strcmp(key, "maxShadowTrackingAge"))
        c->maxShadowTrackingAge = (uint32_t)v;
    else if (!strcmp(key, "probationAge"))
        c->probationAge = (uint32_t)v;
}
void parseLine(Ctx *c, const char *line)
{
    char key[128];
    float v;
    if (sscanf(line, " %127[^=: \t]%*[ \t:=]%f", key, &v) == 2)
        parseKV(c, key, v);
}
void parseConfig(Ctx *c, const char *path) /* NvMOT_Init passes a set path */
{
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[512];
    while (fgets(line, sizeof line, f))
        parseLine(c, line);
    fclose(f);
}
}  // namespace

NvMOTStatus NvMOT_Init(NvMOTConfig *pConfigIn, NvMOTContextHandle *pContextHandle,
                       NvMOTConfigResponse *pConfigResponse)
{
    if (!pConfigIn || !pContextHandle)
        return NvMOTStatus_Error;
    Ctx *c = new Ctx();
    if (pConfigIn->customConfigFilePath)
        parseConfig(c, pConfigIn->customConfigFilePath);
    *pContextHandle = reinterpret_cast<NvMOTContextHandle>(c);
    if (pConfigResponse) {
        NvMOTConfigResponse r{};
        r.summaryStatus = r.computeStatus = r.transformBatchStatus = r.miscConfigStatus =
            r.customConfigStatus = NvMOTConfigStatus_OK;
        if (!(pConfigIn->computeConfig & NVMOTCOMP_CPU)) {
            r.computeStatus = NvMOTConfigStatus_Unsupported;
            r.summaryStatus = NvMOTConfigStatus_Unsupported;
        }
        *pConfigResponse = r;
    }
    return NvMOTStatus_OK;
}

void NvMOT_DeInit(NvMOTContextHandle contextHandle)
{
    delete reinterpret_cast<Ctx *>(contextHandle);
}

NvMOTStatus NvMOT_Process(NvMOTContextHandle contextHandle, NvMOTProcessParams *pParams,
                          NvMOTTrackedObjBatch *pTrackedObjectsBatch)
{
    Ctx *c = reinterpret_cast<Ctx *>(contextHandle);
    if (!c || !pParams || !pTrackedObjectsBatch)
        return NvMOTStatus_Error;
    for (uint32_t f = 0; f < pParams->numFrames; ++f) {
        NvMOTFrame *frame = &pParams->frameList[f];
        pTrackedObjectsBatch->list[f].valid = true;
        StreamState &s = c->streams[frame->streamID];
        if (frame->reset) {
            s.tracks.clear();
            auto &out0 = pTrackedObjectsBatch->list[f];
            out0.streamID = frame->streamID;
            out0.frameNum = frame->frameNum;
            out0.numFilled = 0;
            continue;
        }
        for (auto &kv : s.tracks)
            kv.second.lastDet = -1;

        struct Cand {
            float score;
            uint64_t tid;
            uint32_t di;
        };
        std::vector<Cand> cands;
        for (auto &kv : s.tracks) {
            Track &t = kv.second;
            for (uint32_t d = 0; d < frame->objectsIn.numFilled; ++d) {
                const NvMOTObjToTrack &o = frame->objectsIn.list[d];
                if (o.classId != t.classId || !o.doTracking)
                    continue;
                float v = iou(t.bbox, o.bbox);
                if (v >= c->matchingThreshold)
                    cands.push_back({v, t.id, d});
            }
        }
        std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) {
            if (a.score != b.score)
                return a.score > b.score;
            if (a.tid != b.tid)
                return a.tid < b.tid;
            return a.di < b.di;
        });
        std::vector<bool> detUsed(frame->objectsIn.numFilled, false);
        std::unordered_map<uint64_t, char> trackUsed;
        for (const Cand &cd : cands) {
            if (trackUsed.count(cd.tid) || detUsed[cd.di])
                continue;
            Track &t = s.tracks[cd.tid];
            const NvMOTObjToTrack &o = frame->objectsIn.list[cd.di];
            detUsed[cd.di] = true;
            trackUsed[cd.tid] = 1;
            t.bbox = o.bbox;
            t.confidence = o.confidence;
            t.age++;
            t.lostAge = 0;
            t.lastDet = (int)cd.di;
        }
        for (auto &kv : s.tracks) {
            if (!trackUsed.count(kv.first))
                kv.second.lostAge++;
        }
        for (uint32_t d = 0; d < frame->objectsIn.numFilled; ++d) {
            if (detUsed[d])
                continue;
            const NvMOTObjToTrack &o = frame->objectsIn.list[d];
            if (!o.doTracking)
                continue;
            Track t{};
            t.id = s.nextId++;
            t.classId = o.classId;
            t.bbox = o.bbox;
            t.confidence = o.confidence;
            t.age = 1;
            t.lostAge = 0;
            t.lastDet = (int)d;
            s.tracks[t.id] = t;
        }
        auto &out = pTrackedObjectsBatch->list[f];
        out.streamID = frame->streamID;
        out.frameNum = frame->frameNum;
        uint32_t n = 0;
        std::vector<uint64_t> ids;
        ids.reserve(s.tracks.size());
        for (auto &kv : s.tracks)
            ids.push_back(kv.first);
        std::sort(ids.begin(), ids.end());
        for (uint64_t id : ids) {
            Track &t = s.tracks[id];
            if (t.lostAge > c->maxShadowTrackingAge) {
                s.tracks.erase(id);
                continue;
            }
            if (t.age < c->probationAge && t.lostAge > 0) {
                s.tracks.erase(id);
                continue;
            }
            if (t.age < c->probationAge)
                continue;
            if (n < out.numAllocated) {
                NvMOTTrackedObj &o = out.list[n++];
                NvMOTMask mask = o.mask;
                NvDsObjReid reid = o.reid;
                NvDsObjConvexHull hull = o.convexHull;
                o.classId = t.classId;
                o.trackingId = t.id;
                o.bbox = t.bbox;
                o.confidence = t.confidence;
                o.age = t.age;
                o.associatedObjectIn =
                    (t.lastDet >= 0) ? &frame->objectsIn.list[t.lastDet] : nullptr;
                o.reid = reid;
                o.visibility = 1.f;
                o.convexHull = hull;
                o.mask = mask;
            }
        }
        out.numFilled = n;
    }
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_RetrieveMiscData(NvMOTContextHandle, NvMOTProcessParams *,
                                   NvMOTTrackerMiscData *pTrackerMiscData)
{
    if (!pTrackerMiscData)
        return NvMOTStatus_Error;
    memset(pTrackerMiscData, 0, sizeof *pTrackerMiscData);
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_Query(uint16_t, char *, NvMOTQuery *pQuery)
{
    if (!pQuery)
        return NvMOTStatus_Error;
    memset(pQuery, 0, sizeof *pQuery);
    pQuery->computeConfig = NVMOTCOMP_CPU;
    pQuery->numTransforms = 0;
    pQuery->memType = NVBUF_MEM_DEFAULT;
    pQuery->maxTargetsPerStream = 1024;
    pQuery->maxShadowTrackingAge = 30;
    pQuery->batchMode = NvMOTBatchMode_Batch;
    pQuery->supportPastFrame = false;
    pQuery->outputTrajectory = false;
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_RemoveStreams(NvMOTContextHandle contextHandle, NvMOTStreamId streamIdMask)
{
    Ctx *c = reinterpret_cast<Ctx *>(contextHandle);
    if (!c)
        return NvMOTStatus_Error;
    for (auto it = c->streams.begin(); it != c->streams.end();) {
        if ((it->first & streamIdMask) == streamIdMask)
            it = c->streams.erase(it);
        else
            ++it;
    }
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_UpdateParams(NvMOTContextHandle contextHandle, const std::string &configStr)
{
    Ctx *c = reinterpret_cast<Ctx *>(contextHandle);
    if (!c)
        return NvMOTStatus_Error;
    size_t pos = 0;
    while (pos < configStr.size()) {
        size_t eol = configStr.find('\n', pos);
        std::string line =
            configStr.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? configStr.size() : eol + 1;
        parseLine(c, line.c_str());
    }
    return NvMOTStatus_OK;
}
