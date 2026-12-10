// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// The CUDA runtime calls the stock lidar file loader makes, served by the
// HIP shim in libnvds_lidarfileread. Expected results follow the public CUDA
// Runtime API reference: error names, cudaErrorInvalidValue for a null
// output pointer, cudaFree(NULL) and zero-byte copies are no-ops, an invalid
// device ordinal is an error, and without a device allocations fail.
#include <cstdio>
#include <cstring>

#include "cuda_runtime_api.h"

namespace {
int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

void test_device_independent()
{
    CHECK(std::strcmp(cudaGetErrorName(cudaSuccess), "cudaSuccess") == 0, "name success");
    CHECK(std::strcmp(cudaGetErrorName(cudaErrorInvalidValue), "cudaErrorInvalidValue") == 0,
          "name invalid value");
    CHECK(std::strcmp(cudaGetErrorName(cudaErrorMemoryAllocation), "cudaErrorMemoryAllocation") ==
              0,
          "name memory allocation");
    CHECK(std::strcmp(cudaGetErrorName(cudaErrorUnknown), "cudaErrorUnknown") == 0, "name unknown");
    CHECK(cudaMalloc(nullptr, 16) == cudaErrorInvalidValue, "cudaMalloc null output pointer");
    CHECK(cudaFree(nullptr) == cudaSuccess, "cudaFree(NULL) is a no-op");
    char a = 1, b = 2;
    CHECK(cudaMemcpy(&a, &b, 0, cudaMemcpyHostToDevice) == cudaSuccess, "zero-byte copy");
    CHECK(a == 1, "zero-byte copy writes nothing");
    CHECK(cudaSetDevice(-1) != cudaSuccess, "negative device ordinal");
}

void test_with_device()
{
    float host[4] = {1.f, 2.f, 3.f, 4.f};
    float back[4] = {};
    float copy[4] = {};
    void *dev = nullptr;
    void *dev2 = nullptr;
    CHECK(cudaMalloc(&dev, sizeof host) == cudaSuccess && dev, "cudaMalloc");
    CHECK(cudaMalloc(&dev2, sizeof host) == cudaSuccess && dev2, "cudaMalloc 2");
    CHECK(cudaMemcpy(dev, host, sizeof host, cudaMemcpyHostToDevice) == cudaSuccess, "H2D");
    CHECK(cudaMemcpy(dev2, dev, sizeof host, cudaMemcpyDeviceToDevice) == cudaSuccess, "D2D");
    CHECK(cudaMemcpy(back, dev2, sizeof host, cudaMemcpyDeviceToHost) == cudaSuccess, "D2H");
    CHECK(std::memcmp(back, host, sizeof host) == 0, "device round trip");
    CHECK(cudaMemcpy(copy, host, sizeof host, cudaMemcpyHostToHost) == cudaSuccess, "H2H");
    CHECK(std::memcmp(copy, host, sizeof host) == 0, "host copy");
    cudaStream_t stream = nullptr;
    CHECK(cudaStreamCreateWithPriority(&stream, cudaStreamNonBlocking, 0) == cudaSuccess && stream,
          "stream create");
    CHECK(cudaStreamSynchronize(stream) == cudaSuccess, "stream sync");
    CHECK(cudaStreamDestroy(stream) == cudaSuccess, "stream destroy");
    CHECK(cudaFree(dev) == cudaSuccess && cudaFree(dev2) == cudaSuccess, "cudaFree");
}

void test_without_device()
{
    void *dev = nullptr;
    float host[4] = {};
    float out[4] = {};
    cudaStream_t stream = nullptr;
    CHECK(cudaMalloc(&dev, 16) == cudaErrorMemoryAllocation, "no device: cudaMalloc fails");
    CHECK(cudaMemcpy(out, host, sizeof host, cudaMemcpyHostToDevice) != cudaSuccess,
          "no device: H2D fails");
    CHECK(cudaMemcpy(out, host, sizeof host, cudaMemcpyDeviceToHost) != cudaSuccess,
          "no device: D2H fails");
    CHECK(cudaMemcpy(out, host, sizeof host, cudaMemcpyDeviceToDevice) != cudaSuccess,
          "no device: D2D fails");
    CHECK(cudaStreamCreateWithPriority(&stream, cudaStreamNonBlocking, 0) != cudaSuccess,
          "no device: stream create fails");
}
}  // namespace

int main()
{
    test_device_independent();
    if (cudaSetDevice(0) == cudaSuccess) {
        std::printf("device 0 present\n");
        test_with_device();
    }
    else {
        std::printf("no device 0\n");
        test_without_device();
    }
    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("lidar cuda shim: all checks passed\n");
    return 0;
}
