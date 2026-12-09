/* SPDX-License-Identifier: Apache-2.0 */
/* Equal CPU warm-up before sampling prevents DVFS/startup from dominating
 * nanosecond APIs. The warm-up is recorded, never subtracted; clock-pair
 * calibration lives in bench_driver.h (perf_timer_overhead). */
#ifndef INTERFACE_CPU_WARM_H
#define INTERFACE_CPU_WARM_H
#include <assert.h>
#include <stdint.h>
#include <time.h>
static uint64_t cpu_warm_now(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC_RAW, &t));
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
static uint64_t cpu_warm(void)
{
    volatile uint64_t value = 1;
    uint64_t start = cpu_warm_now(), end;
    do {
        for (unsigned i = 0; i < 1024; ++i)
            value = value * UINT64_C(6364136223846793005) + 1;
        end = cpu_warm_now();
    } while (end - start < UINT64_C(250000000));
    return end - start;
}
#endif
