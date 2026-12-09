/* SPDX-License-Identifier: Apache-2.0 */
/* Public opaque resource API fixture, without a GPU or driver dependency. */
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#ifndef STUB_MARKER
#define STUB_MARKER 17
#endif
static int create(void **p)
{
    *p = malloc(16);
    if (*p)
        *(unsigned char *)*p = STUB_MARKER;
    return *p ? 0 : 2;
}
int hipMalloc(void **p, size_t n)
{
    if (!n) {
        *p = NULL;
        return 2;
    }
    return create(p);
}
int hipFree(void *p)
{
    if (p && *(unsigned char *)p != STUB_MARKER)
        return 22;
    free(p);
    return 0;
}
int hipHostMalloc(void **p, size_t n, unsigned flags)
{
    (void)n;
    (void)flags;
    return create(p);
}
int hipHostFree(void *p)
{
    free(p);
    return 0;
}
int hipEventCreateWithFlags(void **p, unsigned flags)
{
    (void)flags;
    return create(p);
}
int hipEventCreate(void **p)
{
    return hipEventCreateWithFlags(p, 0);
}
int hipEventDestroy(void *p)
{
    free(p);
    return 0;
}
int hipStreamCreateWithFlags(void **p, unsigned flags)
{
    (void)flags;
    return create(p);
}
int hipStreamDestroy(void *p)
{
    free(p);
    return 0;
}
int hipStreamEndCapture(void *stream, void **p)
{
    (void)stream;
    return create(p);
}
int hipGraphDestroy(void *p)
{
    free(p);
    return 0;
}
int hipGraphInstantiate(void **p, void *graph, void **node, char *log, size_t size)
{
    (void)graph;
    (void)node;
    (void)log;
    (void)size;
    return create(p);
}
int hipGraphExecDestroy(void *p)
{
    free(p);
    return 0;
}
int hipImportExternalMemory(void **p, const void *desc)
{
    (void)desc;
    return create(p);
}
int hipDestroyExternalMemory(void *p)
{
    free(p);
    return 0;
}
int hipExternalMemoryGetMappedBuffer(void **p, void *memory, const void *desc)
{
    (void)memory;
    (void)desc;
    return create(p);
}
int NvBufSurfaceAllocate(void **p, unsigned count, const void *params)
{
    (void)count;
    (void)params;
    return create(p);
}
int NvBufSurfaceCreate(void **p, unsigned count, const void *params)
{
    return NvBufSurfaceAllocate(p, count, params);
}
int NvBufSurfaceDestroy(void *p)
{
    free(p);
    return 0;
}
static unsigned next_id;
int vaCreateSurfaces(void *d, unsigned f, unsigned w, unsigned h, unsigned *ids, unsigned n,
                     void *attrs, unsigned na)
{
    (void)d;
    (void)f;
    (void)w;
    (void)h;
    (void)attrs;
    (void)na;
    for (unsigned i = 0; i < n; i++)
        ids[i] = next_id++;
    return 0;
}
int vaDestroySurfaces(void *d, unsigned *ids, int n)
{
    (void)d;
    (void)ids;
    (void)n;
    return 0;
}
int vaCreateConfig(void *d, int p, int e, void *attrs, int n, unsigned *id)
{
    (void)d;
    (void)p;
    (void)e;
    (void)attrs;
    (void)n;
    *id = 0;
    return 0;
}
int vaDestroyConfig(void *d, unsigned id)
{
    (void)d;
    (void)id;
    return 0;
}
int vaCreateContext(void *d, unsigned c, int w, int h, int f, unsigned *targets, int n,
                    unsigned *id)
{
    (void)d;
    (void)c;
    (void)w;
    (void)h;
    (void)f;
    (void)targets;
    (void)n;
    *id = next_id++;
    return 0;
}
int vaDestroyContext(void *d, unsigned id)
{
    (void)d;
    (void)id;
    return 0;
}
int vaCreateBuffer(void *d, unsigned c, int t, unsigned size, unsigned n, void *data, unsigned *id)
{
    (void)d;
    (void)c;
    (void)t;
    (void)size;
    (void)n;
    (void)data;
    *id = next_id++;
    return 0;
}
int vaDestroyBuffer(void *d, unsigned id)
{
    (void)d;
    (void)id;
    return 0;
}

int hipHostRegister(void *p, size_t n, unsigned f)
{
    (void)p;
    (void)n;
    (void)f;
    return 0;
}
int hipHostUnregister(void *p)
{
    (void)p;
    return 0;
}

int local_allocations(void)
{
    void *p = NULL;
    int rc = hipMalloc(&p, 64);
    if (rc)
        return rc;
    if (*(unsigned char *)p != STUB_MARKER)
        return 23;
    return hipFree(p);
}

void *release_callback(void)
{
    return (void *)hipFree;
}

/* Byte movement oracle, including nested aliases and SDK-owned scratch.
 * A zero-size request injects a failure; the observer must preserve it. */
int hipMemcpy(void *dst, const void *src, size_t n, int kind)
{
    if (!n)
        return 2;
    if (kind == 1) {
        void *scratch = NULL;
        if (hipMalloc(&scratch, 1) || hipFree(scratch))
            return 3;
    }
    memcpy(dst, src, n);
    return 0;
}
int hipMemcpyAsync(void *dst, const void *src, size_t n, int kind, void *stream)
{
    (void)stream;
    return hipMemcpy(dst, src, n, kind);
}
int hipMemcpy2D(void *dst, size_t dp, const void *src, size_t sp, size_t w, size_t h, int kind)
{
    if (!w || !h || dp < w || sp < w)
        return 2;
    for (size_t row = 0; row < h; row++)
        if (hipMemcpy((char *)dst + row * dp, (const char *)src + row * sp, w, kind))
            return 3;
    return 0;
}
int hipMemcpy2DAsync(void *dst, size_t dp, const void *src, size_t sp, size_t w, size_t h, int kind,
                     void *stream)
{
    (void)stream;
    return hipMemcpy2D(dst, dp, src, sp, w, h, kind);
}
