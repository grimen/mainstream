/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for NvDsMemoryAllocator (frozen includes/NvDsMemoryAllocator.h
 * + INvDsAllocator.h) — written BEFORE implementation.
 */
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "NvDsMemoryAllocator.h"

static int g_fail;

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

int main(void)
{
    test_enum_values();
    test_system_alloc_write_free();
    test_default_is_usable();
    test_device_without_runtime_returns_null_or_ptr();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_mem_allocator host: ok\n");
    return 0;
}
