/* SPDX-License-Identifier: Apache-2.0 */
/* A failed allocation must not unregister unrelated live batches. */
#include "nvbufsurface.h"
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
static int fail_alignment;
int __real_posix_memalign(void **, size_t, size_t);
int __wrap_posix_memalign(void **p, size_t alignment, size_t size)
{
    return fail_alignment ? 12 : __real_posix_memalign(p, alignment, size);
}
extern uint32_t nvbuf_surface_live_count(void);
int main(void)
{
    NvBufSurfaceCreateParams p = {.size = 256, .memType = NVBUF_MEM_SYSTEM};
    NvBufSurface *live;
    assert(!NvBufSurfaceCreate(&live, 1, &p));
    assert(nvbuf_surface_live_count() == 1);
    fail_alignment = 1;
    NvBufSurface *failed = (void *)(uintptr_t)1;
    assert(NvBufSurfaceCreate(&failed, 3, &p) != 0);
    assert(failed == (void *)(uintptr_t)1);
    assert(nvbuf_surface_live_count() == 1);
    fail_alignment = 0;
    assert(!NvBufSurfaceDestroy(live));
    assert(nvbuf_surface_live_count() == 0);
}
