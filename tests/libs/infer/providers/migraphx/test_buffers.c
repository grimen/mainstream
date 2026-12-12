/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include "provider.h"
#include "mgx_api.h"
#include <dirent.h>
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const unsigned char k_tiny_add_golden[] = {
    0x08, 0x08, 0x12, 0x0d, 0x6d, 0x61, 0x69, 0x6e, 0x73, 0x74, 0x72, 0x65, 0x61, 0x6d, 0x2d, 0x62,
    0x34, 0x3a, 0x85, 0x01, 0x0a, 0x13, 0x0a, 0x01, 0x41, 0x0a, 0x01, 0x42, 0x12, 0x01, 0x43, 0x1a,
    0x03, 0x61, 0x64, 0x64, 0x22, 0x03, 0x41, 0x64, 0x64, 0x12, 0x08, 0x74, 0x69, 0x6e, 0x79, 0x5f,
    0x61, 0x64, 0x64, 0x5a, 0x20, 0x0a, 0x01, 0x41, 0x12, 0x1b, 0x0a, 0x19, 0x08, 0x01, 0x12, 0x15,
    0x0a, 0x07, 0x12, 0x05, 0x62, 0x61, 0x74, 0x63, 0x68, 0x0a, 0x02, 0x08, 0x03, 0x0a, 0x02, 0x08,
    0x08, 0x0a, 0x02, 0x08, 0x08, 0x5a, 0x20, 0x0a, 0x01, 0x42, 0x12, 0x1b, 0x0a, 0x19, 0x08, 0x01,
    0x12, 0x15, 0x0a, 0x07, 0x12, 0x05, 0x62, 0x61, 0x74, 0x63, 0x68, 0x0a, 0x02, 0x08, 0x03, 0x0a,
    0x02, 0x08, 0x08, 0x0a, 0x02, 0x08, 0x08, 0x62, 0x20, 0x0a, 0x01, 0x43, 0x12, 0x1b, 0x0a, 0x19,
    0x08, 0x01, 0x12, 0x15, 0x0a, 0x07, 0x12, 0x05, 0x62, 0x61, 0x74, 0x63, 0x68, 0x0a, 0x02, 0x08,
    0x03, 0x0a, 0x02, 0x08, 0x08, 0x0a, 0x02, 0x08, 0x08, 0x42, 0x02, 0x10, 0x0d};

/* Identity may return an alias of the padded input; no backend output allocation. */
static const unsigned char k_tiny_identity[] = {
    0x08, 0x08, 0x3a, 0x56, 0x0a, 0x10, 0x0a, 0x01, 0x41, 0x12, 0x01, 0x43, 0x22, 0x08, 0x49, 0x64,
    0x65, 0x6e, 0x74, 0x69, 0x74, 0x79, 0x5a, 0x20, 0x0a, 0x01, 0x41, 0x12, 0x1b, 0x0a, 0x19, 0x08,
    0x01, 0x12, 0x15, 0x0a, 0x07, 0x12, 0x05, 0x62, 0x61, 0x74, 0x63, 0x68, 0x0a, 0x02, 0x08, 0x03,
    0x0a, 0x02, 0x08, 0x08, 0x0a, 0x02, 0x08, 0x08, 0x62, 0x20, 0x0a, 0x01, 0x43, 0x12, 0x1b, 0x0a,
    0x19, 0x08, 0x01, 0x12, 0x15, 0x0a, 0x07, 0x12, 0x05, 0x62, 0x61, 0x74, 0x63, 0x68, 0x0a, 0x02,
    0x08, 0x03, 0x0a, 0x02, 0x08, 0x08, 0x0a, 0x02, 0x08, 0x08, 0x42, 0x02, 0x10, 0x0d,
};

static int failures, alloc_calls, free_calls, parameter_queries, fail_allocation, fail_binding;
static int cache_loads, compile_calls;
static int (*real_alloc)(void **, size_t);
static int (*real_free)(void *);
static int (*real_parameter_shapes)(void **, void *);
static int (*real_add)(void *, const char *, const void *);
static int (*real_load)(void **, const char *, void *);
static int (*real_compile)(void *, void *, void *);
static int (*real_copy)(void *, const void *, size_t, int);
static int fail_copy, device_copies, sync_calls, fail_stream_destroy, fail_retire_capture;
static void *abandoned_stream;
static void *live[128];
static int graph_begin_calls, graph_launch_calls, capture_failure, fail_invalid_capture,
    fail_fallback_stream;
static int fail_begin, fail_end, fail_instantiate, fail_launch, fail_sync, fail_event_setup,
    fail_stream_setup;
static void *live_graphs[128], *live_execs[128], *live_events[128], *live_streams[128];
static int (*real_begin)(void *, int);
static int (*real_end)(void *, void **);
static int (*real_instantiate)(void **, void *, void **, char *, size_t);
static int (*real_launch)(void *, void *);
static int (*real_graph_destroy)(void *);
static int (*real_exec_destroy)(void *);
static int (*real_sync)(void *);
static int (*real_event_create)(void **, unsigned);
static int (*real_event_destroy)(void *);
static int (*real_stream_create)(void **);
static int (*real_stream_flags)(void **, unsigned);
static int (*real_stream_destroy)(void *);
static int (*real_is_capturing)(void *, int *);
static int force_capturing;

#define CHECK(c, msg)                                                                              \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, msg);                                       \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

void *__real_dlsym(void *handle, const char *name);

