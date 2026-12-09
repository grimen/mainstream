/* SPDX-License-Identifier: Apache-2.0 */
/* Separate correctness preflight; its copies are never inference timing. */
#include "provider.h"
#include <hip/hip_runtime_api.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern ProviderStatus mgx_graph_capture_scope(ProviderCtx *, int) __attribute__((weak));
#define BATCH 16
#define INPUT_ELEMENTS ((size_t)3 * 640 * 640)
#define OUTPUT_LIMIT ((size_t)512 * 1024 * 1024)

static size_t output_elements(const ProviderTensor *out, int count, int batch)
{
    if (!out || count != 1 || !out->ptr || !out->device || out->data_type != NV_PROV_FLOAT ||
        !out->shape || out->shape_len < 2 || out->shape_len > 8 || out->shape[0] != batch)
        return 0;
    size_t elements = 1;
    for (int i = out->shape_len - 1; i >= 0; i--) {
        if (out->shape[i] <= 0 || (uint64_t)out->shape[i] > SIZE_MAX / elements ||
            (out->strides && out->strides[i] != (int64_t)elements))
            return 0;
        elements *= (size_t)out->shape[i];
    }
    return elements <= OUTPUT_LIMIT / sizeof(float) ? elements : 0;
}

static int setup(const ProviderConfig *cfg, int batch, void *input, int graph, ProviderCtx **ctx,
                 ProviderProgram **program)
{
    int64_t shape[4] = {batch, 3, 640, 640};
    if (provider_create(cfg, NV_PROV_MIGRAPHX, ctx) != NV_PROV_OK ||
        provider_program_get(*ctx, shape, 4, batch, program) != NV_PROV_OK)
        return 1;
    if (graph && (!mgx_graph_capture_scope || mgx_graph_capture_scope(*ctx, 1) != NV_PROV_OK))
        return 1;
    int failed = 0;
    ProviderTensor tensor = {
        .name = "images", .ptr = input, .shape = shape, .shape_len = 4, .device = 1};
    for (int i = 0; i < 10 && !failed; i++) {
        ProviderTensor *out = NULL;
        int32_t count = 0;
        if (provider_run(*ctx, *program, &tensor, 1, &out, &count) != NV_PROV_OK)
            failed = 1;
        else if (!output_elements(out, count, batch))
            failed = 1;
        if (out && provider_outputs_release(*ctx, out) != NV_PROV_OK)
            failed = 1;
    }
    if (graph && mgx_graph_capture_scope(*ctx, 0) != NV_PROV_OK)
        failed = 1;
    return failed;
}

