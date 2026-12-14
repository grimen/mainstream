/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for NvDsMemoryAllocator (frozen includes/NvDsMemoryAllocator.h
 * + INvDsAllocator.h) — written BEFORE implementation.
 */
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "NvDsMemoryAllocator.h"

#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

static int g_fail;

#ifdef MAINSTREAM_HAVE_HIP
static int g_force_no_devices = 0;
static int g_force_hip_malloc_fail = 0;
extern "C" hipError_t __real_hipGetDeviceCount(int *count);
extern "C" hipError_t __wrap_hipGetDeviceCount(int *count)
{
    if (g_force_no_devices) {
        if (count)
            *count = 0;
        return hipSuccess;
    }
    return __real_hipGetDeviceCount(count);
}
extern "C" hipError_t __real_hipMalloc(void **ptr, size_t size);
extern "C" hipError_t __wrap_hipMalloc(void **ptr, size_t size)
{
    if (g_force_hip_malloc_fail)
        return hipErrorMemoryAllocation;
    return __real_hipMalloc(ptr, size);
}
#endif

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void test_enum_values(void)
{
    CHECK(NVDS_MEM_DEFAULT == 0, "DEFAULT=0");
    CHECK(NVDS_MEM_CUDA_PINNED == 1, "PINNED=1");
    CHECK(NVDS_MEM_CUDA_DEVICE == 2, "DEVICE=2");
    CHECK(NVDS_MEM_CUDA_UNIFIED == 3, "UNIFIED=3");
    CHECK(NVDS_MEM_SYSTEM == 4, "SYSTEM=4");
}

static void test_system_alloc_write_free(void)
{
    NvDsMemoryAllocator a(0, NVDS_MEM_SYSTEM);
    void *p = a.Allocate(64);
    CHECK(p != nullptr, "system alloc");
    memset(p, 0xA5, 64);
    CHECK(static_cast<unsigned char *>(p)[0] == 0xA5, "byte0");
    CHECK(static_cast<unsigned char *>(p)[63] == 0xA5, "byte63");
    a.Deallocate(p);
    a.Deallocate(nullptr);
    CHECK(a.Allocate(0) == nullptr, "size 0");
}

static void test_default_is_usable(void)
{
    NvDsMemoryAllocator a(0, NVDS_MEM_DEFAULT);
    void *p = a.Allocate(32);
    CHECK(p != nullptr, "default alloc");
    /* DEFAULT may be SYSTEM (cpu-ci) or DEVICE (this AMD box). Either must
     * Deallocate without crash; host write only if we can detect SYSTEM. */
    a.Deallocate(p);
}

static void test_device_without_runtime_returns_null_or_ptr(void)
{
    NvDsMemoryAllocator a(0, NVDS_MEM_CUDA_DEVICE);
    void *p = a.Allocate(16);
#ifdef MAINSTREAM_HAVE_HIP
    /* HIP linked: may still be NULL if no device; not a host-test failure. */
    if (p)
        a.Deallocate(p);
#else
    CHECK(p == nullptr, "no HIP → DEVICE null");
#endif
}

/* NVDS_MEM_SYSTEM is "memory allocated by malloc()": suitably aligned for
 * any object type, every requested byte usable, distinct live blocks. */
static void test_system_is_malloc_memory(void)
{
    NvDsMemoryAllocator a(0, NVDS_MEM_SYSTEM);
    const uint32_t sizes[] = {1, 3, 64, 4096, 1u << 20};
    void *blocks[sizeof sizes / sizeof sizes[0]];
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        blocks[i] = a.Allocate(sizes[i]);
        CHECK(blocks[i] != nullptr, "system alloc");
        if (!blocks[i])
            continue;
        CHECK(reinterpret_cast<uintptr_t>(blocks[i]) % alignof(std::max_align_t) == 0,
              "malloc alignment");
        memset(blocks[i], static_cast<int>(i + 1), sizes[i]);
    }
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        unsigned char *p = static_cast<unsigned char *>(blocks[i]);
        if (!p)
            continue;
        CHECK(p[0] == i + 1 && p[sizes[i] - 1] == i + 1, "blocks do not overlap");
        a.Deallocate(p);
    }
}

/* Without a GPU the CUDA memory types cannot be satisfied: Allocate reports
 * failure with NULL instead of handing out memory of another kind. */
static void test_cuda_types_without_device(void)
{
    int devices = 0;
#ifdef MAINSTREAM_HAVE_HIP
    if (hipGetDeviceCount(&devices) != hipSuccess)
        devices = 0;
#endif
    if (devices > 0) {
        printf("GPU present: CUDA types are covered by nvds_mem_allocator_gpu\n");
        return;
    }
    const NvDsMemType types[] = {NVDS_MEM_CUDA_PINNED, NVDS_MEM_CUDA_DEVICE, NVDS_MEM_CUDA_UNIFIED};
    for (NvDsMemType t : types) {
        NvDsMemoryAllocator a(0, t);
        CHECK(a.Allocate(256) == nullptr, "no device -> NULL");
        a.Deallocate(nullptr);
    }
    /* With no device, DEFAULT must still give usable host memory. */
    NvDsMemoryAllocator def(0, NVDS_MEM_DEFAULT);
    unsigned char *p = static_cast<unsigned char *>(def.Allocate(128));
    CHECK(p != nullptr, "default alloc");
    if (p) {
        memset(p, 0x5A, 128);
        CHECK(p[127] == 0x5A, "default is host memory without a GPU");
        def.Deallocate(p);
    }
}

/* NvDsMemType names five memory types; a value outside the enum names no
 * memory, so Allocate hands out nothing whether or not a GPU is present. */
static void test_unknown_type_allocates_nothing(void)
{
    const int bogus[] = {5, 99, -1};
    for (int v : bogus) {
        NvDsMemoryAllocator a(0, static_cast<NvDsMemType>(v));
        CHECK(a.Allocate(64) == nullptr, "unknown type -> NULL");
        a.Deallocate(nullptr);
    }
}

int main(void)
{
    test_enum_values();
    test_system_alloc_write_free();
    test_default_is_usable();
    test_device_without_runtime_returns_null_or_ptr();
    test_system_is_malloc_memory();
    test_cuda_types_without_device();
    test_unknown_type_allocates_nothing();
#ifdef MAINSTREAM_HAVE_HIP
    {
        /* DEFAULT falls back to host memory when hipGetDeviceCount reports 0 devices. */
        g_force_no_devices = 1;
        NvDsMemoryAllocator def(0, NVDS_MEM_DEFAULT);
        unsigned char *p = static_cast<unsigned char *>(def.Allocate(64));
        CHECK(p != nullptr, "DEFAULT falls back to host memory when no GPU");
        if (p) {
            p[0] = 0x42;
            def.Deallocate(p);
        }
        g_force_no_devices = 0;

        /* Invalid GPU id fails hipSetDevice cleanly. */
        NvDsMemoryAllocator bad_gpu(9999, NVDS_MEM_CUDA_DEVICE);
        CHECK(bad_gpu.Allocate(64) == nullptr, "invalid gpuId -> NULL");

        /* hipMalloc failure returns NULL cleanly. */
        int count = 0;
        if (hipGetDeviceCount(&count) == hipSuccess && count > 0) {
            g_force_hip_malloc_fail = 1;
            NvDsMemoryAllocator dev(0, NVDS_MEM_CUDA_DEVICE);
            CHECK(dev.Allocate(64) == nullptr, "hipMalloc failure -> NULL");
            g_force_hip_malloc_fail = 0;
        }
    }
#endif
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_mem_allocator host: ok\n");
    return 0;
}