static void remember(void **slots, void *handle)
{
    for (size_t i = 0; i < 128; i++) {
        if (!slots[i]) {
            slots[i] = handle;
            return;
        }
    }
    CHECK(0, "graph observer has capacity");
}

static void forget(void **slots, void *handle)
{
    for (size_t i = 0; i < 128; i++) {
        if (handle && slots[i] == handle) {
            slots[i] = NULL;
            return;
        }
    }
    CHECK(0, "graph resources are destroyed exactly once");
}

static int observed_begin(void *stream, int mode)
{
    graph_begin_calls++;
    if (fail_begin) {
        fail_begin = 0;
        return 900;
    }
    int status = real_begin(stream, mode);
    if (status == 0 && fail_invalid_capture) {
        fail_invalid_capture = 0;
        CHECK(real_sync(stream) != 0, "real forbidden synchronization invalidates capture");
        /* Older ROCm leaves an invalidated stream marked as capturing after
         * EndCapture (ROCm 7.2 / MIGraphX 10.2 report it ended). Modes 9 and
         * 10 reproduce that state so the provider retires the stream. */
        if (capture_failure == 9 || capture_failure == 10)
            force_capturing = 1;
        if (capture_failure == 9)
            fail_fallback_stream = 1;
        if (fail_retire_capture) {
            fail_retire_capture = 0;
            fail_stream_destroy = 1;
        }
    }
    return status;
}

static int observed_end(void *stream, void **graph)
{
    int status = real_end(stream, graph);
    if (*graph)
        remember(live_graphs, *graph);
    /* Always end actual capture before injecting failure, so this tests cleanup
     * and ordinary execution recovery without leaving a live capture behind. */
    if (fail_end) {
        fail_end = 0;
        return 901;
    }
    return status;
}

static int observed_instantiate(void **exec, void *graph, void **node, char *log, size_t size)
{
    if (fail_instantiate) {
        fail_instantiate = 0;
        *exec = NULL;
        return 2;
    }
    int status = real_instantiate(exec, graph, node, log, size);
    if (*exec)
        remember(live_execs, *exec);
    return status;
}

static int observed_launch(void *exec, void *stream)
{
    graph_launch_calls++;
    if (fail_launch) {
        fail_launch = 0;
        return 1;
    }
    return real_launch(exec, stream);
}

static int observed_graph_destroy(void *graph)
{
    forget(live_graphs, graph);
    return real_graph_destroy(graph);
}

static int observed_exec_destroy(void *exec)
{
    forget(live_execs, exec);
    return real_exec_destroy(exec);
}

static int observed_sync(void *stream)
{
    sync_calls++;
    CHECK(!abandoned_stream || stream != abandoned_stream,
          "a stream whose destruction failed is never waited on again");
    int status = real_sync(stream);
    if (fail_sync) {
        fail_sync = 0;
        return 1;
    }
    return status;
}

static int observed_event_create(void **event, unsigned flags)
{
    if (fail_event_setup) {
        fail_event_setup = 0;
        *event = NULL;
        return 2;
    }
    int status = real_event_create(event, flags);
    if (*event)
        remember(live_events, *event);
    return status;
}

static int observed_event_destroy(void *event)
{
    forget(live_events, event);
    return real_event_destroy(event);
}

static int observed_stream_create(void **stream)
{
    if (fail_fallback_stream) {
        fail_fallback_stream = 0;
        *stream = NULL;
        return 2;
    }
    int status = real_stream_create(stream);
    if (*stream)
        remember(live_streams, *stream);
    return status;
}

static int observed_stream_flags(void **stream, unsigned flags)
{
    /* HIP stores a stream handle only when it creates one: a failed create
     * leaves *stream alone, and the provider falls back to hipStreamCreate. */
    if (fail_stream_setup) {
        fail_stream_setup = 0;
        return 2;
    }
    int status = real_stream_flags(stream, flags);
    if (*stream)
        remember(live_streams, *stream);
    return status;
}

static int observed_is_capturing(void *stream, int *status)
{
    int rc = real_is_capturing(stream, status);
    if (force_capturing && rc == 0) {
        force_capturing = 0;
        *status = 1; /* hipStreamCaptureStatusActive */
    }
    return rc;
}

static int observed_stream_destroy(void *stream)
{
    forget(live_streams, stream);
    if (fail_stream_destroy) {
        /* The handle stays alive and passes to the test, which proves the
         * provider neither reuses nor destroys it again and frees it itself. */
        fail_stream_destroy = 0;
        abandoned_stream = stream;
        return 2;
    }
    return real_stream_destroy(stream);
}

static int observed_alloc(void **ptr, size_t size)
{
    alloc_calls++;
    if (fail_allocation) {
        fail_allocation = 0;
        *ptr = NULL;
        return 2;
    }
    int status = real_alloc(ptr, size);
    if (!status && *ptr) {
        for (size_t i = 0; i < 128; i++) {
            if (!live[i]) {
                live[i] = *ptr;
                return status;
            }
        }
        CHECK(0, "allocation observer has capacity");
    }
    return status;
}

static int observed_copy(void *dst, const void *src, size_t bytes, int kind)
{
    if (kind == 3)
        device_copies++;
    if (fail_copy && kind == 3) {
        fail_copy = 0;
        return 1;
    }
    return real_copy(dst, src, bytes, kind);
}

