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
    if (argc != 3)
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
    struct perf_fixture warm;
    perf_setup(&warm, which);
    perf_invoke(&warm, which);
    perf_check(&warm, which);
    perf_cleanup(&warm, which);
    /* Warm the CPU first so the clock-pair calibration and the timed window
     * both run at the same settled frequency. */
    const uint64_t warmed_ns = cpu_warm();
    const uint64_t timer_overhead = perf_timer_overhead();
    uint64_t elapsed = 0, timer_pairs = 0;
    if (perf_serial) {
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
        uint64_t start = perf_now();
        for (size_t i = 0; i < n; ++i)
            perf_invoke(f + i, which);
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
           perf_names[which], n, (unsigned long long)corrected,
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
