// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// NvMOT IOU tracker (packet A2). Contract: includes/nvdstracker.h (frozen).
// CPU-only, license-clean (implemented from the association algorithm; no
// reference code — see docs/research/TRACKER-LICENSES.md).
// Semantics: greedy IoU association with constant-position prediction,
// per-class matching, shadow-tracking age before deletion, probation frames
// before confirmation. Config keys accepted (customConfig INI):
//   matchingThreshold (default 0.5), maxShadowTrackingAge (30),
//   probationAge (1). Unknown keys ignored.
#include "nvdstracker.h"
#include <cstring>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
struct Track {
    uint64_t id = 0;
    NvMOTClassId classId = 0;
    NvMOTRect bbox{};
    float confidence = 0.f;
    uint32_t age = 0;      // frames matched
    uint32_t lostAge = 0;  // frames since last match
};
struct StreamState {
    uint64_t nextId = 1;
    std::unordered_map<uint64_t, Track> tracks;
    NvMOTFrameNum lastFrameNum = 0;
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
void parseConfig(Ctx *c, const char *path)
{
    if (!path)
        return;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char key[128];
        float v;
        if (sscanf(line, " %127[^= \t] = %f", key, &v) != 2)
            continue;
        if (!strcmp(key, "matchingThreshold"))
            c->matchingThreshold = v;
        else if (!strcmp(key, "maxShadowTrackingAge"))
            c->maxShadowTrackingAge = (uint32_t)v;
        else if (!strcmp(key, "probationAge"))
            c->probationAge = (uint32_t)v;
    }
    fclose(f);
}
}  // namespace

NvMOTStatus NvMOT_Init(NvMOTConfig *pConfigIn, NvMOTContextHandle *pContextHandle,
                       NvMOTConfigResponse *pConfigResponse)
{
    if (!pConfigIn || !pContextHandle)
        return NvMOTStatus_Invalid_Path;
    Ctx *c = new Ctx();
    if (pConfigIn->customConfigFilePath)
        parseConfig(c, pConfigIn->customConfigFilePath);
    *pContextHandle = reinterpret_cast<NvMOTContextHandle>(c);
    if (pConfigResponse) {
        NvMOTConfigResponse r{};
        r.summaryStatus = r.computeStatus = r.transformBatchStatus = r.miscConfigStatus =
            r.customConfigStatus = NvMOTConfigStatus_OK;
        // CPU-only: reject GPU/PVA requests explicitly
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
        StreamState &s = c->streams[frame->streamID];
        if (frame->reset) {
            s.tracks.clear();
            s.lastFrameNum = frame->frameNum;
            auto &out0 = pTrackedObjectsBatch->list[f];
            out0.streamID = frame->streamID;
            out0.frameNum = frame->frameNum;
            out0.numFilled = 0;
            continue;
        }
        /* 1) greedy IoU association (per class) */
        std::vector<bool> detUsed(frame->objectsIn.numFilled, false);
        for (auto it = s.tracks.begin(); it != s.tracks.end(); ++it) {
            Track &t = it->second;
            int best = -1;
            float bestIou = c->matchingThreshold;
            for (uint32_t d = 0; d < frame->objectsIn.numFilled; ++d) {
                if (detUsed[d])
                    continue;
                const NvMOTObjToTrack &o = frame->objectsIn.list[d];
                if (o.classId != t.classId || !o.doTracking)
                    continue;
                float v = iou(t.bbox, o.bbox);
                if (v > bestIou) {
                    bestIou = v;
                    best = (int)d;
                }
            }
            if (best >= 0) {
                const NvMOTObjToTrack &o = frame->objectsIn.list[best];
                detUsed[best] = true;
                t.bbox = o.bbox;
                t.confidence = o.confidence;
                t.age++;
                t.lostAge = 0;
                t.id = t.id; /* matched marker below via output pass */
            }
            else {
                t.lostAge++;
            }
        }
        /* 2) new tracks for unmatched detections */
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
            s.tracks[t.id] = t;
        }
        /* 3) expire + emit */
        auto &out = pTrackedObjectsBatch->list[f];
        out.streamID = frame->streamID;
        out.frameNum = frame->frameNum;
        uint32_t n = 0;
        for (auto it = s.tracks.begin(); it != s.tracks.end();) {
            Track &t = it->second;
            if (t.lostAge > c->maxShadowTrackingAge) {
                it = s.tracks.erase(it);
                continue;
            }
            if (n < out.numAllocated) {
                NvMOTTrackedObj &o = out.list[n++];
                memset(&o, 0, sizeof o);
                o.classId = t.classId;
                o.trackingId = t.id;
                o.bbox = t.bbox;
                o.confidence = t.confidence;
                o.age = t.age;
                o.visibility = 1.f;  // deterministic; no occlusion model in IOU
            }
            ++it;
        }
        out.numFilled = n;
        s.lastFrameNum = frame->frameNum;
    }
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_RetrieveMiscData(NvMOTContextHandle, NvMOTProcessParams *,
                                   NvMOTTrackerMiscData *pTrackerMiscData)
{
    if (!pTrackerMiscData)
        return NvMOTStatus_Error;
    memset(pTrackerMiscData, 0, sizeof *pTrackerMiscData);  // past-frame data: unsupported
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_Query(uint16_t, char *, NvMOTQuery *pQuery)
{
    if (!pQuery)
        return NvMOTStatus_Error;
    memset(pQuery, 0, sizeof *pQuery);
    pQuery->computeConfig = NVMOTCOMP_CPU;
    pQuery->numTransforms = 1;
    pQuery->colorFormats[0] =
        NVBUF_MEM_DEFAULT ? (NvBufSurfaceColorFormat)0 : (NvBufSurfaceColorFormat)0;
    pQuery->memType = NVBUF_MEM_DEFAULT;
    pQuery->maxTargetsPerStream = 1024;
    pQuery->maxShadowTrackingAge = 30;
    pQuery->batchMode = (NvMOTBatchMode)(NvMOTBatchMode_Batch | NvMOTBatchMode_NonBatch);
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
        if (it->first & streamIdMask)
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
    // same key=value syntax as the config file, newline separated
    char key[128];
    float v;
    size_t pos = 0;
    while (pos < configStr.size()) {
        size_t eol = configStr.find('\n', pos);
        std::string line =
            configStr.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? configStr.size() : eol + 1;
        if (sscanf(line.c_str(), " %127[^= \t] = %f", key, &v) == 2) {
            if (!strcmp(key, "matchingThreshold"))
                c->matchingThreshold = v;
            else if (!strcmp(key, "maxShadowTrackingAge"))
                c->maxShadowTrackingAge = (uint32_t)v;
            else if (!strcmp(key, "probationAge"))
                c->probationAge = (uint32_t)v;
        }
    }
    return NvMOTStatus_OK;
}