static int observed_free(void *ptr)
{
    free_calls++;
    for (size_t i = 0; i < 128; i++) {
        if (ptr && live[i] == ptr) {
            live[i] = NULL;
            return real_free(ptr);
        }
    }
    CHECK(!ptr, "provider frees only its own live allocations exactly once");
    return real_free(ptr);
}

static int observed_parameter_shapes(void **out, void *program)
{
    parameter_queries++;
    return real_parameter_shapes(out, program);
}

static int observed_add(void *parameters, const char *name, const void *argument)
{
    if (fail_binding) {
        fail_binding = 0;
        return 1;
    }
    return real_add(parameters, name, argument);
}

/* Count only loads that yielded a program: a rejected cache file falls back
 * to compilation and must not be mistaken for a reload. */
static int observed_load(void **program, const char *path, void *options)
{
    int status = real_load(program, path, options);
    if (!status && program && *program)
        cache_loads++;
    return status;
}

static int observed_compile(void *program, void *target, void *options)
{
    compile_calls++;
    return real_compile(program, target, options);
}

void *__wrap_dlsym(void *handle, const char *name)
{
    if (getenv("MAINSTREAM_TEST_HIDE_GRAPH") &&
        (!strncmp(name, "hipGraph", 8) || !strncmp(name, "hipStreamBeginCapture", 21) ||
         !strncmp(name, "hipStreamEndCapture", 19) || !strcmp(name, "hipStreamIsCapturing")))
        return NULL;
    void *symbol = __real_dlsym(handle, name);
    if (symbol && !strcmp(name, "hipMemcpy")) {
        real_copy = (int (*)(void *, const void *, size_t, int))symbol;
        return (void *)observed_copy;
    }
    if (symbol && !strcmp(name, "hipStreamCreate")) {
        real_stream_create = (int (*)(void **))symbol;
        return (void *)observed_stream_create;
    }
    if (symbol && !strcmp(name, "hipStreamCreateWithFlags")) {
        real_stream_flags = (int (*)(void **, unsigned))symbol;
        return (void *)observed_stream_flags;
    }
    if (symbol && !strcmp(name, "hipStreamIsCapturing")) {
        real_is_capturing = (int (*)(void *, int *))symbol;
        return (void *)observed_is_capturing;
    }
    if (symbol && !strcmp(name, "hipStreamDestroy")) {
        real_stream_destroy = (int (*)(void *))symbol;
        return (void *)observed_stream_destroy;
    }
    if (symbol && !strcmp(name, "hipEventCreateWithFlags")) {
        real_event_create = (int (*)(void **, unsigned))symbol;
        return (void *)observed_event_create;
    }
    if (symbol && !strcmp(name, "hipEventDestroy")) {
        real_event_destroy = (int (*)(void *))symbol;
        return (void *)observed_event_destroy;
    }
    if (symbol && !strcmp(name, "hipStreamBeginCapture")) {
        real_begin = (int (*)(void *, int))symbol;
        return (void *)observed_begin;
    }
    if (symbol && !strcmp(name, "hipStreamEndCapture")) {
        real_end = (int (*)(void *, void **))symbol;
        return (void *)observed_end;
    }
    if (symbol && !strcmp(name, "hipGraphInstantiate")) {
        real_instantiate = (int (*)(void **, void *, void **, char *, size_t))symbol;
        return (void *)observed_instantiate;
    }
    if (symbol && !strcmp(name, "hipGraphLaunch")) {
        real_launch = (int (*)(void *, void *))symbol;
        return (void *)observed_launch;
    }
    if (symbol && !strcmp(name, "hipGraphDestroy")) {
        real_graph_destroy = (int (*)(void *))symbol;
        return (void *)observed_graph_destroy;
    }
    if (symbol && !strcmp(name, "hipGraphExecDestroy")) {
        real_exec_destroy = (int (*)(void *))symbol;
        return (void *)observed_exec_destroy;
    }
    if (symbol && !strcmp(name, "hipStreamSynchronize")) {
        real_sync = (int (*)(void *))symbol;
        return (void *)observed_sync;
    }
    if (symbol && !strcmp(name, "hipMalloc")) {
        real_alloc = (int (*)(void **, size_t))symbol;
        return (void *)observed_alloc;
    }
    if (symbol && !strcmp(name, "hipFree")) {
        real_free = (int (*)(void *))symbol;
        return (void *)observed_free;
    }
    if (symbol && !strcmp(name, "migraphx_program_get_parameter_shapes")) {
        real_parameter_shapes = (int (*)(void **, void *))symbol;
        return (void *)observed_parameter_shapes;
    }
    if (symbol && !strcmp(name, "migraphx_program_parameters_add")) {
        real_add = (int (*)(void *, const char *, const void *))symbol;
        return (void *)observed_add;
    }
    if (symbol && !strcmp(name, "migraphx_load")) {
        real_load = (int (*)(void **, const char *, void *))symbol;
        return (void *)observed_load;
    }
    if (symbol && !strcmp(name, "migraphx_program_compile")) {
        real_compile = (int (*)(void *, void *, void *))symbol;
        return (void *)observed_compile;
    }
    return symbol;
}

/* Every element of the first `rows` batch rows equals `value`; the padded
 * tail up to the fixed capacity of four rows is zero. */
static int output_matches(int (*copy)(void *, const void *, size_t, int),
                          const ProviderTensor *output, int64_t rows, float value)
{
    float result[4 * 3 * 8 * 8] = {0};
    if (!output || !output->ptr || !output->device ||
        copy(result, output->ptr, sizeof result, 2) != 0)
        return 0;
    for (size_t j = 0; j < sizeof result / sizeof(float); j++) {
        float want = j < (size_t)rows * 3 * 8 * 8 ? value : 0.f;
        if (fabsf(result[j] - want) > 1e-5f)
            return 0;
    }
    return 1;
}

