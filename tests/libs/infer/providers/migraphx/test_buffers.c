/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include "provider.h"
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
static void *live[128];

#define CHECK(c, msg)                                                                              \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, msg);                                       \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

void *__real_dlsym(void *handle, const char *name);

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
    void *symbol = __real_dlsym(handle, name);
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
    CHECK(provider_program_get(ctx, shape, 4, 1, &program) == NV_PROV_OK && program,
          reload ? "load fixed-capacity program from cache" : "compile fixed-capacity program");
    if (!program)
        goto destroy;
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
        if (iteration == 5 && device)
            fail_binding = 1;
        ProviderStatus status =
            provider_run(ctx, program, inputs, identity ? 1 : 2, &outputs, &count);
        if (iteration == 5 && device) {
            CHECK(status != NV_PROV_OK && !fail_binding,
                  "changed-pointer binding error propagates");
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
                    if (fabsf(result[j] - want) > 1e-5f) {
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
cleanup:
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

int main(void)
{
    void *hip = dlopen("libamdhip64.so", RTLD_NOW | RTLD_LOCAL);
    void *mgx = dlopen("libmigraphx_c.so", RTLD_NOW | RTLD_LOCAL);
    if (!hip || !mgx) {
        puts("SKIP native HIP/MIGraphX required for provider allocation contract");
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
    /* Keep the models and compiled programs only when a failure needs them. */
    if (failures)
        printf("fixtures retained in %s\n", directory);
    else
        remove_fixture(directory);
    dlclose(mgx);
    dlclose(hip);
    return failures ? 1 : 0;
}
