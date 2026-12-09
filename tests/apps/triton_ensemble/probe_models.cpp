/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Compile and run the three open ensemble graphs on the provider. Not acceptance. */
#include "provider.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

static int d2h(void *host, const void *dev, size_t bytes)
{
    static int (*hip_memcpy)(void *, const void *, size_t, int) = nullptr;
    if (!hip_memcpy) {
        void *handle = dlopen("libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        if (!handle)
            handle = dlopen("/opt/rocm/lib/libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        if (!handle)
            return -1;
        hip_memcpy = reinterpret_cast<int (*)(void *, const void *, size_t, int)>(
            dlsym(handle, "hipMemcpy"));
    }
    if (!hip_memcpy)
        return -1;
    return hip_memcpy(host, dev, bytes, 2);
}

static int probe(const char *path, int height, int width)
{
    ProviderConfig config;
    memset(&config, 0, sizeof config);
    config.model_path = path;
    config.precision = NV_PROV_FP32;
    config.batch_mode = 0;
    config.gpu_id = 0;
    config.cache_dir = getenv("MAINSTREAM_MXR_CACHE");
    ProviderCtx *ctx = nullptr;
    if (provider_create(&config, NV_PROV_MIGRAPHX, &ctx) != NV_PROV_OK || !ctx) {
        fprintf(stderr, "TRITON_ENSEMBLE_PROBE open fail %s\n", path);
        return 1;
    }
    int64_t shape[4] = {1, 3, height, width};
    ProviderProgram *prog = nullptr;
    if (provider_program_get(ctx, shape, 4, 1, &prog) != NV_PROV_OK) {
        fprintf(stderr, "TRITON_ENSEMBLE_PROBE compile fail %s (%s)\n", path, provider_error_string(ctx));
        return 1;
    }
    std::vector<float> input(static_cast<size_t>(3 * height * width), 1.f);
    ProviderTensor in;
    memset(&in, 0, sizeof in);
    in.name = "input_1:0";
    in.ptr = input.data();
    in.shape = shape;
    in.shape_len = 4;
    ProviderTensor *raw = nullptr;
    int32_t n_out = 0;
    if (provider_run(ctx, prog, &in, 1, &raw, &n_out) != NV_PROV_OK || !raw) {
        fprintf(stderr, "TRITON_ENSEMBLE_PROBE run fail %s (%s)\n", path, provider_error_string(ctx));
        return 1;
    }
    printf("TRITON_ENSEMBLE_PROBE ok %s target=%s outputs=%d\n", path,
           provider_compile_target() ? provider_compile_target() : "?", n_out);
    for (int32_t i = 0; i < n_out; i++) {
        int64_t count = 1;
        for (int s = 0; s < raw[i].shape_len; s++)
            count *= raw[i].shape[s] > 0 ? raw[i].shape[s] : 1;
        std::vector<float> host(static_cast<size_t>(count));
        if (raw[i].device) {
            if (d2h(host.data(), raw[i].ptr, static_cast<size_t>(count) * sizeof(float)) != 0)
                return 1;
        }
        else if (raw[i].ptr) {
            memcpy(host.data(), raw[i].ptr, static_cast<size_t>(count) * sizeof(float));
        }
        printf("TRITON_ENSEMBLE_PROBE tensor=%s count=%lld", raw[i].name ? raw[i].name : "?",
               static_cast<long long>(count));
        int show = count < 8 ? static_cast<int>(count) : 8;
        for (int v = 0; v < show; v++)
            printf(" %.6f", host[static_cast<size_t>(v)]);
        printf("\n");
    }
    provider_outputs_release(ctx, raw);
    provider_destroy(ctx);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: triton_ensemble_probe <primary> <make> <type>\n");
        return 2;
    }
    if (probe(argv[1], 32, 32) || probe(argv[2], 224, 224) || probe(argv[3], 224, 224))
        return 1;
    return 0;
}
