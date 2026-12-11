// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// NvMOT ByteTrack (packet A11). Two-stage high/low-confidence association.
// Config: track_high_thresh (0.6), track_low_thresh (0.1), match_thresh (0.8),
//         buffer_size (30), min_box_area (10), probationAge (1).
// Lines are YAML "key: value" (ll-config-file) or "key=value".
#include "../mot_common.h"
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
enum class St { New, Active, Lost, Removed };
struct Track {
    uint64_t id = 0;
    NvMOTClassId classId = 0;
    MotKalman kf{};
    float confidence = 0.f;
    uint32_t age = 0;
    uint32_t lostAge = 0;
    St state = St::New;
};
struct StreamState {
    uint64_t nextId = 1;
    std::unordered_map<uint64_t, Track> tracks;
};
struct Ctx {
    float track_high_thresh = 0.6f;
    float track_low_thresh = 0.1f;
    float match_thresh = 0.8f;
    uint32_t buffer_size = 30;
    float min_box_area = 10.f;
    uint32_t probationAge = 1;
    std::unordered_map<NvMOTStreamId, StreamState> streams;
};

void parseKV(Ctx *c, const char *key, float v)
{
    if (!strcmp(key, "track_high_thresh"))
        c->track_high_thresh = v;
    else if (!strcmp(key, "track_low_thresh"))
        c->track_low_thresh = v;
    else if (!strcmp(key, "match_thresh"))
        c->match_thresh = v;
    else if (!strcmp(key, "matchingThreshold"))
        c->match_thresh = v;
    else if (!strcmp(key, "buffer_size") || !strcmp(key, "maxShadowTrackingAge"))
        c->buffer_size = (uint32_t)v;
    else if (!strcmp(key, "min_box_area"))
        c->min_box_area = v;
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

/* Match unmatched tracks (ids) against candidate dets. Sets used[] on hits. */
void associate_once(Ctx *c, StreamState &s, const NvMOTFrame *frame,
                    const std::vector<uint64_t> &ids, const std::vector<int> &cand,
                    std::vector<char> *used, std::vector<char> *tmatched)
{
    std::vector<NvMOTRect> trects;
    trects.reserve(ids.size());
    for (uint64_t id : ids)
        trects.push_back(s.tracks[id].kf.rect());
    std::vector<NvMOTRect> drects;
    std::vector<int> didx;
    /* High and low candidate lists are disjoint, and each pass marks only
     * its own candidates, so no candidate arrives already used. */
    for (int di : cand) {
        drects.push_back(frame->objectsIn.list[di].bbox);
        didx.push_back(di);
    }
    std::vector<int> assign;
    mot_hungarian_iou(trects, drects, c->match_thresh, &assign);
    for (size_t i = 0; i < ids.size(); ++i) {
        int a = assign[i];
        if (a < 0)
            continue;
        Track &t = s.tracks[ids[i]];
        const NvMOTObjToTrack &o = frame->objectsIn.list[didx[a]];
        if (o.classId != t.classId)
            continue;
        t.kf.update(o.bbox);
        t.confidence = o.confidence;
        t.age++;
        t.lostAge = 0;
        t.state = St::Active;
        (*used)[didx[a]] = 1;
        (*tmatched)[i] = 1;
    }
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
        for (auto &kv : s.tracks)
            kv.second.kf.predict();

        std::vector<int> high, low;
        std::vector<char> used(frame->objectsIn.numFilled, 0);
        for (uint32_t d = 0; d < frame->objectsIn.numFilled; ++d) {
            const NvMOTObjToTrack &o = frame->objectsIn.list[d];
            if (!o.doTracking)
                continue;
            float area = o.bbox.width * o.bbox.height;
            if (area < c->min_box_area)
                continue;
            if (o.confidence >= c->track_high_thresh)
                high.push_back((int)d);
            else if (o.confidence >= c->track_low_thresh)
                low.push_back((int)d);
        }
        std::vector<uint64_t> ids;
        for (auto &kv : s.tracks)
            ids.push_back(kv.first);
        std::vector<char> tmatched(ids.size(), 0);
        associate_once(c, s, frame, ids, high, &used, &tmatched);
        std::vector<uint64_t> leftover;
        leftover.reserve(ids.size());
        for (size_t i = 0; i < ids.size(); ++i)
            if (!tmatched[i])
                leftover.push_back(ids[i]);
        std::vector<char> tmatched2(leftover.size(), 0);
        associate_once(c, s, frame, leftover, low, &used, &tmatched2);
        for (size_t i = 0; i < leftover.size(); ++i) {
            if (tmatched2[i])
                continue;
            Track &t = s.tracks[leftover[i]];
            t.lostAge++;
            t.state = St::Lost;
        }
        for (int di : high) {
            if (used[di])
                continue;
            const NvMOTObjToTrack &o = frame->objectsIn.list[di];
            Track t{};
            t.id = s.nextId++;
            t.classId = o.classId;
            t.kf.init(o.bbox);
            t.confidence = o.confidence;
            t.age = 1;
            t.state = (c->probationAge <= 1) ? St::Active : St::New;
            s.tracks[t.id] = t;
        }
        uint32_t n = 0;
        for (auto it = s.tracks.begin(); it != s.tracks.end();) {
            Track &t = it->second;
            if (t.lostAge > c->buffer_size) {
                t.state = St::Removed;
                it = s.tracks.erase(it);
                continue;
            }
            if (t.state != St::Removed && n < out.numAllocated) {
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
