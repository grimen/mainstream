/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU path for NvDsMemoryAllocator. SKIP when no HIP device.
 * Contract: NVDS_MEM_CUDA_DEVICE is HIP device memory (round-trip copy).
 */
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "NvDsMemoryAllocator.h"
#include <hip/hip_runtime_api.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

int main(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0) {
        printf("SKIP no HIP device\n");
        return 0;
    }

    const uint32_t bytes = 1024 * 1024;
    unsigned char *host = new unsigned char[bytes];
    unsigned char *back = new unsigned char[bytes];
    memset(host, 0x3C, bytes);
    memset(back, 0, bytes);

    NvDsMemoryAllocator dev(0, NVDS_MEM_CUDA_DEVICE);
    double t0 = now_ms();
    void *d = dev.Allocate(bytes);
    CHECK(d != nullptr, "device alloc");
    CHECK(hipMemcpy(d, host, bytes, hipMemcpyHostToDevice) == hipSuccess, "H2D");
    CHECK(hipMemcpy(back, d, bytes, hipMemcpyDeviceToHost) == hipSuccess, "D2H");
    CHECK(back[0] == 0x3C && back[bytes - 1] == 0x3C, "roundtrip");
    dev.Deallocate(d);
    printf("gpu DEVICE 1MiB alloc+H2D+D2H+free: %.3f ms\n", now_ms() - t0);

    NvDsMemoryAllocator pin(0, NVDS_MEM_CUDA_PINNED);
    void *h = pin.Allocate(4096);
    CHECK(h != nullptr, "pinned alloc");
    memset(h, 0x11, 4096);
    CHECK(static_cast<unsigned char *>(h)[0] == 0x11, "pinned host write");
    pin.Deallocate(h);

    NvDsMemoryAllocator uni(0, NVDS_MEM_CUDA_UNIFIED);
    void *u = uni.Allocate(256);
    CHECK(u != nullptr, "unified alloc");
    memset(u, 0x22, 256);
    CHECK(hipDeviceSynchronize() == hipSuccess, "unified sync");
    CHECK(static_cast<unsigned char *>(u)[255] == 0x22, "unified write");
    uni.Deallocate(u);

    NvDsMemoryAllocator def(0, NVDS_MEM_DEFAULT);
    void *p = def.Allocate(128);
    CHECK(p != nullptr, "default alloc");
    CHECK(hipMemcpy(back, p, 128, hipMemcpyDeviceToHost) == hipSuccess, "DEFAULT is device memory");
    def.Deallocate(p);

    delete[] host;
    delete[] back;
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_mem_allocator gpu: ok\n");
    return 0;
}
