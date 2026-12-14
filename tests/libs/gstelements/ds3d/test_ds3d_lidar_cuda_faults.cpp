// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Fault-injection tests for libnvds_lidarfileread's HIP-backed CUDA runtime shim.
#define __HIP_PLATFORM_AMD__ 1
#include <dlfcn.h>
#include <hip/hip_runtime_api.h>

#include <cstdio>
#include <cstring>

#include "cuda_runtime_api.h"

namespace {

int g_fail = 0;
int g_fopen_mode = 0;  // 0 = real, 1 = NULL for /sys/bus/pci, 2 = bad content
int g_fail_get_props = 0;
int g_fail_malloc = 0;
int g_fail_free = 0;
int g_fail_memcpy = 0;
int g_fail_stream_create = 0;
int g_fail_stream_destroy = 0;
int g_fail_stream_sync = 0;
int g_fake_set_device = 0;
int g_fake_hip_ok = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

}  // namespace

extern "C" {

FILE *fopen(const char *path, const char *mode)
{
    static auto real_fopen =
        reinterpret_cast<FILE *(*)(const char *, const char *)>(dlsym(RTLD_NEXT, "fopen"));
    if (path && std::strstr(path, "/sys/bus/pci/devices/")) {
        if (g_fopen_mode == 1)
            return nullptr;
        if (g_fopen_mode == 2) {
            static char bad[] = "not_hex\n";
            return fmemopen(bad, sizeof(bad) - 1, "r");
        }
    }
    return real_fopen(path, mode);
}

hipError_t hipSetDevice(int device)
{
    if (g_fake_set_device)
        return hipSuccess;
    static auto real_fn = reinterpret_cast<hipError_t (*)(int)>(dlsym(RTLD_NEXT, "hipSetDevice"));
    return real_fn(device);
}

hipError_t hipGetDeviceProperties(hipDeviceProp_t *prop, int device)
{
    if (g_fail_get_props)
        return hipErrorInvalidDevice;
    if (g_fake_set_device) {
        std::memset(prop, 0, sizeof(*prop));
        std::snprintf(prop->name, sizeof(prop->name), "mock-gpu");
        std::snprintf(prop->gcnArchName, sizeof(prop->gcnArchName), "gfx1100");
        return hipSuccess;
    }
    static auto real_fn = reinterpret_cast<hipError_t (*)(hipDeviceProp_t *, int)>(
        dlsym(RTLD_NEXT, "hipGetDeviceProperties"));
    return real_fn(prop, device);
}

hipError_t hipMalloc(void **ptr, size_t size)
{
    if (g_fail_malloc)
        return hipErrorMemoryAllocation;
    if (g_fake_hip_ok) {
        *ptr = reinterpret_cast<void *>(0x1000);
        return hipSuccess;
    }
    static auto real_fn =
        reinterpret_cast<hipError_t (*)(void **, size_t)>(dlsym(RTLD_NEXT, "hipMalloc"));
    return real_fn(ptr, size);
}

hipError_t hipFree(void *ptr)
{
    if (g_fail_free)
        return hipErrorInvalidValue;
    if (g_fake_hip_ok)
        return hipSuccess;
    static auto real_fn = reinterpret_cast<hipError_t (*)(void *)>(dlsym(RTLD_NEXT, "hipFree"));
    return real_fn(ptr);
}

hipError_t hipMemcpy(void *dst, const void *src, size_t size, hipMemcpyKind kind)
{
    if (g_fail_memcpy)
        return hipErrorInvalidValue;
    if (g_fake_hip_ok) {
        std::memcpy(dst, src, size);
        return hipSuccess;
    }
    static auto real_fn =
        reinterpret_cast<hipError_t (*)(void *, const void *, size_t, hipMemcpyKind)>(
            dlsym(RTLD_NEXT, "hipMemcpy"));
    return real_fn(dst, src, size, kind);
}

hipError_t hipStreamCreateWithPriority(hipStream_t *stream, unsigned int flags, int priority)
{
    if (g_fail_stream_create)
        return hipErrorUnknown;
    if (g_fake_hip_ok) {
        *stream = reinterpret_cast<hipStream_t>(0x2000);
        return hipSuccess;
    }
    static auto real_fn = reinterpret_cast<hipError_t (*)(hipStream_t *, unsigned int, int)>(
        dlsym(RTLD_NEXT, "hipStreamCreateWithPriority"));
    return real_fn(stream, flags, priority);
}

hipError_t hipStreamDestroy(hipStream_t stream)
{
    if (g_fail_stream_destroy)
        return hipErrorInvalidValue;
    if (g_fake_hip_ok)
        return hipSuccess;
    static auto real_fn =
        reinterpret_cast<hipError_t (*)(hipStream_t)>(dlsym(RTLD_NEXT, "hipStreamDestroy"));
    return real_fn(stream);
}

hipError_t hipStreamSynchronize(hipStream_t stream)
{
    if (g_fail_stream_sync)
        return hipErrorInvalidValue;
    if (g_fake_hip_ok)
        return hipSuccess;
    static auto real_fn =
        reinterpret_cast<hipError_t (*)(hipStream_t)>(dlsym(RTLD_NEXT, "hipStreamSynchronize"));
    return real_fn(stream);
}

}  // extern "C"