static void run_cycles(const char *model, const char *cache, void *hip, int device, int reload,
                       int identity)
{
    int (*alloc)(void **, size_t) = __real_dlsym(hip, "hipMalloc");
    int (*release)(void *) = __real_dlsym(hip, "hipFree");
    int (*copy)(void *, const void *, size_t, int) = __real_dlsym(hip, "hipMemcpy");
    float input[2][2][4 * 3 * 8 * 8];
    void *gpu[2][2] = {{NULL}};
    if (device) {
        for (int set = 0; set < 2; set++)
            for (int i = 0; i < 2; i++)
                CHECK(alloc(&gpu[set][i], sizeof input[set][i]) == 0,
                      "allocate caller-owned changing input");
    }
    int start_loads = cache_loads, start_compiles = compile_calls;
    ProviderConfig cfg = {0};
    cfg.model_path = model;
    cfg.cache_dir = cache;
    cfg.precision = NV_PROV_FP32;
    cfg.batch_mode = 1;
    cfg.batch_fixed = 4;
    ProviderCtx *ctx = NULL;
    ProviderProgram *program = NULL;
    int64_t shape[4] = {1, 3, 8, 8};
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK && ctx,
          "create fixed-capacity context");
    if (!ctx)
        goto cleanup;
    CHECK(mgx_graph_capture_scope(NULL, 1) == NV_PROV_ERR_BAD_ARG &&
              mgx_graph_capture_scope(ctx, -1) == NV_PROV_ERR_BAD_ARG,
          "capture admission rejects invalid context and mode");
    CHECK(provider_program_get(ctx, shape, 4, 1, &program) == NV_PROV_OK && program,
          reload ? "load fixed-capacity program from cache" : "compile fixed-capacity program");
    if (!program)
        goto destroy;
    const char *graph_control = getenv("MAINSTREAM_MIGRAPHX_GRAPH");
    int graph_requested =
        graph_control && !strcmp(graph_control, "1") && !getenv("MAINSTREAM_TEST_HIDE_GRAPH");
    {
        int launches_before = graph_launch_calls, captures_before = graph_begin_calls,
            fallback_errors = 0;
        if (capture_failure == 1)
            fail_begin = 1;
        if (capture_failure == 2)
            fail_end = 1;
        if (capture_failure == 3)
            fail_instantiate = 1;
        if (capture_failure == 6)
            fail_event_setup = 1;
        if (capture_failure == 7)
            fail_stream_setup = 1;
        if (capture_failure == 8 || capture_failure == 9 || capture_failure == 10)
            fail_invalid_capture = 1;
        if (capture_failure == 10)
            fail_retire_capture = 1;
        for (int warm = 0; warm < 20; warm++) {
            if (warm == 5) {
                CHECK(graph_begin_calls == captures_before,
                      "graph control alone never admits capture during streaming");
                CHECK(mgx_graph_capture_scope(ctx, 1) == NV_PROV_OK,
                      "caller explicitly admits quiescent startup capture");
            }
            for (int i = 0; i < 2; i++) {
                for (size_t j = 0; j < sizeof input[0][i] / sizeof(float); j++)
                    input[0][i][j] = (float)(warm + i + 1);
                if (device)
                    CHECK(copy(gpu[0][i], input[0][i], sizeof input[0][i], 1) == 0,
                          "refresh stable-address graph input contents");
            }
            ProviderTensor stable[2] = {
                {.name = "A",
                 .ptr = device ? gpu[0][0] : input[0][0],
                 .shape = shape,
                 .shape_len = 4,
                 .device = device},
                {.name = "B",
                 .ptr = device ? gpu[0][1] : input[0][1],
                 .shape = shape,
                 .shape_len = 4,
                 .device = device},
            };
            if (warm == 12 && capture_failure == 4)
                fail_launch = 1;
            if (warm == 12 && capture_failure == 5)
                fail_sync = 1;
            ProviderTensor *views = NULL;
            int32_t count = 0;
            ProviderStatus status =
                provider_run(ctx, program, stable, identity ? 1 : 2, &views, &count);
            if (capture_failure == 9 && status != NV_PROV_OK) {
                CHECK(!fail_invalid_capture && !fail_fallback_stream && !fallback_errors++,
                      "fallback stream setup failure propagates once without outputs");
                CHECK(!views && !count, "failed capture recovery publishes no output views");
                status = provider_run(ctx, program, stable, identity ? 1 : 2, &views, &count);
            }
            if (warm == 12 && (capture_failure == 4 || capture_failure == 5)) {
                CHECK(status != NV_PROV_OK, "graph execution/completion failure propagates");
                CHECK(!fail_launch && !fail_sync, "execution failure hook was exercised");
                status = provider_run(ctx, program, stable, identity ? 1 : 2, &views, &count);
            }
            CHECK(status == NV_PROV_OK && count == 1 && views && views[0].device,
                  "graph or safe ordinary fallback completes synchronously");
            if (status != NV_PROV_OK || count != 1 || !views)
                break;
            float result[4 * 3 * 8 * 8] = {0};
            int copied = copy(result, views[0].ptr, sizeof result, 2) == 0;
            CHECK(copied, "graph output is ready before return");
            if (copied) {
                for (size_t j = 0; j < sizeof result / sizeof(float); j++) {
                    float want = j < 3 * 8 * 8 ? (float)(identity ? warm + 1 : 2 * warm + 3) : 0.f;
                    if (!isfinite(result[j]) || fabsf(result[j] - want) > 1e-5f) {
                        CHECK(0, "graph observes changed contents and preserves zero padding");
                        break;
                    }
                }
            }
            if (warm % 2 == 0)
                CHECK(provider_outputs_release(ctx, views) == NV_PROV_OK,
                      "release graph output views without invalidating reusable state");
        }
        CHECK(mgx_graph_capture_scope(ctx, 0) == NV_PROV_OK,
              "startup scope seals future capture without disabling replay");
        CHECK(mgx_graph_capture_scope(ctx, 1) == NV_PROV_ERR_BAD_ARG,
              "sealed startup admission cannot reopen during streaming");
        CHECK(!fail_begin && !fail_end && !fail_instantiate && !fail_event_setup &&
                  !fail_stream_setup && !fail_invalid_capture && !fail_fallback_stream &&
                  !fail_retire_capture && !fail_stream_destroy && !force_capturing,
              "requested capture failure hooks were exercised");
        if (capture_failure == 10)
            CHECK(abandoned_stream, "invalidated capture stream destruction failure was injected");
        if (capture_failure == 9)
            CHECK(fallback_errors == 1, "fallback stream setup failure can be retried");
        if (graph_requested && !identity &&
            (capture_failure == 0 || capture_failure == 4 || capture_failure == 5))
            CHECK(graph_launch_calls > launches_before, "stable inputs actually use graph replay");
        if (!graph_requested)
            CHECK(graph_launch_calls == launches_before,
                  "default or unavailable graph API uses ordinary execution");
    }
    int sealed_captures = graph_begin_calls, sealed_replays = graph_launch_calls;
    shape[0] = 4;
    for (int i = 0; i < 2; i++) {
        for (size_t j = 0; j < sizeof input[1][i] / sizeof(float); j++)
            input[1][i][j] = (float)(4 + i);
        if (device)
            CHECK(copy(gpu[1][i], input[1][i], sizeof input[1][i], 1) == 0,
                  "initialize sealed replacement input contents");
    }
    ProviderTensor rebound[2] = {
        {.name = "A",
         .ptr = device ? gpu[1][0] : input[1][0],
         .shape = shape,
         .shape_len = 4,
         .device = device},
        {.name = "B",
         .ptr = device ? gpu[1][1] : input[1][1],
         .shape = shape,
         .shape_len = 4,
         .device = device},
    };
    for (int repeat = 0; repeat < 10; repeat++) {
        ProviderTensor *views = NULL;
        int32_t count = 0;
        CHECK(provider_run(ctx, program, rebound, identity ? 1 : 2, &views, &count) == NV_PROV_OK,
              "sealed program accepts stable replacement bindings");
        if (views && count == 1) {
            float values[4 * 3 * 8 * 8] = {0};
            CHECK(copy(values, views[0].ptr, sizeof values, 2) == 0,
                  "sealed program output is ready before return");
            for (size_t j = 0; j < sizeof values / sizeof(float); j++) {
                if (!isfinite(values[j]) || fabsf(values[j] - (identity ? 4.f : 9.f)) > 1e-5f) {
                    CHECK(0, "sealed replacement inputs produce complete numerical outputs");
                    break;
                }
            }
        }
        CHECK(provider_outputs_release(ctx, views) == NV_PROV_OK,
              "sealed replacement outputs release normally");
    }
    CHECK(graph_begin_calls == sealed_captures,
          "changed pointers never trigger late recapture after startup is sealed");
    if (graph_requested && !identity && capture_failure == 0)
        CHECK(
            graph_launch_calls >= sealed_replays + 10,
            "program-owned graph input staging preserves replay across caller pointers and tails");
    int warm_alloc = 0, warm_free = 0, warm_queries = 0;
    ProviderTensor *unreleased = NULL;
    int64_t unreleased_rows = 0;
    float unreleased_value = 0.f;
    for (int iteration = 0; iteration < 9; iteration++) {
        int set = iteration % 2;
        shape[0] = iteration % 3 == 2 ? 4 : iteration % 3 == 0 ? 3 : 1;
        for (int i = 0; i < 2; i++) {
            for (size_t j = 0; j < sizeof input[set][i] / sizeof(float); j++)
                input[set][i][j] = (float)(iteration + i + 1);
            if (device)
                CHECK(copy(gpu[set][i], input[set][i], sizeof input[set][i], 1) == 0,
                      "refresh caller input values");
        }
        ProviderTensor inputs[2] = {
            {.name = "A",
             .ptr = device ? gpu[set][0] : input[set][0],
             .shape = shape,
             .shape_len = 4,
             .device = device},
            {.name = "B",
             .ptr = device ? gpu[set][1] : input[set][1],
             .shape = shape,
             .shape_len = 4,
             .device = device},
        };
        ProviderTensor *outputs = NULL;
        int32_t count = 0;
        if (iteration == 4) {
            /* The caller buffer is large enough for this view, but its height
             * does not match the compiled model. Reject before growing cached
             * padding/staging capacity, then allow the valid run below. */
            int64_t invalid_shape[4] = {1, 3, 16, 8};
            ProviderTensor invalid[2] = {inputs[0], inputs[1]};
            invalid[0].shape = invalid_shape;
            invalid[1].shape = invalid_shape;
            int before_alloc = alloc_calls, before_free = free_calls;
            CHECK(provider_run(ctx, program, invalid, identity ? 1 : 2, &outputs, &count) ==
                      NV_PROV_ERR_BAD_ARG,
                  "invalid spatial shape is rejected before staging");
            CHECK(alloc_calls == before_alloc && free_calls == before_free,
                  "invalid shapes cannot grow retained GPU capacity");
            /* The preceding run's outputs were not released. A run rejected
             * before staging produces no outputs, so they stay valid. */
            CHECK(unreleased &&
                      output_matches(copy, &unreleased[0], unreleased_rows, unreleased_value),
                  "a rejected run leaves the earlier unreleased outputs valid and intact");
        }
        if (iteration == 5 && device) {
            /* This full-batch run needs no padding copy. While replay is live
             * its inputs are staged into program-owned storage, so the copy
             * fails; otherwise the changed caller pointer is rebound, so the
             * binding fails. Exactly one of the two may happen. */
            fail_copy = 1;
            fail_binding = 1;
        }
        ProviderStatus status =
            provider_run(ctx, program, inputs, identity ? 1 : 2, &outputs, &count);
        if (iteration == 5 && device) {
            CHECK(status != NV_PROV_OK && fail_binding != fail_copy,
                  "changed-pointer binding or graph staging error propagates");
            if (graph_requested && !identity && capture_failure == 0)
                CHECK(!fail_copy, "live replay stages caller inputs into program storage");
            else if (!graph_requested || capture_failure != 0)
                CHECK(!fail_binding, "without live replay caller inputs are bound directly");
            fail_copy = 0;
            fail_binding = 0;
            status = provider_run(ctx, program, inputs, identity ? 1 : 2, &outputs, &count);
        }
        CHECK(status == NV_PROV_OK, "warm run accepts changed pointers and partial sizes");
        if (status != NV_PROV_OK) {
            fprintf(stderr, "provider run: %s\n", provider_error_string(ctx));
            break;
        }
        CHECK(count == 1 && outputs && outputs[0].shape && outputs[0].shape[0] == 4,
              "fixed program output includes padded capacity");
        if (count == 1 && outputs && outputs[0].ptr) {
            float result[4 * 3 * 8 * 8] = {0};
            int copied = outputs[0].device && copy(result, outputs[0].ptr, sizeof result, 2) == 0;
            CHECK(copied, "synchronous outputs are ready for readback");
            if (copied) {
                for (size_t j = 0; j < sizeof result / sizeof(float); j++) {
                    float want = j < (size_t)shape[0] * 3 * 8 * 8
                                     ? (float)(identity ? iteration + 1 : 2 * iteration + 3)
                                     : 0.f;
                    if (!isfinite(result[j]) || fabsf(result[j] - want) > 1e-5f) {
                        CHECK(0, "changed input and zeroed tail match numerical Add reference");
                        break;
                    }
                }
            }
        }
        /* The frozen contract invalidates outputs at the next run. Alternate
         * explicit release with next-run invalidation; never read expired views. */
        if (iteration % 2 == 0) {
            CHECK(provider_outputs_release(ctx, outputs) == NV_PROV_OK, "release output views");
            unreleased = NULL;
        }
        else {
            unreleased = outputs;
            unreleased_rows = shape[0];
            unreleased_value = (float)(identity ? iteration + 1 : 2 * iteration + 3);
        }
        if (iteration == 1) {
            warm_alloc = alloc_calls;
            warm_free = free_calls;
            warm_queries = parameter_queries;
        }
    }
    CHECK(alloc_calls == warm_alloc, "warm fixed-shape runs allocate no application HIP storage");
    CHECK(free_calls == warm_free, "warm run/release does not free retained HIP storage");
    CHECK(parameter_queries == warm_queries, "warm runs reuse compiled parameter metadata");
    if (reload) {
        CHECK(cache_loads > start_loads, "a later context loads its programs from the cache");
        CHECK(compile_calls == start_compiles, "a cache reload compiles nothing");
    }
    else {
        CHECK(compile_calls > start_compiles, "an empty cache compiles the program");
        CHECK(cache_loads == start_loads, "an empty cache has nothing to load");
    }