static int same_tail(const ProviderTensor *out, int rank, const int64_t shape[8])
{
    if (out->shape_len != rank)
        return 0;
    for (int i = 1; i < rank; i++)
        if (out->shape[i] != shape[i])
            return 0;
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s MODEL.onnx CACHE_DIR\n", argv[0]);
        return 2;
    }
    const char *control = getenv("MAINSTREAM_MIGRAPHX_GRAPH");
    int graph = control && !strcmp(control, "1");
    ProviderConfig cfg = {.model_path = argv[1],
                          .cache_dir = argv[2],
                          .precision = NV_PROV_FP16,
                          .batch_mode = 0,
                          .gpu_id = 0};
    ProviderCtx *ctx = NULL;
    ProviderProgram *program = NULL;
    float *host = NULL, *reference = NULL, *batched = NULL;
    void *device = NULL;
    int rc = 1, rank = 0;
    int64_t reference_shape[8] = {0};
    size_t per_sample = 0;
    uint64_t compared = 0, mismatches = 0, nonfinite = 0;
    double max_error = 0, max_ratio = 0;
    const double absolute_tolerance = 0.02, relative_tolerance = 0.02;
    size_t input_bytes = BATCH * INPUT_ELEMENTS * sizeof(float);
    host = malloc(input_bytes);
    if (!host)
        goto cleanup;
    for (int sample = 0; sample < BATCH; sample++)
        for (size_t i = 0; i < INPUT_ELEMENTS; i++)
            host[(size_t)sample * INPUT_ELEMENTS + i] =
                (float)(sample + 1) / 17.0f + (float)(i % 17) / 20000.0f;
    if (hipMalloc(&device, input_bytes) != hipSuccess ||
        hipMemcpy(device, host, input_bytes, hipMemcpyHostToDevice) != hipSuccess)
        goto cleanup;
    free(host);
    host = NULL;
    if (setup(&cfg, 1, device, graph, &ctx, &program))
        goto cleanup;
    int64_t shape[4] = {1, 3, 640, 640};
    ProviderTensor tensor = {.name = "images", .shape = shape, .shape_len = 4, .device = 1};
    for (int sample = 0; sample < BATCH; sample++) {
        tensor.ptr = (float *)device + (size_t)sample * INPUT_ELEMENTS;
        ProviderTensor *out = NULL;
        int32_t count = 0;
        if (provider_run(ctx, program, &tensor, 1, &out, &count) != NV_PROV_OK)
            goto cleanup;
        size_t elements = output_elements(out, count, 1);
        int failed = !elements;
        if (!failed && !reference) {
            per_sample = elements;
            if (per_sample > OUTPUT_LIMIT / (BATCH * sizeof(float)))
                failed = 1;
            else {
                reference = malloc(BATCH * per_sample * sizeof(float));
                rank = out->shape_len;
                memcpy(reference_shape, out->shape, (size_t)rank * sizeof *reference_shape);
                if (!reference)
                    failed = 1;
            }
        }
        if (!failed && (elements != per_sample || !same_tail(out, rank, reference_shape) ||
                        hipMemcpy(reference + (size_t)sample * per_sample, out->ptr,
                                  per_sample * sizeof(float), hipMemcpyDeviceToHost) != hipSuccess))
            failed = 1;
        if (out && provider_outputs_release(ctx, out) != NV_PROV_OK)
            failed = 1;
        if (failed)
            goto cleanup;
    }
    if (provider_destroy(ctx) != NV_PROV_OK) {
        ctx = NULL;
        goto cleanup;
    }
    ctx = NULL;
    if (setup(&cfg, BATCH, device, graph, &ctx, &program))
        goto cleanup;
    shape[0] = BATCH;
    tensor.ptr = device;
    ProviderTensor *out = NULL;
    int32_t count = 0;
    if (provider_run(ctx, program, &tensor, 1, &out, &count) != NV_PROV_OK)
        goto cleanup;
    size_t elements = output_elements(out, count, BATCH);
    int failed = elements != BATCH * per_sample || !elements;
    if (!failed &&
        (!same_tail(out, rank, reference_shape) || !(batched = malloc(elements * sizeof(float))) ||
         hipMemcpy(batched, out->ptr, elements * sizeof(float), hipMemcpyDeviceToHost) !=
             hipSuccess))
        failed = 1;
    if (out && provider_outputs_release(ctx, out) != NV_PROV_OK)
        failed = 1;
    if (failed)
        goto cleanup;
    for (size_t i = 0; i < elements; i++) {
        compared++;
        if (!isfinite(reference[i]) || !isfinite(batched[i])) {
            nonfinite++;
            continue;
        }
        double error = fabs((double)batched[i] - reference[i]);
        double tolerance = absolute_tolerance + relative_tolerance * fabs(reference[i]);
        if (error > max_error)
            max_error = error;
        if (error / tolerance > max_ratio)
            max_ratio = error / tolerance;
        if (error > tolerance)
            mismatches++;
    }
    rc = mismatches || nonfinite ? 1 : 0;
cleanup:
    if (ctx && provider_destroy(ctx) != NV_PROV_OK)
        rc = 1;
    if (device && hipFree(device) != hipSuccess)
        rc = 1;
    free(host);
    free(reference);
    free(batched);
    if (!rc) {
        printf("B16_NUMERICAL_RESULT "
               "{\"status\":\"complete\",\"reference_batch\":1,\"batch\":16,\"samples\":16,"
               "\"compared_values\":%" PRIu64 ",\"mismatched_values\":%" PRIu64
               ",\"nonfinite_values\":%" PRIu64 ","
               "\"absolute_tolerance\":%.6f,\"relative_tolerance\":%.6f,\"max_absolute_error\":%."
               "9f,\"max_tolerance_ratio\":%.9f,"
               "\"graph_requested\":%s,\"output_shape\":[",
               compared, mismatches, nonfinite, absolute_tolerance, relative_tolerance, max_error,
               max_ratio, graph ? "true" : "false");
        for (int axis = 0; axis < rank; axis++)
            printf("%s%" PRId64, axis ? "," : "", axis ? reference_shape[axis] : (int64_t)BATCH);
        puts("]}");
    }
    else
        fprintf(stderr,
                "B16 numerical preflight failed: compared=%" PRIu64 " mismatches=%" PRIu64
                " nonfinite=%" PRIu64 " max_ratio=%.9f\n",
                compared, mismatches, nonfinite, max_ratio);
    return rc;
}
