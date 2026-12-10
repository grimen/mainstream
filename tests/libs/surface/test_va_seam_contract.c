/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Device-independent part of the VA seam contract (nvbufsurface_va.h):
 * NULL/invalid arguments report NV_VA_ERR_BAD_ARG, an unopenable render node
 * reports NV_VA_ERR_IO, and a DRM device that is not the HIP device's PCI
 * function reports NV_VA_ERR_DEVICE_MISMATCH (fail loud at backend creation).
 * The results are the same with or without an AMD GPU.
 */
#include <stdio.h>

#include "nvbufsurface_va.h"

static int failures;
#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int main(void)
{
    NvVaBackend *b = (NvVaBackend *)0;
    NvVaSurface *s = (NvVaSurface *)0;
    NvVaSurfaceDesc desc = {0};
    NvVaBackendStats stats;
    void *ptr = (void *)0;
    int fd = -1;

    CHECK(nv_va_backend_create(0, NULL, NULL) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_backend_create(0, "/nonexistent/renderD999", &b) == NV_VA_ERR_IO);
    CHECK(b == NULL);
    /* /dev/null is not a DRM node, so it matches no HIP device. */
    CHECK(nv_va_backend_create(0, "/dev/null", &b) == NV_VA_ERR_DEVICE_MISMATCH);
    CHECK(b == NULL);
    /* No render node belongs to a HIP device id this large. */
    CHECK(nv_va_backend_create(4096, NULL, &b) == NV_VA_ERR_DEVICE_MISMATCH);
    CHECK(b == NULL);
    CHECK(nv_va_backend_destroy(NULL) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_backend_stats(NULL, &stats) == NV_VA_ERR_BAD_ARG);

    CHECK(nv_va_surface_alloc(NULL, 64, 64, NV_VA_FORMAT_NV12, &s) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_from_dmabuf(NULL, 3, &desc, &s) == NV_VA_ERR_BAD_ARG);
    CHECK(s == NULL);
    CHECK(nv_va_surface_ref(NULL) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_unref(NULL) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_desc(NULL, &desc) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_map_cpu(NULL, &ptr, 0) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_unmap_cpu(NULL, ptr) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_hip_acquire(NULL, &ptr, 0) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_hip_release(NULL) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_export(NULL, &fd, &desc) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_sync_for_device(NULL) == NV_VA_ERR_BAD_ARG);
    CHECK(nv_va_surface_sync_for_cpu(NULL) == NV_VA_ERR_BAD_ARG);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("VA seam argument contract: OK\n");
    return 0;
}