int main()
{
    // 1. note_device: hipGetDeviceProperties fails (line 37)
    g_fake_set_device = 1;
    g_fail_get_props = 1;
    CHECK(cudaSetDevice(10) == cudaSuccess, "setDevice props fail");
    g_fail_get_props = 0;

    // 2. pci_config_device: fopen returns NULL (line 22)
    g_fopen_mode = 1;
    CHECK(cudaSetDevice(11) == cudaSuccess, "setDevice fopen fail");

    // 3. pci_config_device: fscanf fails on non-hex content (line 24)
    g_fopen_mode = 2;
    CHECK(cudaSetDevice(12) == cudaSuccess, "setDevice fscanf fail");
    g_fopen_mode = 0;
    g_fake_set_device = 0;

    // 4. cudaMalloc failure (line 70)
    void *ptr = nullptr;
    g_fail_malloc = 1;
    CHECK(cudaMalloc(&ptr, 16) == cudaErrorMemoryAllocation, "cudaMalloc fail");
    g_fail_malloc = 0;

    // 5. cudaFree failure (line 79)
    g_fail_free = 1;
    CHECK(cudaFree(reinterpret_cast<void *>(0x1)) == cudaErrorUnknown, "cudaFree fail");
    g_fail_free = 0;

    // 6. cudaMemcpy failure (line 97)
    char a = 0, b = 1;
    g_fail_memcpy = 1;
    CHECK(cudaMemcpy(&a, &b, 1, cudaMemcpyHostToHost) == cudaErrorUnknown, "cudaMemcpy fail");
    g_fail_memcpy = 0;

    // 7. cudaStreamCreateWithPriority failure (line 107)
    cudaStream_t s = nullptr;
    g_fail_stream_create = 1;
    CHECK(cudaStreamCreateWithPriority(&s, 0, 0) == cudaErrorUnknown, "stream create fail");
    g_fail_stream_create = 0;

    // 8. cudaStreamDestroy(NULL) (line 116) & failure (line 118)
    CHECK(cudaStreamDestroy(nullptr) == cudaSuccess, "stream destroy null");
    g_fail_stream_destroy = 1;
    CHECK(cudaStreamDestroy(reinterpret_cast<cudaStream_t>(0x1)) == cudaErrorUnknown,
          "stream destroy fail");
    g_fail_stream_destroy = 0;

    // 9. cudaStreamSynchronize failure (line 125)
    g_fail_stream_sync = 1;
    CHECK(cudaStreamSynchronize(reinterpret_cast<cudaStream_t>(0x1)) == cudaErrorUnknown,
          "stream sync fail");
    g_fail_stream_sync = 0;

    // 10. Simulated success paths (keeps CPU coverage at 100% without GPU)
    g_fake_hip_ok = 1;
    CHECK(cudaMalloc(&ptr, 16) == cudaSuccess && ptr != nullptr, "sim cudaMalloc ok");
    CHECK(cudaMemcpy(&a, &b, 1, cudaMemcpyHostToHost) == cudaSuccess && a == b,
          "sim cudaMemcpy ok");
    CHECK(cudaStreamCreateWithPriority(&s, 0, 0) == cudaSuccess && s != nullptr,
          "sim stream create ok");
    CHECK(cudaStreamSynchronize(s) == cudaSuccess, "sim stream sync ok");
    CHECK(cudaStreamDestroy(s) == cudaSuccess, "sim stream destroy ok");
    CHECK(cudaFree(ptr) == cudaSuccess, "sim cudaFree ok");
    g_fake_hip_ok = 0;

    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("lidar cuda faults: all checks passed\n");
    return 0;
}
