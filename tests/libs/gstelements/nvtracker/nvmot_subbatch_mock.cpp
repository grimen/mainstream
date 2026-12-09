/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract probe for sub-batch context isolation and targeted reload. */
#include "nvdstracker.h"
#include <map>
#include <string>

struct ProbeContext {
    unsigned id;
    unsigned updates;
    std::map<uint32_t, NvMOTStreamId> streams_by_slot;
};
static unsigned next_id;
static NvMOTStreamId last_stream_id;
extern "C" {
NvMOTStreamId NvMOT_TestLastStreamId(void)
{
    return last_stream_id;
}
NvMOTStatus NvMOT_Query(uint16_t, char *, NvMOTQuery *q)
{
    if (!q)
        return NvMOTStatus_Error;
    *q = {};
    q->computeConfig = NVMOTCOMP_CPU;
    q->batchMode = NvMOTBatchMode_Batch;
    q->maxTargetsPerStream = 8;
    return NvMOTStatus_OK;
}
NvMOTStatus NvMOT_Init(NvMOTConfig *, NvMOTContextHandle *out, NvMOTConfigResponse *)
{
    if (!out)
        return NvMOTStatus_Error;
    *out = reinterpret_cast<NvMOTContextHandle>(new ProbeContext{++next_id, 0, {}});
    return NvMOTStatus_OK;
}
void NvMOT_DeInit(NvMOTContextHandle h)
{
    delete reinterpret_cast<ProbeContext *>(h);
}
NvMOTStatus NvMOT_RemoveStreams(NvMOTContextHandle, NvMOTStreamId)
{
    return NvMOTStatus_OK;
}
NvMOTStatus NvMOT_UpdateParams(NvMOTContextHandle h, const std::string &s)
{
    auto *c = reinterpret_cast<ProbeContext *>(h);
    if (!c || s != "probe=reload\n")
        return NvMOTStatus_Error;
    ++c->updates;
    return NvMOTStatus_OK;
}
NvMOTStatus NvMOT_Process(NvMOTContextHandle h, NvMOTProcessParams *in, NvMOTTrackedObjBatch *out)
{
    auto *c = reinterpret_cast<ProbeContext *>(h);
    if (!c || !in || !out || out->numAllocated < in->numFrames)
        return NvMOTStatus_Error;
    out->numFilled = in->numFrames;
    for (uint32_t i = 0; i < in->numFrames; ++i) {
        auto &f = in->frameList[i];
        auto &list = out->list[i];
        auto active = c->streams_by_slot.find(f.seq_index);
        if (f.reset) {
            if (active == c->streams_by_slot.end() || active->second != f.streamID)
                return NvMOTStatus_Error;
            c->streams_by_slot.erase(active);
            list.numFilled = 0;
            continue;
        }
        if (active != c->streams_by_slot.end() && active->second != f.streamID)
            return NvMOTStatus_Error;
        c->streams_by_slot[f.seq_index] = f.streamID;
        last_stream_id = f.streamID;
        list.streamID = f.streamID;
        list.frameNum = f.frameNum;
        list.numFilled = f.objectsIn.numFilled;
        if (list.numAllocated < list.numFilled)
            return NvMOTStatus_Error;
        for (uint32_t j = 0; j < list.numFilled; ++j) {
            auto &o = list.list[j];
            NvMOTMask mask = o.mask;
            o = {};
            o.mask = mask;
            o.associatedObjectIn = &f.objectsIn.list[j];
            o.bbox = o.associatedObjectIn->bbox;
            o.trackingId = c->id * 100 + f.seq_index + c->updates * 10000;
            o.confidence = 1.0f;
#ifdef NVMOT_MOCK_CONSUME_MASK
            if (!o.mask.data || o.mask.allocatedSize < 4)
                return NvMOTStatus_Error;
            for (uint32_t k = 0; k < 4; ++k)
                o.mask.data[k] = (float)(k + 1);
            o.mask.width = 2;
            o.mask.height = 2;
#endif
        }
    }
    return NvMOTStatus_OK;
}
}
