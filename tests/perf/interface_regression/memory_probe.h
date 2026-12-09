/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MAINSTREAM_PERF_MEMORY_PROBE_H
#define MAINSTREAM_PERF_MEMORY_PROBE_H
#include <assert.h>
#include <dlfcn.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#define PERF_MEMORY_EPOCHS 10
#define PERF_MEMORY_WARMUP 256
struct perf_memory_sample {
    unsigned long long heap, rss;
};
static uint64_t perf_memory_output_digest;
static int perf_memory_requested(int argc, char **argv)
{
    return argc == 4 && !strcmp(argv[3], "--memory");
}
static struct perf_memory_sample perf_memory_read(void)
{
    struct mallinfo2 mi = mallinfo2();
    unsigned long long pages, resident;
    FILE *f = fopen("/proc/self/statm", "r");
    assert(f && fscanf(f, "%llu %llu", &pages, &resident) == 2);
    fclose(f);
    long page_size = sysconf(_SC_PAGESIZE);
    assert(page_size > 0);
    return (struct perf_memory_sample){(unsigned long long)mi.uordblks + mi.hblkhd,
                                       resident * (unsigned long long)page_size};
}
static void perf_memory_emit(const char *symbol, unsigned long cycles, void *binding,
                             const struct perf_memory_sample *samples)
{
    Dl_info module;
    memset(&module, 0, sizeof(module));
    assert(dladdr(binding, &module) && module.dli_fname);
    printf("MEMORY_JSON {\"symbol\":\"%s\",\"module\":\"%s\",\"valid\":true,"
           "\"warmup_cycles\":%d,\"epochs\":%d,\"cycles_per_epoch\":%lu,"
           "\"check_digest\":\"%016llx\",\"samples\":[",
           symbol, module.dli_fname, PERF_MEMORY_WARMUP, PERF_MEMORY_EPOCHS, cycles,
           (unsigned long long)perf_memory_output_digest);
    for (unsigned i = 0; i <= PERF_MEMORY_EPOCHS; i++)
        printf("%s{\"cycles\":%lu,\"heap_bytes\":%llu,\"rss_bytes\":%llu}", i ? "," : "",
               cycles * i, samples[i].heap, samples[i].rss);
    puts("]}");
}
/* The caller supplies a typed complete lifecycle, preserving its semantic
 * checks and ownership release. Memory sampling runs outside each lifecycle. */
#define PERF_MEMORY_PROFILE(symbol, cycles, binding, ...)                                          \
    do {                                                                                           \
        struct perf_memory_sample perf_memory_samples[PERF_MEMORY_EPOCHS + 1];                     \
        for (unsigned long perf_memory_iteration = 0; perf_memory_iteration < PERF_MEMORY_WARMUP;  \
             ++perf_memory_iteration) {                                                            \
            __VA_ARGS__;                                                                           \
        }                                                                                          \
        perf_memory_samples[0] = perf_memory_read();                                               \
        for (unsigned perf_memory_epoch = 1; perf_memory_epoch <= PERF_MEMORY_EPOCHS;              \
             ++perf_memory_epoch) {                                                                \
            for (unsigned long perf_memory_iteration = 0; perf_memory_iteration < (cycles);        \
                 ++perf_memory_iteration) {                                                        \
                __VA_ARGS__;                                                                       \
            }                                                                                      \
            perf_memory_samples[perf_memory_epoch] = perf_memory_read();                           \
        }                                                                                          \
        perf_memory_emit(symbol, cycles, binding, perf_memory_samples);                            \
    } while (0)
#endif
