/* SPDX-License-Identifier: Apache-2.0 */
/* Allocation failures must release every resource in the partial batch and
 * leave the caller's output unchanged. Inject failures at each boundary. */
#include "nvbufsurface.h"
#include <hip/hip_runtime_api.h>
#include <stdio.h>
#include <stdlib.h>

static int step, fail_at, count, registered, device;
/* Set once the scenarios finish: exit-time runtime code (for example gcov's
 * counter dump) may free memory this test never saw allocated. */
static int finished;
static void *owned[128];
static void remember(void *p)
{
    if (p)
        owned[count++] = p;
}
static void forget(void *p)
{
    for (int i = 0; i < count; i++)
        if (owned[i] == p) {
            owned[i] = owned[--count];
            return;
        }
    if (p && !finished)
        abort();
}
static int fail(void)
{
    return ++step == fail_at;
}
void *__real_calloc(size_t, size_t);
void __real_free(void *);
int __real_posix_memalign(void **, size_t, size_t);
void *__wrap_calloc(size_t n, size_t s)
{
    if (fail())
        return NULL;
    void *p = __real_calloc(n, s);
    remember(p);
    return p;
}
void __wrap_free(void *p)
{
    forget(p);
    __real_free(p);
}
int __wrap_posix_memalign(void **p, size_t a, size_t n)
{
    if (fail())
        return 12;
    int rc = __real_posix_memalign(p, a, n);
    if (!rc)
        remember(*p);
    return rc;
}
hipError_t __wrap_hipGetDevice(int *d)
{
    *d = device;
    return hipSuccess;
}
hipError_t __wrap_hipSetDevice(int d)
{
    if (d < 0 || d > 1)
        return hipErrorInvalidDevice;
    device = d;
    return hipSuccess;
}
hipError_t __wrap_hipMalloc(void **p, size_t n)
{
    if (fail())
        return hipErrorOutOfMemory;
    *p = __real_calloc(1, n);
    remember(*p);
    return *p ? hipSuccess : hipErrorOutOfMemory;
}
hipError_t __wrap_hipMallocManaged(void **p, size_t n, unsigned flags)
{
    (void)flags;
    return __wrap_hipMalloc(p, n);
}
hipError_t __wrap_hipFree(void *p)
{
    forget(p);
    __real_free(p);
    return hipSuccess;
}
hipError_t __wrap_hipHostRegister(void *p, size_t n, unsigned flags)
{
    (void)p;
    (void)n;
    (void)flags;
    if (fail())
        return hipErrorOutOfMemory;
    registered++;
    return hipSuccess;
}
hipError_t __wrap_hipHostUnregister(void *p)
{
    (void)p;
    registered--;
    return hipSuccess;
}
static int run(void)
{
    const NvBufSurfaceMemType types[] = {NVBUF_MEM_SYSTEM, NVBUF_MEM_CUDA_PINNED,
                                         NVBUF_MEM_CUDA_DEVICE, NVBUF_MEM_CUDA_UNIFIED};
    for (unsigned t = 0; t < sizeof(types) / sizeof(types[0]); t++)
        for (int contiguous = 0; contiguous < 2; contiguous++)
            for (int extended = 0; extended < 2; extended++)
                for (fail_at = 1; fail_at < 16; fail_at++) {
                    step = 0;
                    device = 1;
                    NvBufSurfaceCreateParams p = {0};
                    p.memType = types[t];
                    p.size = 512;
                    p.isContiguous = contiguous;
                    NvBufSurface *sentinel = (NvBufSurface *)(uintptr_t)1, *s = sentinel;
                    NvBufSurfaceAllocateParams a = {0};
                    a.params = p;
                    int rc =
                        extended ? NvBufSurfaceAllocate(&s, 3, &a) : NvBufSurfaceCreate(&s, 3, &p);
                    if (rc == 0)
                        NvBufSurfaceDestroy(s);
                    else if (s != sentinel)
                        return 1;
                    if (count || registered || device != 1) {
                        fprintf(
                            stderr,
                            "type=%d contiguous=%d step=%d count=%d registrations=%d device=%d\n",
                            types[t], contiguous, fail_at, count, registered, device);
                        return 1;
                    }
                }
    return 0;
}

int main(void)
{
    int rc = run();
    finished = 1;
    return rc;
}
