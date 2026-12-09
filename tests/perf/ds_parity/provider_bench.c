/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include "provider.h"

#include <hip/hip_runtime_api.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Private startup integration is optional for historical ordinary baselines.
 * Graph mode requires the helper; it must never capture in measured calls. */
extern ProviderStatus mgx_graph_capture_scope(ProviderCtx *, int) __attribute__((weak));

static double now_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int device_outputs(const ProviderTensor *outputs, int32_t count, int batch)
{
    if (!outputs || count <= 0)
        return 0;
    for (int32_t i = 0; i < count; i++) {
        if (!outputs[i].ptr || !outputs[i].device || !outputs[i].shape ||
            outputs[i].shape_len <= 0 || outputs[i].shape_len > 8)
            return 0;
        if (outputs[i].shape[0] != batch)
            return 0;
        for (int32_t axis = 0; axis < outputs[i].shape_len; axis++)
            if (outputs[i].shape[axis] <= 0)
                return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 5 && argc != 6 && argc != 7) {
        fprintf(stderr,
                "usage: %s MODEL.onnx CACHE_DIR BATCH ITERATIONS [SECONDS [FIXED_CAPACITY]]\n",
                argv[0]);
        return 2;
    }
    int batch = atoi(argv[3]);
    int iterations = atoi(argv[4]);
    char *end = NULL;
    double duration = argc >= 6 ? strtod(argv[5], &end) : 0;
    if (argc >= 6 && (!end || *end || !isfinite(duration) || duration <= 0 || duration > 3600)) {
        fprintf(stderr, "seconds must be finite and in (0,3600]\n");
        return 2;
    }
    if (batch <= 0 || batch > 16 || iterations <= 10) {
        fprintf(stderr, "batch must be 1..16 and iterations >10\n");
        return 2;
    }
    int capacity = batch;
    if (argc == 7) {
        char *capacity_end = NULL;
        long requested = strtol(argv[6], &capacity_end, 10);
        if (capacity_end == argv[6] || *capacity_end || requested < batch || requested > 16) {
            fprintf(stderr, "fixed capacity must be an integer in [batch,16]\n");
            return 2;
        }
        capacity = (int)requested;
    }
    ProviderConfig cfg = {0};
    cfg.model_path = argv[1];
    cfg.cache_dir = argv[2];
    cfg.precision = NV_PROV_FP16;
    cfg.batch_mode = argc == 7 ? 1 : 0;
    cfg.batch_fixed = capacity;
    cfg.gpu_id = 0;
    ProviderCtx *ctx = NULL;
    if (provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) != NV_PROV_OK) {
        fprintf(stderr, "provider_create failed: %s\n", provider_error_string(ctx));
        return 1;
    }
    int64_t shape[4] = {batch, 3, 640, 640};
    int64_t compile_shape[4] = {capacity, 3, 640, 640};
    ProviderProgram *prog = NULL;
    if (provider_program_get(ctx, compile_shape, 4, capacity, &prog) != NV_PROV_OK) {
        fprintf(stderr, "provider_program_get failed: %s\n", provider_error_string(ctx));
        provider_destroy(ctx);
        return 1;
    }
    size_t bytes = (size_t)batch * 3 * 640 * 640 * sizeof(float);
    void *input = NULL;
    if (hipMalloc(&input, bytes) != hipSuccess || hipMemset(input, 0, bytes) != hipSuccess) {
        fprintf(stderr, "HIP input allocation failed\n");
        if (input)
            (void)hipFree(input);
        provider_destroy(ctx);
        return 1;
    }
    ProviderTensor tensor = {
        .name = "images",
        .ptr = input,
        .shape = shape,
        .shape_len = 4,
        .strides = NULL,
        .device = 1,
    };
    int rc = 0;
    const char *control = getenv("MAINSTREAM_MIGRAPHX_GRAPH");
    int graph = control && strcmp(control, "1") == 0;
    if (graph && (!mgx_graph_capture_scope || mgx_graph_capture_scope(ctx, 1) != NV_PROV_OK)) {
        fprintf(stderr, "graph startup admission is unavailable\n");
        provider_destroy(ctx);
        hipFree(input);
        return 1;
    }
    for (int i = 0; i < 10; i++) {
        ProviderTensor *outputs = NULL;
        int32_t n_outputs = 0;
        if (provider_run(ctx, prog, &tensor, 1, &outputs, &n_outputs) != NV_PROV_OK) {
            fprintf(stderr, "provider_run warmup failed: %s\n", provider_error_string(ctx));
            if (graph)
                (void)mgx_graph_capture_scope(ctx, 0);
            provider_destroy(ctx);
            hipFree(input);
            return 1;
        }
        int valid = device_outputs(outputs, n_outputs, capacity);
        ProviderStatus released = provider_outputs_release(ctx, outputs);
        if (!valid || released != NV_PROV_OK) {
            fprintf(stderr, "invalid device output or release failure during warmup\n");
            if (graph)
                (void)mgx_graph_capture_scope(ctx, 0);
            provider_destroy(ctx);
            hipFree(input);
            return 1;
        }
    }
    if (graph && mgx_graph_capture_scope(ctx, 0) != NV_PROV_OK) {
        fprintf(stderr, "graph startup admission could not be sealed\n");
        provider_destroy(ctx);
        hipFree(input);
        return 1;
    }
    double started = now_seconds();
    uint64_t completed = 0;
    while (duration > 0 ? now_seconds() - started < duration
                        : completed < (uint64_t)(iterations - 10)) {
        ProviderTensor *outputs = NULL;
        int32_t n_outputs = 0;
        if (provider_run(ctx, prog, &tensor, 1, &outputs, &n_outputs) != NV_PROV_OK) {
            fprintf(stderr, "provider_run failed: %s\n", provider_error_string(ctx));
            rc = 1;
            break;
        }
        int valid = device_outputs(outputs, n_outputs, capacity);
        if (provider_outputs_release(ctx, outputs) != NV_PROV_OK || !valid) {
            fprintf(stderr, "provider output release failed\n");
            rc = 1;
            break;
        }
        completed++;
    }
    double elapsed = now_seconds() - started;
    if (!rc && elapsed > 0) {
        double rate = (double)completed * batch / elapsed;
        printf("%s: %.3f inferences/sec\n",
               argc == 7 ? "Partial-policy useful rate" : "Provider Rate", rate);
        printf("%s {\"status\":\"complete\",\"batch\":%d,\"compiled_batch\":%d,"
               "\"batch_policy\":\"%s\",\"warmup_calls\":10,"
               "\"completed_calls\":%" PRIu64 ",\"measured_seconds\":%.9f,\"infer_fps\":%.6f,"
               "\"graph_requested\":%s,\"input_device\":true,\"output_device\":true,"
               "\"output_batch_verified\":true}\n",
               argc == 7 ? "PARTIAL_POLICY_RESULT" : "PROVIDER_RESULT", batch, capacity,
               argc == 7 ? "fixed_capacity" : "actual_batch", completed, elapsed, rate,
               graph ? "true" : "false");
    }
    if (provider_destroy(ctx) != NV_PROV_OK)
        rc = 1;
    if (hipFree(input) != hipSuccess)
        rc = 1;
    return rc;
}
