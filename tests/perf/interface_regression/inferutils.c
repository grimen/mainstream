/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "nvdsinfer_dbscan.h"
#include "cpu_warm.h"
#include "loaded_modules.h"
#include "memory_probe.h"
struct fixture {
    NvDsInferDBScanHandle handle;
    NvDsInferDBScanClusteringParams params;
    NvDsInferObjectDetectionInfo boxes[32];
    size_t count;
};
static uint64_t now(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC_RAW, &t));
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
/* Canonicalize output order and quantize coordinates at 0.001 pixels. */
static int compare_box(const void *a, const void *b)
{
    const NvDsInferObjectDetectionInfo *x = a, *y = b;
    if (x->classId != y->classId)
        return x->classId < y->classId ? -1 : 1;
    const float lhs[] = {x->left, x->top, x->width, x->height, x->detectionConfidence};
    const float rhs[] = {y->left, y->top, y->width, y->height, y->detectionConfidence};
    for (unsigned i = 0; i < 5; ++i)
        if (lhs[i] != rhs[i])
            return lhs[i] < rhs[i] ? -1 : 1;
    return 0;
}
static uint64_t mix(uint64_t hash, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i) {
        hash = (hash ^ (value & 255)) * UINT64_C(1099511628211);
        value >>= 8;
    }
    return hash;
}
static void infer_setup(struct fixture *f, unsigned which, unsigned pattern)
{
    memset(f, 0, sizeof(*f));
    if (which) {
        f->handle = NvDsInferDBScanCreate();
        assert(f->handle);
    }
    f->count = 32;
    f->params.eps = 0.5f;
    f->params.minBoxes = 1;
    f->params.thresholdATHR = 60;
    for (unsigned j = 0; j < 32; ++j) {
        f->boxes[j].classId = 0;
        f->boxes[j].left = pattern ? (j / 4) * 128 + (j % 4) * 2 : j * 64;
        f->boxes[j].top = 0;
        f->boxes[j].width = 32;
        f->boxes[j].height = 24;
        f->boxes[j].detectionConfidence = 0.9f;
    }
}
static void infer_invoke(struct fixture *f, unsigned which)
{
    switch (which) {
        case 0:
            f->handle = NvDsInferDBScanCreate();
            break;
        case 1:
            NvDsInferDBScanDestroy(f->handle);
            f->handle = NULL;
            break;
        case 2:
            NvDsInferDBScanCluster(f->handle, &f->params, f->boxes, &f->count);
            break;
        case 3:
            NvDsInferDBScanClusterHybrid(f->handle, &f->params, f->boxes, &f->count);
            break;
    }
}
static uint64_t infer_check(struct fixture *f, unsigned which, unsigned pattern,
                            uint64_t output_digest)
{
    if (which != 1)
        assert(f->handle);
    assert(f->count == ((which == 2 && pattern) ? 8u : 32u));
    qsort(f->boxes, f->count, sizeof(f->boxes[0]), compare_box);
    output_digest = mix(output_digest, f->count);
    for (unsigned j = 0; j < f->count; ++j) {
        NvDsInferObjectDetectionInfo *b = &f->boxes[j];
        output_digest = mix(output_digest, b->classId);
        const float values[] = {b->left, b->top, b->width, b->height, b->detectionConfidence};
        for (unsigned k = 0; k < 5; ++k) {
            assert(values[k] >= 0 && values[k] <= 1000000);
            output_digest = mix(output_digest, (uint64_t)(values[k] * 1000.0 + 0.5));
        }
    }

    return output_digest;
}
int main(int argc, char **argv)
{
    const char *names[] = {"NvDsInferDBScanCreate", "NvDsInferDBScanDestroy",
                           "NvDsInferDBScanCluster", "NvDsInferDBScanClusterHybrid"};
    if (argc == 2 && !strcmp(argv[1], "--list")) {
        for (unsigned i = 0; i < 4; ++i)
            puts(names[i]);
        return 0;
    }
    if (argc != 3 && !perf_memory_requested(argc, argv))
        return 2;
    unsigned which = 4;
    for (unsigned i = 0; i < 4; ++i)
        if (!strcmp(argv[1], names[i]))
            which = i;
    char *end;
    unsigned long n = strtoul(argv[2], &end, 10);
    if (*end || n < 1 || n > 4096 || which == 4)
        return 2;
    if (perf_memory_requested(argc, argv)) {
        PERF_MEMORY_PROFILE(names[which], n, dlsym(RTLD_DEFAULT, names[which]), {
            struct fixture fixture;
            unsigned pattern = perf_memory_iteration % 2;
            infer_setup(&fixture, which, pattern);
            infer_invoke(&fixture, which);
            perf_memory_output_digest =
                infer_check(&fixture, which, pattern, perf_memory_output_digest);
            if (fixture.handle)
                NvDsInferDBScanDestroy(fixture.handle);
        });
        return 0;
    }
    /* Batch timing uses one clock pair per window, so no overhead is
     * subtracted here; only the equal CPU warm-up is recorded. */
    const uint64_t warmed_ns = cpu_warm();
    struct fixture *f = calloc(n, sizeof(*f));
    assert(f);
    for (unsigned long i = 0; i < n; ++i) {
        infer_setup(f + i, which, i % 2);
    }
    uint64_t start = now();
    for (unsigned long i = 0; i < n; ++i) {
        infer_invoke(f + i, which);
    }
    uint64_t elapsed = now() - start;
    uint64_t output_digest = UINT64_C(14695981039346656037);
    for (unsigned long i = 0; i < n; ++i) {
        output_digest = infer_check(f + i, which, i % 2, output_digest);
        if (f[i].handle)
            NvDsInferDBScanDestroy(f[i].handle);
    }
    free(f);
    Dl_info binding = {0};
    dladdr(dlsym(RTLD_DEFAULT, names[which]), &binding);
    printf("BENCHMARK_JSON "
           "{\"symbol\":\"%s\",\"operations\":%lu,\"elapsed_ns\":%llu,\"valid\":true,\"module\":\"%"
           "s\",\"check_digest\":\"%016llx\",\"serial\":false,\"cpu_warmup_ns\":%llu",
           names[which], n, (unsigned long long)elapsed, binding.dli_fname ? binding.dli_fname : "",
           (unsigned long long)output_digest, (unsigned long long)warmed_ns);
    perf_print_loaded_modules();
    puts("}");
    return 0;
}
