/* nvbufsurface_va.h — PROPOSED freeze (A8 ratifies; spec §11.1 rule 1)
 *
 * Backend interface for NvBufSurface-over-VA. B1 implements; B2/B3/muxer consume.
 * This is the NEW seam only — the public NvBufSurface API stays in
 * includes/nvbufsurface.h (frozen, NVIDIA Apache-2.0) and is implemented ON TOP
 * of this interface. Design facts: research/interop/DESIGN.md §1–§3.
 *
 * Principles: C99, no glib dependency, refcounted import cache (import once per
 * surface, release with surface), DRM-device↔HIP-device binding enforced at
 * backend creation (fail-loud on mismatch), linear-modifier preference policy
 * decided by spike S.
 */
#ifndef NV_BUFSURFACE_VA_H
#define NV_BUFSURFACE_VA_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NV_VA_SURFACE_API_VERSION 1

typedef enum {
    NV_VA_OK = 0,
    NV_VA_ERR_BAD_ARG,        /* NULL/invalid parameters            */
    NV_VA_ERR_DEVICE_MISMATCH,/* VA display and HIP device differ   */
    NV_VA_ERR_NO_MEMORY,
    NV_VA_ERR_IMPORT,         /* vaExportSurfaceHandle/hipImport    */
    NV_VA_ERR_UNSUPPORTED,    /* format/modifier/op not in v1 set   */
    NV_VA_ERR_IO,             /* drm/render-node                    */
} NvVaStatus;

typedef enum {                 /* mirrors NvBufSurfaceColorFormat subset for v1 */
    NV_VA_FORMAT_NV12,
    NV_VA_FORMAT_I420,
    NV_VA_FORMAT_RGBA,
    NV_VA_FORMAT_BGRA,
    NV_VA_FORMAT_RGB,
    NV_VA_FORMAT_BGR,
    NV_VA_FORMAT_GRAY8,
    NV_VA_FORMAT_P010,
} NvVaFormat;

typedef struct NvVaPlane {     /* per-plane export/import descriptor */
    int       dmabuf_fd;       /* -1 if not exported                 */
    void     *hip_ptr;         /* device address once imported       */
    uint32_t  offset;          /* bytes from fd base                 */
    uint32_t  pitch;           /* row stride                         */
    uint64_t  size;            /* plane size in bytes                */
    uint64_t  modifier;        /* DRM format modifier (DRM_FORMAT_MOD_LINEAR etc.) */
} NvVaPlane;

typedef struct NvVaSurfaceDesc {
    uint32_t    width, height;
    NvVaFormat  format;
    uint32_t    plane_count;
    NvVaPlane   planes[4];
    uint64_t    vasurface_id;  /* VA identifier, 0 if imported-only  */
    bool        external;      /* true = imported fd, false = pool   */
} NvVaSurfaceDesc;

typedef struct NvVaBackend  NvVaBackend;    /* opaque: VA display + HIP device pair */
typedef struct NvVaSurface  NvVaSurface;    /* opaque: refcounted surface + import cache */

/* Backend lifecycle ------------------------------------------------------- */
/* gpu_id selects HIP device; drm_device optional override ("/dev/dri/renderD128").
 * Fails with NV_VA_ERR_DEVICE_MISMATCH if the VA display's PCI bus does not
 * match the HIP device (guard from spike S). */
NvVaStatus nv_va_backend_create(uint32_t gpu_id, const char *drm_device,
                                NvVaBackend **out);
NvVaStatus nv_va_backend_destroy(NvVaBackend *b);

/* Surface lifecycle ------------------------------------------------------- */
/* Allocate from VA (linear preferred per spike policy). */
NvVaStatus nv_va_surface_alloc(NvVaBackend *b, uint32_t w, uint32_t h,
                               NvVaFormat fmt, NvVaSurface **out);
/* Import an external DMABUF (the fast path for decoder output). */
NvVaStatus nv_va_surface_from_dmabuf(NvVaBackend *b, int fd,
                                     const NvVaSurfaceDesc *desc,
                                     NvVaSurface **out);
NvVaStatus nv_va_surface_ref(NvVaSurface *s);
NvVaStatus nv_va_surface_unref(NvVaSurface *s);   /* destroys import cache entry */
NvVaStatus nv_va_surface_desc(const NvVaSurface *s, NvVaSurfaceDesc *out);

/* Access ------------------------------------------------------------------ */
/* Host mapping (mmap of dmabuf; unmap on release). */
NvVaStatus nv_va_surface_map_cpu(NvVaSurface *s, void **addr, uint32_t plane);
NvVaStatus nv_va_surface_unmap_cpu(NvVaSurface *s, void *addr);
/* Device access: ensures HIP import (cached; import-once policy). */
NvVaStatus nv_va_surface_hip_acquire(NvVaSurface *s, void **dev_ptr, uint32_t plane);
NvVaStatus nv_va_surface_hip_release(NvVaSurface *s);
/* Export to DMABUF (for VA decode/encode consumers). fd owned by surface. */
NvVaStatus nv_va_surface_export(NvVaSurface *s, int *fd, NvVaSurfaceDesc *desc);

/* Sync -------------------------------------------------------------------- */
NvVaStatus nv_va_surface_sync_for_device(NvVaSurface *s); /* CPU→GPU visibility  */
NvVaStatus nv_va_surface_sync_for_cpu(NvVaSurface *s);    /* GPU→CPU visibility  */

/* Stats (telemetry hook for spike/bench; zero-cost when NULL) -------------- */
typedef struct {
    uint64_t imports, import_cache_hits, exports, maps, faults;
} NvVaBackendStats;
NvVaStatus nv_va_backend_stats(NvVaBackend *b, NvVaBackendStats *out);

#ifdef __cplusplus
}
#endif
#endif /* NV_BUFSURFACE_VA_H */
