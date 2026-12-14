/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection contract tests for nvds_roi_gather:
 * map failure on src/dst (verifying src unmaps when dst map fails),
 * null mapped address, and unmap error propagation.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nvbufsurface.h"
#include "nvds_roi_gather.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

int __real_NvBufSurfaceMap(NvBufSurface *, int, int, NvBufSurfaceMemMapFlags);
int __real_NvBufSurfaceUnMap(NvBufSurface *, int, int);

static int g_map_fail_on;
static int g_map_calls;
static int g_unmap_fail_on;
static int g_unmap_calls;
static int g_null_addr_on;

int __wrap_NvBufSurfaceMap(NvBufSurface *s, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    g_map_calls++;
    if (g_map_fail_on > 0 && g_map_calls == g_map_fail_on)
        return -1;
    int rc = __real_NvBufSurfaceMap(s, index, plane, type);
    if (rc == 0 && g_null_addr_on > 0 && g_map_calls == g_null_addr_on) {
        if (index < 0) {
            for (uint32_t i = 0; i < s->batchSize; i++)
                s->surfaceList[i].mappedAddr.addr[0] = NULL;
        }
        else {
            s->surfaceList[index].mappedAddr.addr[0] = NULL;
        }
    }
    return rc;
}

int __wrap_NvBufSurfaceUnMap(NvBufSurface *s, int index, int plane)
{
    g_unmap_calls++;
    int rc = __real_NvBufSurfaceUnMap(s, index, plane);
    if (g_unmap_fail_on > 0 && g_unmap_calls == g_unmap_fail_on)
        return -1;
    return rc;
}

static void reset_hooks(void)
{
    g_map_fail_on = 0;
    g_map_calls = 0;
    g_unmap_fail_on = 0;
    g_unmap_calls = 0;
    g_null_addr_on = 0;
}

static NvBufSurface *make_rgba(uint32_t w, uint32_t h, uint32_t batch)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof p);
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    return NvBufSurfaceCreate(&s, batch, &p) == 0 ? s : NULL;
}

int main(void)
{
    NvBufSurface *src = make_rgba(8, 8, 1);
    NvBufSurface *dst = make_rgba(4, 4, 1);
    CHECK(src && dst, "alloc");
    if (!src || !dst)
        return 1;
    NvDsRoiBox box = {0, 0, 4, 4};

    /* Source map fails -> immediate -1, no unmaps. */
    reset_hooks();
    g_map_fail_on = 1;
    CHECK(nvds_roi_gather(src, 0, &box, 1, dst, 1) == -1, "src map failure");
    CHECK(g_unmap_calls == 0, "no unmap when src map failed");

    /* Destination map fails -> -1, source must be unmapped. */
    reset_hooks();
    g_map_fail_on = 2;
    CHECK(nvds_roi_gather(src, 0, &box, 1, dst, 1) == -1, "dst map failure");
    CHECK(g_unmap_calls == 1, "src unmapped on dst map failure");

    /* Null mapped pointer -> -1, both surfaces unmapped. */
    reset_hooks();
    g_null_addr_on = 2;
    CHECK(nvds_roi_gather(src, 0, &box, 1, dst, 1) == -1, "null dst mapped addr");
    CHECK(g_unmap_calls == 2, "both unmapped on null addr");

    /* Source unmap failure propagates. */
    reset_hooks();
    g_unmap_fail_on = 1;
    CHECK(nvds_roi_gather(src, 0, &box, 1, dst, 0) == -1, "src unmap failure propagates");

    /* Destination unmap failure propagates. */
    reset_hooks();
    g_unmap_fail_on = 2;
    CHECK(nvds_roi_gather(src, 0, &box, 1, dst, 0) == -1, "dst unmap failure propagates");

    reset_hooks();
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_roi_gather faults: ok\n");
    return 0;
}