destroy:
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "context destruction succeeds");
    for (size_t i = 0; i < 128; i++)
        CHECK(!live[i], "context destruction releases all provider-managed GPU capacity");
    for (size_t i = 0; i < 128; i++)
        CHECK(!live_graphs[i] && !live_execs[i] && !live_events[i] && !live_streams[i],
              "context destruction releases all graph resources");
cleanup:
    if (abandoned_stream) {
        (void)real_stream_destroy(abandoned_stream);
        abandoned_stream = NULL;
    }
    for (int set = 0; set < 2; set++)
        for (int i = 0; i < 2; i++)
            if (gpu[set][i])
                release(gpu[set][i]);
}

static void failure_recovery(const char *model, const char *cache)
{
    ProviderConfig cfg = {0};
    cfg.model_path = model;
    cfg.cache_dir = cache;
    cfg.batch_mode = 1;
    cfg.batch_fixed = 4;
    ProviderCtx *ctx = NULL;
    ProviderProgram *program = NULL;
    int64_t shape[4] = {1, 3, 8, 8};
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK && ctx,
          "create failure-recovery context");
    if (!ctx)
        return;
    CHECK(provider_program_get(ctx, shape, 4, 1, &program) == NV_PROV_OK && program,
          "load failure-recovery program");
    if (program) {
        float values[192] = {0};
        ProviderTensor inputs[2] = {
            {.name = "A", .ptr = values, .shape = shape, .shape_len = 4},
            {.name = "B", .ptr = values, .shape = shape, .shape_len = 4},
        };
        ProviderTensor *outputs = NULL;
        int32_t count = 0;
        fail_allocation = 1;
        CHECK(provider_run(ctx, program, inputs, 2, &outputs, &count) != NV_PROV_OK,
              "injected capacity allocation failure is reported");
        CHECK(!fail_allocation, "allocation failure was exercised");
        CHECK(provider_run(ctx, program, inputs, 2, &outputs, &count) == NV_PROV_OK,
              "a failed capacity allocation permits clean retry");
        CHECK(provider_outputs_release(ctx, outputs) == NV_PROV_OK,
              "release retried inference outputs");
        int before = sync_calls;
        CHECK(provider_run(ctx, program, inputs, 2, &outputs, &count) == NV_PROV_OK,
              "reference run completes");
        int reference = sync_calls - before;
        fail_sync = 1;
        CHECK(provider_run(ctx, program, inputs, 2, &outputs, &count) != NV_PROV_OK,
              "injected completion failure is reported");
        CHECK(!fail_sync, "completion failure was exercised");
        before = sync_calls;
        CHECK(provider_run(ctx, program, inputs, 2, &outputs, &count) == NV_PROV_OK,
              "a failed completion permits clean retry");
        if (!getenv("MAINSTREAM_MIGRAPHX_GRAPH"))
            CHECK(sync_calls - before == reference,
                  "default retry after a failed run executes directly, with no extra drain");
        CHECK(provider_outputs_release(ctx, outputs) == NV_PROV_OK,
              "release outputs after completion-failure retry");
    }
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy partially initialized capacity");
    for (size_t i = 0; i < 128; i++)
        CHECK(!live[i], "failure cleanup leaves no provider-owned device allocations");
}

