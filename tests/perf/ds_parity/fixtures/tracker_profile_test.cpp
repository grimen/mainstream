/* SPDX-License-Identifier: Apache-2.0 */
#include "../tracker_phase_observer.h"
#include <cassert>

static uint64_t ticks[] = {100, 130, 135, 180, 200};
static unsigned tick, calls;
static NvMOTStatus status;
static NvMOTProcessParams *expected_input;
static NvMOTTrackedObjBatch *expected_output;
static uint64_t clock_ns()
{
    return ticks[tick++];
}
static NvMOTStatus delegate(NvMOTContextHandle context, NvMOTProcessParams *input,
                            NvMOTTrackedObjBatch *output)
{
    assert(context == reinterpret_cast<NvMOTContextHandle>(7));
    assert(input == expected_input && output == expected_output);
    ++calls;
    output->list[0].list[0].trackingId = 91;
    output->list[0].numFilled = 1;
    return status;
}
int main()
{
    float masks[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    NvMOTTrackedObj objects[2] = {};
    objects[0].mask.data = masks;
    objects[0].mask.allocatedSize = 3;
    objects[1].mask.data = masks + 3;
    objects[1].mask.allocatedSize = 5;
    NvMOTTrackedObjList list = {};
    list.list = objects;
    list.numAllocated = 2;
    NvMOTTrackedObjBatch output = {};
    output.list = &list;
    output.numAllocated = output.numFilled = 1;
    NvMOTProcessParams input = {};
    input.numFrames = 1;
    expected_input = &input;
    expected_output = &output;
    for (NvMOTStatus code : {NvMOTStatus_OK, NvMOTStatus_Error}) {
        status = code;
        tick = calls = 0;
        TrackerPhaseObservation observation(delegate, clock_ns);
        observation.begin();
        assert(observation.invoke(reinterpret_cast<NvMOTContextHandle>(7), &input, &output) ==
               code);
        observation.finish();
        assert(observation.valid && calls == 1 && observation.calls == 1);
        assert(observation.failures == (code != NvMOTStatus_OK));
        assert(observation.mask_capacity_bytes == sizeof masks && observation.mask_slots == 2);
        assert(observation.preparation_ns == 30 && observation.observer_ns == 5);
        assert(observation.process_ns == 45 && observation.attachment_cleanup_ns == 20);
        assert(observation.total_ns == 100);
        assert(objects[0].trackingId == 91 && list.numFilled == 1);
        assert(objects[0].mask.data == masks && objects[1].mask.allocatedSize == 5);
        assert(masks[0] == 1 && masks[7] == 8);
    }
    tick = calls = 0;
    ticks[3] = 120;
    TrackerPhaseObservation reversed(delegate, clock_ns);
    reversed.begin();
    reversed.invoke(reinterpret_cast<NvMOTContextHandle>(7), &input, &output);
    reversed.finish();
    assert(!reversed.valid && calls == 1);
    tick = 0;
    TrackerPhaseObservation absent(delegate, clock_ns);
    absent.begin();
    absent.finish();
    assert(!absent.valid);
}
