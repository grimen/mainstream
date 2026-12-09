/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MAINSTREAM_PERF_TRACKER_PHASE_OBSERVER_H
#define MAINSTREAM_PERF_TRACKER_PHASE_OBSERVER_H

#include "nvdstracker.h"
#include <chrono>
#include <cstdint>
#include <initializer_list>

/* Diagnostic only: a caller owns the outer scope and supplies the real public
 * Process callback. No argument, status, output or mask storage is replaced. */
struct TrackerPhaseObservation {
    using Process = NvMOTStatus (*)(NvMOTContextHandle, NvMOTProcessParams *,
                                    NvMOTTrackedObjBatch *);
    using Clock = uint64_t (*)();
    Process delegate;
    Clock clock;
    bool valid = true;
    unsigned calls = 0, failures = 0;
    uint64_t mask_slots = 0, mask_capacity_bytes = 0;
    uint64_t preparation_ns = 0, observer_ns = 0, process_ns = 0;
    uint64_t attachment_cleanup_ns = 0, total_ns = 0;
    uint64_t begin_ns = 0, enter_ns = 0, process_begin_ns = 0, process_end_ns = 0;
    bool begun = false;

    static uint64_t monotonic_ns()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    explicit TrackerPhaseObservation(Process callback, Clock now = monotonic_ns)
        : delegate(callback), clock(now)
    {
    }
    void begin()
    {
        valid = valid && !begun;
        begun = true;
        begin_ns = clock();
    }
    NvMOTStatus invoke(NvMOTContextHandle context, NvMOTProcessParams *input,
                       NvMOTTrackedObjBatch *output)
    {
        enter_ns = clock();
        valid = valid && begun && calls == 0;
        ++calls;
        if (!input || !output || !output->list || input->numFrames > output->numAllocated)
            valid = false;
        else {
            for (uint32_t f = 0; f < input->numFrames; ++f) {
                const auto &list = output->list[f];
                if (!list.list && list.numAllocated)
                    valid = false;
                else {
                    for (uint32_t i = 0; i < list.numAllocated; ++i) {
                        const auto &mask = list.list[i].mask;
                        if (mask.data) {
                            ++mask_slots;
                            mask_capacity_bytes += uint64_t(mask.allocatedSize) * sizeof(float);
                        }
                    }
                }
            }
        }
        process_begin_ns = clock();
        NvMOTStatus result = delegate(context, input, output);
        process_end_ns = clock();
        failures += result != NvMOTStatus_OK;
        return result;
    }
    void finish()
    {
        uint64_t end = clock();
        valid = valid && begun && calls == 1 && begin_ns <= enter_ns &&
                enter_ns <= process_begin_ns && process_begin_ns <= process_end_ns &&
                process_end_ns <= end;
        if (valid) {
            preparation_ns = enter_ns - begin_ns;
            observer_ns = process_begin_ns - enter_ns;
            process_ns = process_end_ns - process_begin_ns;
            attachment_cleanup_ns = end - process_end_ns;
            total_ns = end - begin_ns;
        }
        begun = false;
    }
};
#endif