/* The cache is a flat directory: the two models plus compiled programs. */
static void remove_fixture(const char *directory)
{
    DIR *entries = opendir(directory);
    if (entries) {
        struct dirent *entry;
        while ((entry = readdir(entries))) {
            char path[512];
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            snprintf(path, sizeof path, "%s/%s", directory, entry->d_name);
            (void)unlink(path);
        }
        closedir(entries);
    }
    if (rmdir(directory) != 0)
        fprintf(stderr, "note: fixture directory %s was not removed\n", directory);
}

/* Full-batch device inputs need no padding, so every provider HIP allocation
 * and device-to-device copy counted here is overhead of the execution mode.
 * cost = {allocations, frees, device copies over all runs, device copies over
 * the last four runs, provider allocations still held after the last run}. */
static void full_batch_cost(const char *model, const char *cache, void *hip, int admit_once,
                            int cost[5])
{
    int (*alloc)(void **, size_t) = __real_dlsym(hip, "hipMalloc");
    int (*release)(void *) = __real_dlsym(hip, "hipFree");
    int (*copy)(void *, const void *, size_t, int) = __real_dlsym(hip, "hipMemcpy");
    float input[4 * 3 * 8 * 8];
    void *gpu[2] = {NULL, NULL};
    for (size_t j = 0; j < sizeof input / sizeof(float); j++)
        input[j] = 2.f;
    for (int i = 0; i < 2; i++)
        CHECK(alloc(&gpu[i], sizeof input) == 0 && gpu[i] &&
                  copy(gpu[i], input, sizeof input, 1) == 0,
              "prepare caller-owned full-batch input");
    ProviderConfig cfg = {0};
    cfg.model_path = model;
    cfg.cache_dir = cache;
    cfg.precision = NV_PROV_FP32;
    cfg.batch_mode = 1;
    cfg.batch_fixed = 4;
    ProviderCtx *ctx = NULL;
    ProviderProgram *program = NULL;
    int64_t shape[4] = {1, 3, 8, 8};
    int allocs = alloc_calls, frees = free_calls, copies = device_copies, steady = device_copies,
        captures = graph_begin_calls, launches = graph_launch_calls;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK && ctx,
          "create cost-comparison context");
    if (ctx)
        CHECK(provider_program_get(ctx, shape, 4, 1, &program) == NV_PROV_OK && program,
              "load cost-comparison program");
    shape[0] = 4;
    ProviderTensor inputs[2] = {
        {.name = "A", .ptr = gpu[0], .shape = shape, .shape_len = 4, .device = 1},
        {.name = "B", .ptr = gpu[1], .shape = shape, .shape_len = 4, .device = 1},
    };
    for (int run = 0; program && run < 6; run++) {
        if (admit_once && run == 0)
            CHECK(mgx_graph_capture_scope(ctx, 1) == NV_PROV_OK, "admit one startup run");
        if (admit_once && run == 1)
            CHECK(mgx_graph_capture_scope(ctx, 0) == NV_PROV_OK, "seal before any capture");
        if (run == 2)
            steady = device_copies;
        ProviderTensor *outputs = NULL;
        int32_t count = 0;
        CHECK(provider_run(ctx, program, inputs, 2, &outputs, &count) == NV_PROV_OK && count == 1 &&
                  outputs,
              "full-batch device run completes");
        if (outputs && count == 1) {
            float values[4 * 3 * 8 * 8] = {0};
            CHECK(copy(values, outputs[0].ptr, sizeof values, 2) == 0 &&
                      fabsf(values[0] - 4.f) < 1e-5f &&
                      fabsf(values[4 * 3 * 8 * 8 - 1] - 4.f) < 1e-5f,
                  "full-batch device run matches numerical Add reference");
        }
        CHECK(provider_outputs_release(ctx, outputs) == NV_PROV_OK, "release full-batch outputs");
    }
    cost[3] = device_copies - steady;
    cost[4] = 0;
    for (size_t i = 0; i < 128; i++)
        cost[4] += live[i] != NULL;
    if (ctx)
        CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy cost-comparison context");
    cost[0] = alloc_calls - allocs;
    cost[1] = free_calls - frees;
    cost[2] = device_copies - copies;
    CHECK(graph_begin_calls == captures && graph_launch_calls == launches,
          "runs without an admitted third warm run neither capture nor replay");
    for (size_t i = 0; i < 128; i++)
        CHECK(!live[i], "cost-comparison context releases all provider-managed GPU capacity");
    for (int i = 0; i < 2; i++)
        if (gpu[i])
            release(gpu[i]);
}

