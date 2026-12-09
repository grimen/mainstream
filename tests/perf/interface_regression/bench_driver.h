/* SPDX-License-Identifier: Apache-2.0 */
/* Each adapter supplies perf_names, perf_fixture, prepare/setup/invoke/check/cleanup. */
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cpu_warm.h"
#include "loaded_modules.h"
#include "memory_probe.h"
#include "sampling.h"
static uint64_t perf_now(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC_RAW, &t));
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
/* Cost of one empty clock pair in this process. Serial workloads read the
 * clock around every call, so this cost would otherwise be added to both
 * sides of the ratio and hide regressions in short calls. The minimum of
 * many empty pairs is used: it never over-corrects, so a corrected window
 * stays positive. The same client binary calibrates on both sides. */
static uint64_t perf_timer_overhead(void)
{
    uint64_t best = UINT64_MAX;
    for (int i = 0; i < 4096; ++i) {
        uint64_t start = perf_now();
        uint64_t stop = perf_now();
        if (stop - start < best)
            best = stop - start;
    }
    return best;
}
int main(int argc, char **argv)
{
    perf_prepare(argc, argv);
    const size_t count = sizeof(perf_names) / sizeof(*perf_names);
    if (argc == 2 && !strcmp(argv[1], "--list")) {
        for (size_t i = 0; i < count; ++i)
            puts(perf_names[i]);
        return 0;
    }
    if (argc != 3 && !perf_memory_requested(argc, argv))
        return 2;
    char *end;
    unsigned long n = strtoul(argv[2], &end, 10);
    if (*end || n < 1 || n > 4096)
        return 2;
    size_t which = count;
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(argv[1], perf_names[i]))
            which = i;
    if (which == count)
        return 2;
    if (perf_memory_requested(argc, argv)) {
#ifdef PERF_BINDING_POINTER
        void *binding = PERF_BINDING_POINTER(which);
#else
        void *binding = dlsym(RTLD_DEFAULT, perf_names[which]);
#endif
        PERF_MEMORY_PROFILE(perf_names[which], n, binding, {
            struct perf_fixture fixture;
            perf_setup(&fixture, which);
            perf_invoke(&fixture, which);
            perf_check(&fixture, which);
#ifdef PERF_HAS_DIGEST
            perf_memory_output_digest = perf_output_digest;
#endif
            perf_cleanup(&fixture, which);
        });
        return 0;
    }
    struct perf_fixture warm;
    perf_setup(&warm, which);
    perf_invoke(&warm, which);
    perf_check(&warm, which);
    perf_cleanup(&warm, which);
    /* Warm the CPU right before each timed window so the clock-pair
     * calibration and that window run at the same settled frequency. */
    uint64_t warmed_ns, timer_overhead;
    unsigned long repeats = perf_sampling_repeats(perf_names[which]);
    uint64_t elapsed = 0, timer_pairs = 0;
    if (perf_serial) {
        warmed_ns = cpu_warm();
        timer_overhead = perf_timer_overhead();
        for (size_t i = 0; i < n; ++i) {
            struct perf_fixture f;
            perf_setup(&f, which);
            uint64_t start = perf_now();
            perf_invoke(&f, which);
            elapsed += perf_now() - start;
            ++timer_pairs;
            perf_check(&f, which);
            perf_cleanup(&f, which);
        }
    }
    else {
        struct perf_fixture *f = (struct perf_fixture *)calloc(n, sizeof(*f));
        assert(f);
        for (size_t i = 0; i < n; ++i)
            perf_setup(f + i, which);
        warmed_ns = cpu_warm();
        timer_overhead = perf_timer_overhead();
        uint64_t start = perf_now();
        if (repeats == 1) {
            for (size_t i = 0; i < n; ++i)
                perf_invoke(f + i, which);
        }
        else {
            for (size_t i = 0; i < n; ++i) {
#ifdef PERF_REPEAT_INVOKE
                PERF_REPEAT_INVOKE(f + i, which, repeats);
#else
                assert(!"constant getters require a typed repeat adapter");
#endif
            }
        }
        elapsed = perf_now() - start;
        timer_pairs = 1;
        for (size_t i = 0; i < n; ++i) {
            perf_check(f + i, which);
            perf_cleanup(f + i, which);
        }
        free(f);
    }
    if (elapsed <= timer_pairs * timer_overhead) {
        fprintf(stderr, "timed window is not above the calibrated timer overhead\n");
        return 3;
    }
    const uint64_t corrected = elapsed - timer_pairs * timer_overhead;
    Dl_info binding;
    memset(&binding, 0, sizeof(binding));
#ifdef PERF_BINDING_POINTER
    dladdr(PERF_BINDING_POINTER(which), &binding);
#else
    dladdr(dlsym(RTLD_DEFAULT, perf_names[which]), &binding);
#endif
    printf("BENCHMARK_JSON "
           "{\"symbol\":\"%s\",\"operations\":%lu,\"elapsed_ns\":%llu,\"valid\":true,\"module\":\"%"
           "s\"",
           perf_names[which], n * repeats, (unsigned long long)corrected,
           binding.dli_fname ? binding.dli_fname : "");
    printf(",\"raw_elapsed_ns\":%llu,\"timer_pairs\":%llu,\"timer_overhead_ns\":%llu",
           (unsigned long long)elapsed, (unsigned long long)timer_pairs,
           (unsigned long long)timer_overhead);
    perf_print_loaded_modules();
#ifdef PERF_HAS_DIGEST
    printf(",\"check_digest\":\"%016llx\"", (unsigned long long)perf_output_digest);
#endif
    printf(",\"serial\":%s,\"cpu_warmup_ns\":%llu", perf_serial ? "true" : "false",
           (unsigned long long)warmed_ns);
    puts("}");

    return 0;
}
