/* SPDX-License-Identifier: Apache-2.0 */
/* VA_INVALID_SURFACE, rather than zero, denotes an invalid VA surface ID.
 * Exercise the seam lifecycle with ID zero and an imported-only descriptor. */
#define MAINSTREAM_HAVE_VA 1
#define vaDestroySurfaces test_destroy_surfaces
#define hipImportExternalMemory test_import
#define hipExternalMemoryGetMappedBuffer test_map
#define hipDestroyExternalMemory test_release
#define hipFree test_free
#include "../../../src/libs/surface/nvbufsurface_va.c"

static unsigned destroyed;
VAStatus test_destroy_surfaces(VADisplay dpy, VASurfaceID *ids, int n)
{
    (void)dpy;
    if (n != 1 || ids[0] != 0)
        abort();
    destroyed++;
    return VA_STATUS_SUCCESS;
}

static int imports, views, map_calls, fail_map;
hipError_t test_import(hipExternalMemory_t *out, const hipExternalMemoryHandleDesc *desc)
{
    if (fcntl(desc->handle.fd, F_GETFD) < 0)
        abort();
    *out = (hipExternalMemory_t)(uintptr_t)1;
    imports++;
    return hipSuccess;
}
hipError_t test_map(void **out, hipExternalMemory_t ext, const hipExternalMemoryBufferDesc *desc)
{
    (void)ext;
    (void)desc;
    if (++map_calls == fail_map)
        return hipErrorOutOfMemory;
    *out = malloc(1);
    views++;
    return hipSuccess;
}
hipError_t test_free(void *ptr)
{
    free(ptr);
    views--;
    return hipSuccess;
}
hipError_t test_release(hipExternalMemory_t ext)
{
    (void)ext;
    if (views)
        abort(); /* all mapped views must be released first */
    imports--;
    return hipSuccess;
}

int main(void)
{
    NvVaBackend backend = {0};
    NvVaSurface *owned = calloc(1, sizeof(*owned));
    owned->b = &backend;
    owned->ref = 1;
    owned->id = 0;
    if (nv_va_surface_unref(owned) != NV_VA_OK || destroyed != 1)
        return 1;
    NvVaSurface *imported = calloc(1, sizeof(*imported));
    imported->b = &backend;
    imported->ref = 1;
    imported->id = 0;
    imported->desc.external = true;
    if (nv_va_surface_unref(imported) != NV_VA_OK || destroyed != 1)
        return 1;
    NvVaSurface *partial = calloc(1, sizeof(*partial));
    partial->b = &backend;
    partial->ref = 1;
    partial->desc.external = true;
    partial->desc.width = 128;
    partial->desc.height = 64;
    partial->desc.format = NV_VA_FORMAT_NV12;
    partial->desc.plane_count = 2;
    int fd = open("/dev/null", O_RDONLY);
    if (fd < 0)
        return 1;
    for (int i = 0; i < 2; i++) {
        partial->desc.planes[i].dmabuf_fd = fd;
        partial->desc.planes[i].pitch = 128;
        partial->desc.planes[i].size = 12288;
    }
    partial->desc.planes[1].offset = 8192;
    fail_map = 2;
    void *ptr = NULL;
    if (nv_va_surface_hip_acquire(partial, &ptr, 0) != NV_VA_ERR_IMPORT || imports || views)
        return 1;
    fail_map = 0;
    if (nv_va_surface_hip_acquire(partial, &ptr, 0) != NV_VA_OK || imports != 1 || views != 2)
        return 1;
    if (nv_va_surface_unref(partial) != NV_VA_OK || imports || views || fcntl(fd, F_GETFD) != -1)
        return 1;
    return 0;
}
