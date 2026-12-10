// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// NvMOT SORT tracker (packet A11). Kalman constant-velocity + Hungarian IOU.
// Config keys: matchingThreshold (0.3), maxShadowTrackingAge (30), probationAge (3).
// Lines are YAML "key: value" (ll-config-file) or "key=value".
#include "../mot_common.h"
#include <cstdio>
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
    St state = St::Tentative;
};
struct StreamState {
    uint64_t nextId = 1;
    std::unordered_map<uint64_t, Track> tracks;
};
struct Ctx {
    float matchingThreshold = 0.3f;
    uint32_t maxShadowTrackingAge = 30;
    uint32_t probationAge = 3;
    std::unordered_map<NvMOTStreamId, StreamState> streams;
};

void parseKV(Ctx *c, const char *key, float v)
{
    if (!strcmp(key, "matchingThreshold"))
        c->matchingThreshold = v;
    else if (!strcmp(key, "maxShadowTrackingAge"))
        c->maxShadowTrackingAge = (uint32_t)v;
    else if (!strcmp(key, "probationAge"))
        c->probationAge = (uint32_t)v;
}
void parseFile(Ctx *c, const char *path)
{
    if (!path)
        return;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[512], key[128];
    float v;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, " %127[^:= \t]%*[: = \t]%f", key, &v) == 2)
            parseKV(c, key, v);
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
        parseFile(c, pConfigIn->customConfigFilePath);
    *pContextHandle = reinterpret_cast<NvMOTContextHandle>(c);
    if (pConfigResponse) {
        NvMOTConfigResponse r{};
        r.summaryStatus = r.computeStatus = r.transformBatchStatus = r.miscConfigStatus =
            r.customConfigStatus = NvMOTConfigStatus_OK;
        if (!(pConfigIn->computeConfig & NVMOTCOMP_CPU)) {
            r.computeStatus = r.summaryStatus = NvMOTConfigStatus_Unsupported;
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
            ids.push_back(kv.first);
            trects.push_back(kv.second.kf.rect());
        }
        std::vector<NvMOTRect> drects;
        std::vector<int> didx;
        for (uint32_t d = 0; d < frame->objectsIn.numFilled; ++d) {
            const NvMOTObjToTrack &o = frame->objectsIn.list[d];
            if (!o.doTracking)
                continue;
            drects.push_back(o.bbox);
            didx.push_back((int)d);
        }
        std::vector<int> assign;
        mot_hungarian_iou(trects, drects, c->matchingThreshold, &assign);
        std::vector<char> detUsed(drects.size(), 0);
        for (size_t i = 0; i < ids.size(); ++i) {
            Track &t = s.tracks[ids[i]];
            int a = assign[i];
            if (a >= 0 && frame->objectsIn.list[didx[a]].classId == t.classId) {
                const NvMOTObjToTrack &o = frame->objectsIn.list[didx[a]];
                t.kf.update(o.bbox);
                t.confidence = o.confidence;
                t.hits++;
                t.age++;
                t.lostAge = 0;
                if (t.hits >= c->probationAge)
                    t.state = St::Confirmed;
                detUsed[a] = 1;
            }
            else {
                t.lostAge++;
                t.state = (t.lostAge > 0) ? St::Lost : t.state;
            }
        }
        for (size_t j = 0; j < drects.size(); ++j) {
            if (detUsed[j])
                continue;
            const NvMOTObjToTrack &o = frame->objectsIn.list[didx[j]];
            Track t{};
            t.id = s.nextId++;
            t.classId = o.classId;
            t.kf.init(o.bbox);
            t.confidence = o.confidence;
            t.age = t.hits = 1;
            t.state = (c->probationAge <= 1) ? St::Confirmed : St::Tentative;
            s.tracks[t.id] = t;
        }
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
                o.bbox = t.kf.rect();
                o.confidence = t.confidence;
                o.age = t.age;
                o.visibility = 1.f;
            }
            ++it;
        }
        out.numFilled = n;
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
    q->numTransforms = 1;
    q->memType = NVBUF_MEM_DEFAULT;
    q->maxTargetsPerStream = 1024;
    q->maxShadowTrackingAge = 30;
    q->batchMode = (NvMOTBatchMode)(NvMOTBatchMode_Batch | NvMOTBatchMode_NonBatch);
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
    char key[128];
    float v;
    size_t pos = 0;
    while (pos < configStr.size()) {
        size_t eol = configStr.find('\n', pos);
        std::string line =
            configStr.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? configStr.size() : eol + 1;
        if (sscanf(line.c_str(), " %127[^:= \t]%*[: = \t]%f", key, &v) == 2)
            parseKV(c, key, v);
    }
    return NvMOTStatus_OK;
}