/* The graph switch alone must cost nothing: until capture is admitted, and
 * again once startup is sealed without a captured graph, replay can never
 * happen, so execution must be the ordinary one with no staging. */
static void unadmitted_graph_cost(const char *model, const char *cache, void *hip)
{
    const char *control = getenv("MAINSTREAM_MIGRAPHX_GRAPH");
    char saved[16] = "";
    if (control)
        snprintf(saved, sizeof saved, "%s", control);
    int ordinary[5] = {0}, unadmitted[5] = {0}, sealed[5] = {0};
    unsetenv("MAINSTREAM_MIGRAPHX_GRAPH");
    full_batch_cost(model, cache, hip, 0, ordinary);
    if (control)
        setenv("MAINSTREAM_MIGRAPHX_GRAPH", saved, 1);
    full_batch_cost(model, cache, hip, 0, unadmitted);
    full_batch_cost(model, cache, hip, 1, sealed);
    CHECK(unadmitted[0] == ordinary[0] && unadmitted[1] == ordinary[1] &&
              unadmitted[4] == ordinary[4],
          "never-admitted graph mode allocates no staging storage");
    CHECK(unadmitted[2] == ordinary[2], "never-admitted graph mode performs no staging copy");
    CHECK(sealed[3] == ordinary[3],
          "sealing before any capture ends staging copies for later runs");
    CHECK(sealed[4] == ordinary[4], "sealing before any capture retains no staging storage");
}

