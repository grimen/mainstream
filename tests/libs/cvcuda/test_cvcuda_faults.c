/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection contract tests for cvcuda: unavailable HIP backend/device,
 * HIP and host allocation failures, transfer/staging OOM rollback, invalid
 * resize interpolation, and gaussian/composite CPU staging OOM paths.
 */
#include "cvcuda.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_force_hip_avail = -1;
static int g_fail_hip_alloc;
static int g_fail_malloc_at;
static int g_fail_calloc_at;

int __real_cvcuda_hip_available(void);
int __wrap_cvcuda_hip_available(void);
int __wrap_cvcuda_hip_available(void)
{
    if (g_force_hip_avail >= 0)
        return g_force_hip_avail;
    return __real_cvcuda_hip_available();
}

int __real_cvcuda_hip_alloc(void **ptr, size_t nbytes);
int __wrap_cvcuda_hip_alloc(void **ptr, size_t nbytes);
int __wrap_cvcuda_hip_alloc(void **ptr, size_t nbytes)
{
    if (g_fail_hip_alloc)
        return CVCUDA_ERR_NOMEM;
    return __real_cvcuda_hip_alloc(ptr, nbytes);
}

void *__real_malloc(size_t n);
void *__wrap_malloc(size_t n);
void *__wrap_malloc(size_t n)
{
    if (g_fail_malloc_at > 0 && --g_fail_malloc_at == 0)
        return NULL;
    return __real_malloc(n);
}

void *__real_calloc(size_t nmemb, size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_calloc(size_t nmemb, size_t size)
{
    if (g_fail_calloc_at > 0 && --g_fail_calloc_at == 0)
        return NULL;
    return __real_calloc(nmemb, size);
}

int main(void)
{
    CvcudaTensor h = {0}, d = {0}, out = {0};
    unsigned char fake_dev[4 * 4 * 3];
    memset(fake_dev, 0x22, sizeof fake_dev);

    /* Unavailable HIP backend & device allocation rejection. */
    g_force_hip_avail = 0;
    CHECK(cvcuda_set_backend(CVCUDA_BACKEND_HIP) == CVCUDA_ERR_DEVICE,
          "set_backend(HIP) without HIP fails with ERR_DEVICE");
    CHECK(cvcuda_tensor_alloc(&d, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HIP) == CVCUDA_ERR_DEVICE,
          "HIP tensor alloc without HIP fails with ERR_DEVICE");

    /* Host calloc failure. */
    g_fail_calloc_at = 1;
    CHECK(cvcuda_tensor_alloc(&h, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_ERR_NOMEM,
          "host tensor alloc OOM returns ERR_NOMEM");
    g_fail_calloc_at = 0;

    /* Valid host tensor for transfer/op tests. */
    CHECK(cvcuda_tensor_alloc(&h, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "host tensor alloc");

    /* Invalid resize interpolation method. */
    CHECK(cvcuda_resize(&h, &out, 2, 2, 9) == CVCUDA_ERR_INVALID,
          "resize rejects invalid interpolation mode");

    /* HIP available, but cvcuda_hip_alloc fails: alloc + to_device(host/hip) fail cleanly. */
    g_force_hip_avail = 1;
    g_fail_hip_alloc = 1;
    CHECK(cvcuda_tensor_alloc(&d, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HIP) == CVCUDA_ERR_NOMEM,
          "HIP tensor alloc failure returns ERR_NOMEM");
    CHECK(cvcuda_tensor_to_device(&h, &out) == CVCUDA_ERR_NOMEM,
          "to_device from host fails when HIP alloc fails");
    d = h;
    d.device = CVCUDA_DEVICE_HIP;
    d.own = 0;
    d.data = fake_dev;
    CHECK(cvcuda_tensor_to_device(&d, &out) == CVCUDA_ERR_NOMEM,
          "to_device from HIP fails when HIP alloc fails");
    g_fail_hip_alloc = 0;

    /* to_host OOM from both host and HIP sources. */
    g_fail_calloc_at = 1;
    CHECK(cvcuda_tensor_to_host(&h, &out) == CVCUDA_ERR_NOMEM,
          "to_host from host fails on calloc OOM");
    g_fail_calloc_at = 1;
    CHECK(cvcuda_tensor_to_host(&d, &out) == CVCUDA_ERR_NOMEM,
          "to_host from HIP fails on calloc OOM");
    g_fail_calloc_at = 0;

    /* CPU backend: gaussian kernel malloc OOM and temp tensor calloc OOM. */
    CHECK(cvcuda_set_backend(CVCUDA_BACKEND_CPU) == CVCUDA_OK, "select CPU backend");
    CHECK(cvcuda_tensor_alloc(&out, 4, 4, 3, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "host dst alloc");
    g_fail_malloc_at = 1;
    CHECK(cvcuda_gaussian(&h, &out, 3, 1.0f) == CVCUDA_ERR_NOMEM,
          "cpu_gaussian kernel malloc OOM returns ERR_NOMEM");
    g_fail_malloc_at = 0;
    g_fail_calloc_at = 1;
    CHECK(cvcuda_gaussian(&h, &out, 3, 1.0f) == CVCUDA_ERR_NOMEM,
          "cpu_gaussian temp tensor calloc OOM returns ERR_NOMEM");
    g_fail_calloc_at = 0;

    /* run_cpu host_view OOM when src is a HIP tensor. */
    g_fail_calloc_at = 1;
    CHECK(cvcuda_gaussian(&d, &out, 3, 1.0f) == CVCUDA_ERR_NOMEM,
          "run_cpu fails when host_view alloc fails");
    g_fail_calloc_at = 0;

    /* cvcuda_composite host_view OOM on fg, bg, and mask (1st, 2nd, 3rd calloc). */
    CvcudaTensor mask = {0};
    CHECK(cvcuda_tensor_alloc(&mask, 4, 4, 1, CVCUDA_DTYPE_U8, CVCUDA_DEVICE_HOST) == CVCUDA_OK,
          "mask alloc");
    CvcudaTensor dmask = mask;
    dmask.device = CVCUDA_DEVICE_HIP;
    dmask.own = 0;
    /* Only fail fg host_view (fg is HIP). */
    g_fail_calloc_at = 1;
    CHECK(cvcuda_composite(&d, &h, &mask, &out) == CVCUDA_ERR_NOMEM,
          "composite fails on fg host_view OOM");
    /* fg is host (no alloc), bg is HIP (1st calloc fails). */
    g_fail_calloc_at = 1;
    CHECK(cvcuda_composite(&h, &d, &mask, &out) == CVCUDA_ERR_NOMEM,
          "composite fails on bg host_view OOM");
    /* fg, bg are host, mask is HIP (1st calloc fails). */
    g_fail_calloc_at = 1;
    CHECK(cvcuda_composite(&h, &h, &dmask, &out) == CVCUDA_ERR_NOMEM,
          "composite fails on mask host_view OOM");
    g_fail_calloc_at = 0;

    cvcuda_tensor_free(&mask);
    cvcuda_tensor_free(&out);
    cvcuda_tensor_free(&h);
    g_force_hip_avail = -1;

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("cvcuda faults: ok\n");
    return 0;
}