int main(void)
{
    void *hip = dlopen("libamdhip64.so", RTLD_NOW | RTLD_LOCAL);
    void *mgx = dlopen("libmigraphx_c.so", RTLD_NOW | RTLD_LOCAL);
    if (!hip || !mgx) {
        puts("SKIP native HIP/MIGraphX required for provider allocation contract");
        return 0;
    }
    /* The HIP runtime also loads where no GPU is visible (a ROCm container
     * without /dev/kfd); device allocations cannot be measured there. */
    int (*device_count)(int *) = __real_dlsym(hip, "hipGetDeviceCount");
    int devices = 0;
    if (!device_count || device_count(&devices) != 0 || devices < 1) {
        puts("SKIP a HIP device is required for provider allocation contract");
        return 0;
    }
    char directory[] = "/tmp/mainstream-provider-buffers-XXXXXX";
    CHECK(mkdtemp(directory), "create isolated cache fixture");
    char model[256];
    snprintf(model, sizeof model, "%s/tiny_add.onnx", directory);
    FILE *file = fopen(model, "wb");
    CHECK(file, "write public tiny Add fixture");
    if (!file)
        return 1;
    CHECK(fwrite(k_tiny_add_golden, 1, sizeof k_tiny_add_golden, file) == sizeof k_tiny_add_golden,
          "write complete ONNX graph");
    fclose(file);
    run_cycles(model, directory, hip, 1, 0, 0);
    run_cycles(model, directory, hip, 1, 1, 0);
    run_cycles(model, directory, hip, 0, 1, 0);
    failure_recovery(model, directory);
    unadmitted_graph_cost(model, directory, hip);
    if (graph_begin_calls > 0) {
        for (capture_failure = 1; capture_failure <= 10; capture_failure++)
            run_cycles(model, directory, hip, 1, 1, 0);
        capture_failure = 0;
    }
    snprintf(model, sizeof model, "%s/tiny_identity.onnx", directory);
    file = fopen(model, "wb");
    CHECK(file, "write independent Identity alias fixture");
    if (file) {
        CHECK(fwrite(k_tiny_identity, 1, sizeof k_tiny_identity, file) == sizeof k_tiny_identity,
              "write complete Identity model");
        fclose(file);
        run_cycles(model, directory, hip, 1, 0, 1);
        run_cycles(model, directory, hip, 0, 1, 1);
    }
    printf("provider buffers: allocation calls=%d frees=%d parameter queries=%d cache loads=%d "
           "compiles=%d failures=%d\n",
           alloc_calls, free_calls, parameter_queries, cache_loads, compile_calls, failures);
    printf("graph capture attempts=%d graph launches=%d\n", graph_begin_calls, graph_launch_calls);
    /* Keep the models and compiled programs only when a failure needs them. */
    if (failures)
        printf("fixtures retained in %s\n", directory);
    else
        remove_fixture(directory);
    dlclose(mgx);
    dlclose(hip);
    return failures ? 1 : 0;
}
