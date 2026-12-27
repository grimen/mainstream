/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvbufsurface — clean-room NvBufSurface API over host memory and
 * (when built with VA+HIP) VA-API surfaces. Contract: includes/nvbufsurface.h.
 * Device policy from packet S (DESIGN.md §6.2): LINEAR alloc, PCI BDF guard,
 * import-once cache, no silent memcpy fallback.
 */
#include "nvbufsurface_priv.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif
#ifdef __linux__
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#endif

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static NvBufBatch *g_live;
static uint32_t g_live_count;
static uint32_t g_create_count;

#define CPU_SHADOW_PENDING UINT32_C(0x80000000)
#define CPU_SHADOW_MODE(flags) ((flags) & ~CPU_SHADOW_PENDING)

static int destroy_owned(NvBufSurface *surf);

/* Public-prefix discriminator, not a defense against forged objects. The self
 * pointer rejects copied prefixes; the version and layout sizes reject runtime
 * copies with incompatible private layouts. Creator DSOs must stay loaded for
 * the lifetime of their allocations, as with their other callback objects. */
static uintptr_t batch_tag(void)
{
    return (uintptr_t)0x4e564202u ^ ((uintptr_t)sizeof(NvBufBatch) << 16) ^
           ((uintptr_t)sizeof(NvBufItem) << 8);
}
static void init_owner(NvBufBatch *b)
{
    b->pub._reserved[0] = &b->pub;
    b->pub._reserved[1] = (void *)batch_tag();
    b->owner_destroy = destroy_owned;
#ifdef MAINSTREAM_HAVE_EGL
    b->owner_egl_map = nvbuf_egl_map;
    b->owner_egl_unmap = nvbuf_egl_unmap;
#endif
}
NvBufBatch *nvbuf_batch_from_pub(NvBufSurface *s)
{
    if (!s || s->_reserved[0] != s || (uintptr_t)s->_reserved[1] != batch_tag())
        return NULL;
    return (NvBufBatch *)s;
}

int nvbuf_surface_ref_internal(NvBufSurface *s)
{
    if (!s)
        return -1;
    NvBufBatch *b = nvbuf_batch_from_pub(s);
    if (!b)
        return -1;
    __atomic_fetch_add(&b->refs, 1, __ATOMIC_RELAXED);
    return 0;
}

int nvbuf_surface_unique_internal(NvBufSurface *s)
{
    NvBufBatch *b = nvbuf_batch_from_pub(s);
    return b && __atomic_load_n(&b->refs, __ATOMIC_ACQUIRE) == 1;
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
    if (a <= 1)
        return v;
    return (v + a - 1) & ~(a - 1);
}

int nvbuf_format_planes(NvBufSurfaceColorFormat fmt, uint32_t w, uint32_t h, uint32_t align,
                        NvBufSurfacePlaneParams *pp)
{
    if (!w || !h)
        return -1;
    memset(pp, 0, sizeof(*pp));
    switch (fmt) {
        case NVBUF_COLOR_FORMAT_GRAY8:
            pp->num_planes = 1;
            pp->width[0] = w;
            pp->height[0] = h;
            pp->bytesPerPix[0] = 1;
            break;
        case NVBUF_COLOR_FORMAT_UYVY:
            /* Packed 4:2:2: one plane, U Y0 V Y1, two bytes per pixel. */
            pp->num_planes = 1;
            pp->width[0] = w;
            pp->height[0] = h;
            pp->bytesPerPix[0] = 2;
            break;
        case NVBUF_COLOR_FORMAT_NV12:
        case NVBUF_COLOR_FORMAT_NV12_ER:
        case NVBUF_COLOR_FORMAT_NV12_709:
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            pp->num_planes = 2;
            pp->width[0] = w;
            pp->height[0] = h;
            pp->bytesPerPix[0] = 1;
            pp->width[1] = w / 2 + w % 2;
            pp->height[1] = h / 2 + h % 2;
            pp->bytesPerPix[1] = 2;
            break;
        case NVBUF_COLOR_FORMAT_YUV420:
        case NVBUF_COLOR_FORMAT_YUV420_ER:
            pp->num_planes = 3;
            pp->width[0] = w;
            pp->height[0] = h;
            pp->bytesPerPix[0] = 1;
            pp->width[1] = w / 2 + w % 2;
            pp->height[1] = h / 2 + h % 2;
            pp->bytesPerPix[1] = 1;
            pp->width[2] = w / 2 + w % 2;
            pp->height[2] = h / 2 + h % 2;
            pp->bytesPerPix[2] = 1;
            break;
        case NVBUF_COLOR_FORMAT_RGBA:
        case NVBUF_COLOR_FORMAT_BGRA:
        case NVBUF_COLOR_FORMAT_ARGB:
        case NVBUF_COLOR_FORMAT_ABGR:
        case NVBUF_COLOR_FORMAT_RGBx:
        case NVBUF_COLOR_FORMAT_BGRx:
            pp->num_planes = 1;
            pp->width[0] = w;
            pp->height[0] = h;
            pp->bytesPerPix[0] = 4;
            break;
        case NVBUF_COLOR_FORMAT_RGB:
        case NVBUF_COLOR_FORMAT_BGR:
            pp->num_planes = 1;
            pp->width[0] = w;
            pp->height[0] = h;
            pp->bytesPerPix[0] = 3;
            break;
        case NVBUF_COLOR_FORMAT_NV12_10LE:
            pp->num_planes = 2;
            pp->width[0] = w;
            pp->height[0] = h;
            pp->bytesPerPix[0] = 2;
            pp->width[1] = w / 2 + w % 2;
            pp->height[1] = h / 2 + h % 2;
            pp->bytesPerPix[1] = 4;
            break;
        default:
            return -1;
    }
    uint32_t off = 0;
    for (uint32_t i = 0; i < pp->num_planes; i++) {
        uint64_t row = (uint64_t)pp->width[i] * pp->bytesPerPix[i];
        if (row > UINT32_MAX - (align > 1 ? align - 1 : 0))
            return -1;
        pp->pitch[i] = align_up((uint32_t)row, align);
        if ((uint64_t)pp->pitch[i] * pp->height[i] > UINT32_MAX - off)
            return -1;
        pp->offset[i] = off;
        pp->psize[i] = pp->pitch[i] * pp->height[i];
        off += pp->psize[i];
    }
    return 0;
}

#ifdef MAINSTREAM_HAVE_VA
NvVaFormat nvbuf_to_va_format(NvBufSurfaceColorFormat fmt)
{
    switch (fmt) {
        case NVBUF_COLOR_FORMAT_NV12:
        case NVBUF_COLOR_FORMAT_NV12_ER:
        case NVBUF_COLOR_FORMAT_NV12_709:
        case NVBUF_COLOR_FORMAT_NV12_709_ER:
            return NV_VA_FORMAT_NV12;
        case NVBUF_COLOR_FORMAT_YUV420:
        case NVBUF_COLOR_FORMAT_YUV420_ER:
            return NV_VA_FORMAT_I420;
        case NVBUF_COLOR_FORMAT_RGBA:
            return NV_VA_FORMAT_RGBA;
        case NVBUF_COLOR_FORMAT_BGRA:
        case NVBUF_COLOR_FORMAT_BGRx:
            return NV_VA_FORMAT_BGRA;
        case NVBUF_COLOR_FORMAT_RGB:
            return NV_VA_FORMAT_RGB;
        case NVBUF_COLOR_FORMAT_BGR:
            return NV_VA_FORMAT_BGR;
        case NVBUF_COLOR_FORMAT_GRAY8:
            return NV_VA_FORMAT_GRAY8;
        case NVBUF_COLOR_FORMAT_NV12_10LE:
            return NV_VA_FORMAT_P010;
        default:
            return (NvVaFormat)(-1);
    }
}
#endif

uint32_t nvbuf_surface_live_count(void)
{
    pthread_mutex_lock(&g_mu);
    uint32_t count = g_live_count;
    pthread_mutex_unlock(&g_mu);
    return count;
}

static void live_add(NvBufBatch *b)
{
    pthread_mutex_lock(&g_mu);
    b->next = g_live;
    b->prev = NULL;
    if (g_live)
        g_live->prev = b;
    g_live = b;
    g_live_count++;
    g_create_count++;
    if (getenv("MAINSTREAM_DEBUG_SURFACE_LIVE") && g_create_count % 100 == 0)
        fprintf(stderr, "SURFACE_LIVE count=%u created=%u\n", g_live_count, g_create_count);
    pthread_mutex_unlock(&g_mu);
}

static void live_del(NvBufBatch *b)
{
    pthread_mutex_lock(&g_mu);
    if (b->prev)
        b->prev->next = b->next;
    else if (g_live == b)
        g_live = b->next;
    else {
        /* Construction can fail before the batch joins the registry. */
        pthread_mutex_unlock(&g_mu);
        return;
    }
    if (b->next)
        b->next->prev = b->prev;
    g_live_count--;
    pthread_mutex_unlock(&g_mu);
}

/* MAINSTREAM_CPU_NVMM_ALIAS=1 opts a host without a HIP device into CUDA_*
 * surfaces held in host memory, so applications that expect device batches can
 * run on the CPU. Without it, and for every other HIP failure, creation fails. */
static bool use_host_alias(const NvBufSurfaceCreateParams *params)
{
    const char *value = getenv("MAINSTREAM_CPU_NVMM_ALIAS");
    if (!params || !value || strcmp(value, "1") != 0)
        return false;
    switch (params->memType) {
        case NVBUF_MEM_DEFAULT:
        case NVBUF_MEM_CUDA_DEVICE:
        case NVBUF_MEM_CUDA_PINNED:
        case NVBUF_MEM_CUDA_UNIFIED:
            break;
        default:
            return false;
    }
#ifdef MAINSTREAM_HAVE_HIP
    int current;
    return hipGetDevice(&current) == hipErrorNoDevice;
#else
    return true;
#endif
}

int nvbuf_surface_host_alias_internal(NvBufSurface *surf)
{
    const NvBufBatch *b = nvbuf_batch_from_pub(surf);
    return b && b->host_alias;
}

static int memtype_supported(NvBufSurfaceMemType t)
{
    switch (t) {
        case NVBUF_MEM_DEFAULT:
        case NVBUF_MEM_CUDA_DEVICE:
#ifdef MAINSTREAM_HAVE_HIP
            return 1;
#else
            return nvbuf_va_available();
#endif
        case NVBUF_MEM_CUDA_PINNED:
        case NVBUF_MEM_CUDA_UNIFIED:
#ifdef MAINSTREAM_HAVE_HIP
            return 1;
#else
            return 0;
#endif
        case NVBUF_MEM_SYSTEM:
            return 1;
        default:
            return 0;
    }
}

static NvBufSurfaceMemType resolve_memtype(NvBufSurfaceMemType t)
{
    if (t == NVBUF_MEM_DEFAULT)
        return NVBUF_MEM_CUDA_DEVICE;
    return t;
}

static int fill_params(NvBufSurfaceParams *sp, const NvBufSurfaceCreateParams *p,
                       const NvBufSurfacePlaneParams *pp, void *data, uint32_t total, uint64_t fd)
{
    memset(sp, 0, sizeof(*sp));
    sp->width = p->width;
    sp->height = p->height;
    sp->pitch = pp->pitch[0];
    sp->colorFormat = p->colorFormat;
    sp->layout = NVBUF_LAYOUT_PITCH;
    sp->bufferDesc = fd;
    sp->dataSize = total;
    sp->dataPtr = data;
    sp->planeParams = *pp;
    return 0;
}

static int alloc_linear_item(NvBufItem *it, NvBufSurfaceParams *sp, NvBufSurfaceCreateParams *p,
                             uint32_t align, uint32_t count, bool host_alias)
{
    NvBufSurfacePlaneParams pp;
    uint32_t total;
    if (p->size) {
        memset(&pp, 0, sizeof(pp));
        pp.num_planes = 1;
        pp.width[0] = p->size;
        pp.height[0] = 1;
        pp.bytesPerPix[0] = 1;
        pp.pitch[0] = p->size;
        pp.psize[0] = p->size;
        total = p->size;
        p->width = p->size;
        p->height = 1;
        p->colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    }
    else {
        (void)nvbuf_format_planes(p->colorFormat, p->width, p->height, align, &pp);
        total = 0;
        for (uint32_t i = 0; i < pp.num_planes; i++)
            total += pp.psize[i];
    }
    size_t bytes = (size_t)total * count;
    void *mem = NULL;
#ifdef MAINSTREAM_HAVE_HIP
    int saved = 0;
    if (p->memType != NVBUF_MEM_SYSTEM && !host_alias) {
        if (hipGetDevice(&saved) != hipSuccess || hipSetDevice((int)p->gpuId) != hipSuccess)
            return -1;
        hipError_t rc;
        if (p->memType == NVBUF_MEM_CUDA_UNIFIED)
            rc = hipMallocManaged(&mem, bytes, hipMemAttachGlobal);
        else if (p->memType == NVBUF_MEM_CUDA_DEVICE)
            rc = hipMalloc(&mem, bytes);
        else {
            rc = posix_memalign(&mem, 64, bytes) == 0
                     ? hipHostRegister(mem, bytes, hipHostRegisterDefault)
                     : hipErrorOutOfMemory;
            if (rc != hipSuccess) {
                free(mem);
                mem = NULL;
            }
        }
        (void)hipSetDevice(saved);
        if (rc != hipSuccess)
            return -1;
        it->hip_registered = p->memType == NVBUF_MEM_CUDA_PINNED;
        it->hip_allocated = !it->hip_registered;
        it->device_only = p->memType == NVBUF_MEM_CUDA_DEVICE;
    }
    else
#else
    (void)host_alias;
#endif
        if (posix_memalign(&mem, 64, bytes) != 0)
        return -1;
    if (!it->device_only)
        memset(mem, 0, bytes);
    it->sys = mem;
    it->sys_size = bytes;
    fill_params(sp, p, &pp, mem, total, 0);
    return 0;
}

#ifdef MAINSTREAM_HAVE_VA
static int alloc_va_item(NvBufBatch *b, NvBufItem *it, NvBufSurfaceParams *sp,
                         NvBufSurfaceCreateParams *p)
{
    if (!b->va_backend) {
        if (nv_va_backend_create(p->gpuId, NULL, &b->va_backend) != NV_VA_OK)
            return -1;
    }
    NvVaFormat vf = nvbuf_to_va_format(p->colorFormat);
    if (nv_va_surface_alloc(b->va_backend, p->width, p->height, vf, &it->va) != NV_VA_OK)
        return -1;
    NvVaSurfaceDesc d;
    memset(&d, 0, sizeof(d));
    if (nv_va_surface_desc(it->va, &d) != NV_VA_OK)
        return -1;
    NvBufSurfacePlaneParams pp;
    if (nvbuf_format_planes(p->colorFormat, d.width, d.height, 1, &pp) != 0 ||
        d.plane_count != pp.num_planes)
        return -1;
    uint32_t total = 0;
    for (uint32_t i = 0; i < d.plane_count; i++) {
        /* The seam size is the DMABUF object extent, not this plane's size.
         * Several planes can share an object; never count it once per plane. */
        uint64_t size = (uint64_t)d.planes[i].pitch * pp.height[i];
        if (d.planes[i].pitch < pp.pitch[i] || size > UINT32_MAX ||
            (uint64_t)d.planes[i].offset + size > d.planes[i].size)
            return -1;
        pp.pitch[i] = d.planes[i].pitch;
        pp.offset[i] = d.planes[i].offset;
        pp.psize[i] = (uint32_t)size;
        int shared = 0;
        for (uint32_t j = 0; j < i; j++)
            if (d.planes[j].dmabuf_fd == d.planes[i].dmabuf_fd)
                shared = 1;
        if (!shared) {
            if (d.planes[i].size > UINT32_MAX - total)
                return -1;
            total += (uint32_t)d.planes[i].size;
        }
    }
    void *device = NULL;
    if (nv_va_surface_hip_acquire(it->va, &device, 0) != NV_VA_OK)
        return -1;
    fill_params(sp, p, &pp, device, total,
                (uint64_t)(d.planes[0].dmabuf_fd >= 0 ? d.planes[0].dmabuf_fd : 0));
    return 0;
}
#endif

static int create_batch(NvBufSurface **out, uint32_t batchSize,
                        const NvBufSurfaceCreateParams *input, uint32_t align, bool host_alias)
{
    if (!out || !input || batchSize == 0)
        return -1;
    NvBufSurfaceCreateParams local = *input;
    NvBufSurfaceCreateParams *params = &local;
    NvBufSurfaceMemType mt = resolve_memtype(params->memType);
    params->memType = mt;
    if (!host_alias && !memtype_supported(params->memType))
        return -1;
    if (!params->size && params->layout != NVBUF_LAYOUT_PITCH)
        return -1;
    if (!params->size) {
        NvBufSurfacePlaneParams checked;
        if (nvbuf_format_planes(params->colorFormat, params->width, params->height, align,
                                &checked) != 0)
            return -1;
    }

    NvBufBatch *b = calloc(1, sizeof(*b));
    if (!b)
        return -1;
    init_owner(b);
    b->refs = 1;
    b->nitem = batchSize;
    b->host_alias = host_alias;
    b->items = calloc(batchSize, sizeof(NvBufItem));
    b->pub.surfaceList = calloc(batchSize, sizeof(NvBufSurfaceParams));
    if (!b->items || !b->pub.surfaceList) {
        free(b->items);
        free(b->pub.surfaceList);
        free(b);
        return -1;
    }
    b->pub.gpuId = params->gpuId;
    b->pub.batchSize = batchSize;
    /* nvbufsurface.h: numFilled is "Initialized to zero when an instance of
     * the structure is created"; producers set it as they fill slots. */
    b->pub.numFilled = 0;
    b->pub.isContiguous = params->isContiguous;
    b->pub.memType = mt;
    b->pub.isImportedBuf = false;

    /* VA supplies shareable DMABUF images. Raw buffers and caller-mandated
     * contiguous/unpadded storage need HIP's linear allocator instead. */
    int linear = host_alias || mt != NVBUF_MEM_CUDA_DEVICE || params->size ||
                 params->isContiguous || align == 2;
#ifdef MAINSTREAM_HAVE_VA
    /* VA RGBX/BGRX are four-byte formats, never packed RGB/BGR. Formats
     * without an exact seam representation use native HIP storage. */
    if (params->colorFormat == NVBUF_COLOR_FORMAT_RGB ||
        params->colorFormat == NVBUF_COLOR_FORMAT_BGR ||
        (int)nvbuf_to_va_format(params->colorFormat) < 0)
        linear = 1;
#else
    linear = 1;
#endif
    for (uint32_t i = 0; i < batchSize; i++) {
        int rc;
        if (linear && params->isContiguous && i > 0) {
            b->pub.surfaceList[i] = b->pub.surfaceList[0];
            b->items[i].sys =
                (uint8_t *)b->items[0].sys + (size_t)i * b->pub.surfaceList[0].dataSize;
            b->items[i].sys_size = b->pub.surfaceList[0].dataSize;
            b->items[i].borrowed = true;
            b->items[i].device_only = b->items[0].device_only;
            b->pub.surfaceList[i].dataPtr = b->items[i].sys;
            rc = 0;
        }
        else if (linear) {
            rc = alloc_linear_item(&b->items[i], &b->pub.surfaceList[i], params, align,
                                   params->isContiguous ? batchSize : 1, host_alias);
#ifdef MAINSTREAM_HAVE_VA
        }
        else {
            rc = alloc_va_item(b, &b->items[i], &b->pub.surfaceList[i], params);
#else
        }
        else {
            rc = -1;
#endif
        }
        if (rc != 0) {
            NvBufSurfaceDestroy(&b->pub);
            return -1;
        }
    }
    live_add(b);
    *out = &b->pub;
    return 0;
}

static int create_on_device(NvBufSurface **surf, uint32_t batchSize,
                            const NvBufSurfaceCreateParams *params, uint32_t align)
{
    bool host_alias = use_host_alias(params);
#ifdef MAINSTREAM_HAVE_HIP
    int saved = 0;
    int select = !host_alias && params && params->memType != NVBUF_MEM_SYSTEM &&
                 memtype_supported(params->memType);
    if (select && (params->gpuId > INT_MAX || hipGetDevice(&saved) != hipSuccess ||
                   hipSetDevice((int)params->gpuId) != hipSuccess))
        return -1;
#endif
    int rc = create_batch(surf, batchSize, params, align, host_alias);
#ifdef MAINSTREAM_HAVE_HIP
    if (select)
        (void)hipSetDevice(saved);
#endif
    return rc;
}

int NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize, NvBufSurfaceCreateParams *params)
{
    return create_on_device(surf, batchSize, params, 64);
}

int NvBufSurfaceAllocate(NvBufSurface **surf, uint32_t batchSize,
                         NvBufSurfaceAllocateParams *paramsext)
{
    if (!surf || !paramsext ||
        (paramsext->displayscanformat != NVBUF_DISPLAYSCANFORMAT_PROGRESSIVE &&
         paramsext->displayscanformat != NVBUF_DISPLAYSCANFORMAT_INTERLACED))
        return -1;
    NvBufSurface *allocated = NULL;
    if (create_on_device(&allocated, batchSize, &paramsext->params,
                         paramsext->disablePitchPadding ? 2 : 64) != 0)
        return -1;
    for (uint32_t i = 0; i < batchSize; i++) {
        NvBufSurfaceParams *sp = &allocated->surfaceList[i];
        sp->paramex = calloc(1, sizeof(*sp->paramex));
        if (!sp->paramex) {
            NvBufSurfaceDestroy(allocated);
            return -1;
        }
        for (uint32_t p = 0; p < sp->planeParams.num_planes; p++) {
            sp->paramex->planeParamsex.scanformat[p] = paramsext->displayscanformat;
            if (paramsext->displayscanformat == NVBUF_DISPLAYSCANFORMAT_INTERLACED)
                sp->paramex->planeParamsex.secondfieldoffset[p] = sp->planeParams.pitch[p];
        }
    }
    *surf = allocated;
    return 0;
}

int NvBufSurfaceDestroy(NvBufSurface *surf)
{
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b)
        return -1;
    return b->owner_destroy(surf);
}

static int destroy_owned(NvBufSurface *surf)
{
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (__atomic_fetch_sub(&b->refs, 1, __ATOMIC_ACQ_REL) != 1)
        return 0;
#ifdef MAINSTREAM_HAVE_HIP
    int original = 0;
    int selected = !b->host_alias && surf->memType != NVBUF_MEM_SYSTEM &&
                   hipGetDevice(&original) == hipSuccess;
    if (selected)
        (void)hipSetDevice((int)surf->gpuId);
#endif
    live_del(b);
#ifdef MAINSTREAM_HAVE_EGL
    (void)NvBufSurfaceUnMapEglImage(surf, -1);
#endif
    for (uint32_t i = 0; i < b->nitem; i++) {
        NvBufItem *it = &b->items[i];
        for (uint32_t p = 0;
             p < surf->surfaceList[i].planeParams.num_planes && p < NVBUF_MAX_PLANES; p++) {
            while (it->cpu_plane_refs[p])
                (void)NvBufSurfaceUnMap(surf, (int)i, (int)p);
        }
    }
    for (uint32_t i = 0; i < b->nitem; i++) {
        NvBufItem *it = &b->items[i];
        free(b->pub.surfaceList[i].paramex);
#ifdef MAINSTREAM_HAVE_VA
        if (it->va)
            nv_va_surface_unref(it->va);
#endif
        for (uint32_t p = 0; p < NVBUF_MAX_PLANES; p++)
            free(it->cpu_shadow[p]);
        if (it->borrowed)
            continue;
#ifdef MAINSTREAM_HAVE_HIP
        if (it->hip_registered)
            (void)hipHostUnregister(it->sys);
        if (it->hip_allocated) {
            int saved = 0;
            (void)hipGetDevice(&saved);
            (void)hipSetDevice((int)surf->gpuId);
            (void)hipFree(it->sys);
            (void)hipSetDevice(saved);
            continue;
        }
#endif
        if (it->imported_mmap) {
            munmap(it->sys, it->sys_size);
            close(it->imported_fd);
        }
        else
            free(it->sys);
    }
#ifdef MAINSTREAM_HAVE_VA
    if (b->va_backend)
        nv_va_backend_destroy(b->va_backend);
#endif
    free(b->pub.surfaceList);
    free(b->items);
    free(b);
#ifdef MAINSTREAM_HAVE_HIP
    if (selected)
        (void)hipSetDevice(original);
#endif
    return 0;
}

int NvBufferDestroy(NvBufSurface *surf)
{
    return NvBufSurfaceDestroy(surf);
}

static int imported_sync(int fd, int start)
{
#ifdef __linux__
    struct dma_buf_sync sync = {
        .flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_RW,
    };
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) != 0 && errno != ENOTTY)
        return -1;
#else
    (void)fd;
    (void)start;
#endif
    return 0;
}

static int valid_index(const NvBufSurface *s, int index)
{
    /* mainstream patch (patches/savant-portable-binding.md): DeepStream also passes unbatched
     * surfaces as batch 0. */
    return s && s->surfaceList &&
           (index == -1 || (index >= 0 && (uint32_t)index < (s->batchSize ? s->batchSize : 1)));
}

static int valid_map_range(const NvBufSurface *surf, int index, int plane)
{
    if (!valid_index(surf, index) || plane < -1)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
    for (uint32_t i = lo; i < hi; i++) {
        uint32_t n = surf->surfaceList[i].planeParams.num_planes;
        if (n == 0 || n > NVBUF_MAX_PLANES || (plane >= 0 && (uint32_t)plane >= n))
            return -1;
    }
    return 0;
}

#ifdef MAINSTREAM_HAVE_HIP
static int sync_linear_hip(const NvBufSurface *surf)
{
    int previous;
    if (surf->gpuId > INT_MAX || hipGetDevice(&previous) != hipSuccess)
        return -1;
    if (previous != (int)surf->gpuId && hipSetDevice((int)surf->gpuId) != hipSuccess)
        return -1;
    hipError_t status = hipDeviceSynchronize();
    if (previous != (int)surf->gpuId && hipSetDevice(previous) != hipSuccess)
        return -1;
    return status == hipSuccess ? 0 : -1;
}
#endif

static int map_plane(NvBufItem *it, NvBufSurfaceParams *sp, uint32_t p,
                     NvBufSurfaceMemMapFlags type)
{
    if (it->cpu_mapped == INT_MAX || it->cpu_plane_refs[p] == UINT32_MAX)
        return -1;
    if (it->cpu_plane_refs[p]) {
        if (type != NVBUF_MAP_READ)
            it->cpu_shadow_flags[p] = NVBUF_MAP_READ_WRITE | CPU_SHADOW_PENDING;
        it->cpu_plane_refs[p]++;
        it->cpu_mapped++;
        return 0;
    }
#ifdef MAINSTREAM_HAVE_VA
    if (it->va) {
        void *addr = NULL;
        if (nv_va_surface_map_cpu(it->va, &addr, p) != NV_VA_OK)
            return -1;
        sp->mappedAddr.addr[p] = addr;
    }
    else
#endif
    {
        if (!it->sys || sp->planeParams.offset[p] >= it->sys_size)
            return -1;
        if (it->device_only) {
#ifdef MAINSTREAM_HAVE_HIP
            size_t bytes = sp->planeParams.psize[p];
            if (bytes > it->sys_size - sp->planeParams.offset[p])
                return -1;
            if (it->cpu_shadow_cap[p] < bytes) {
                void *shadow = realloc(it->cpu_shadow[p], bytes);
                if (!shadow)
                    return -1;
                it->cpu_shadow[p] = shadow;
                it->cpu_shadow_cap[p] = bytes;
            }
            if (type != NVBUF_MAP_WRITE &&
                hipMemcpy(it->cpu_shadow[p], (uint8_t *)it->sys + sp->planeParams.offset[p], bytes,
                          hipMemcpyDeviceToHost) != hipSuccess)
                return -1;
            it->cpu_shadow_flags[p] = type == NVBUF_MAP_READ ? type : type | CPU_SHADOW_PENDING;
            sp->mappedAddr.addr[p] = it->cpu_shadow[p];
#else
            (void)type;
            return -1;
#endif
        }
        else {
            if (it->imported_mmap && it->cpu_mapped == 0 && imported_sync(it->imported_fd, 1) != 0)
                return -1;
            sp->mappedAddr.addr[p] = (uint8_t *)it->sys + sp->planeParams.offset[p];
        }
    }
    it->cpu_plane_refs[p] = 1;
    it->cpu_mapped++;
    return 0;
}

static int unmap_plane(NvBufItem *it, NvBufSurfaceParams *sp, uint32_t p, bool commit)
{
    it->cpu_plane_refs[p]--;
    it->cpu_mapped--;
    if (it->cpu_plane_refs[p])
        return 0;
#ifdef MAINSTREAM_HAVE_VA
    if (it->va) {
        int rc = nv_va_surface_unmap_cpu(it->va, sp->mappedAddr.addr[p]) == NV_VA_OK ? 0 : -1;
        sp->mappedAddr.addr[p] = NULL;
        return rc;
    }
#endif
    int rc = 0;
#ifdef MAINSTREAM_HAVE_HIP
    if (commit && it->device_only && (it->cpu_shadow_flags[p] & CPU_SHADOW_PENDING)) {
        size_t bytes = sp->planeParams.psize[p];
        if (hipMemcpy((uint8_t *)it->sys + sp->planeParams.offset[p], it->cpu_shadow[p], bytes,
                      hipMemcpyHostToDevice) != hipSuccess)
            rc = -1;
    }
    it->cpu_shadow_flags[p] = 0;
#else
    (void)commit;
#endif
    if (it->imported_mmap && it->cpu_mapped == 0)
        rc = imported_sync(it->imported_fd, 0);
    sp->mappedAddr.addr[p] = NULL;
    return rc;
}

int NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (valid_map_range(surf, index, plane) != 0 ||
        (type != NVBUF_MAP_READ && type != NVBUF_MAP_WRITE && type != NVBUF_MAP_READ_WRITE))
        return -1;
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
    uint32_t previous_one[NVBUF_MAX_PLANES];
    uint32_t *previous_flags = previous_one;
    if (hi - lo > 1) {
        previous_flags = calloc((size_t)(hi - lo) * NVBUF_MAX_PLANES, sizeof(*previous_flags));
        if (!previous_flags)
            return -1;
    }
    for (uint32_t i = lo; i < hi; i++) {
        NvBufSurfaceParams *sp = &surf->surfaceList[i];
        NvBufItem *it = &b->items[i];
        uint32_t plo = (plane == -1) ? 0 : (uint32_t)plane;
        uint32_t phi = (plane == -1) ? sp->planeParams.num_planes : (uint32_t)plane + 1;
        uint32_t *previous = previous_flags + (size_t)(i - lo) * NVBUF_MAX_PLANES;
        for (uint32_t p = plo; p < phi; p++)
            previous[p] = it->cpu_shadow_flags[p];
        for (uint32_t p = plo; p < phi; p++) {
            if (map_plane(it, sp, p, type) != 0) {
                for (uint32_t q = plo; q < p; q++) {
                    (void)unmap_plane(it, sp, q, false);
                    it->cpu_shadow_flags[q] = previous[q];
                }
                for (uint32_t j = lo; j < i; j++) {
                    NvBufSurfaceParams *prev = &surf->surfaceList[j];
                    uint32_t *saved = previous_flags + (size_t)(j - lo) * NVBUF_MAX_PLANES;
                    uint32_t first = (plane == -1) ? 0 : (uint32_t)plane;
                    uint32_t last = (plane == -1) ? prev->planeParams.num_planes : first + 1;
                    for (uint32_t q = first; q < last; q++) {
                        (void)unmap_plane(&b->items[j], prev, q, false);
                        b->items[j].cpu_shadow_flags[q] = saved[q];
                    }
                }
                if (previous_flags != previous_one)
                    free(previous_flags);
                return -1;
            }
        }
    }
    if (previous_flags != previous_one)
        free(previous_flags);
    return 0;
}

int NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane)
{
    if (valid_map_range(surf, index, plane) != 0)
        return -1;
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
    int any = 0;
    int failed = 0;
    for (uint32_t i = lo; i < hi; i++) {
        NvBufSurfaceParams *sp = &surf->surfaceList[i];
        NvBufItem *it = &b->items[i];
        uint32_t plo = (plane == -1) ? 0 : (uint32_t)plane;
        uint32_t phi = (plane == -1) ? sp->planeParams.num_planes : (uint32_t)plane + 1;
        for (uint32_t p = plo; p < phi; p++) {
            if (it->cpu_plane_refs[p]) {
                any = 1;
                if (unmap_plane(it, sp, p, true) != 0)
                    failed = 1;
            }
        }
    }
    return any && !failed ? 0 : -1;
}

int NvBufSurfaceCopy(NvBufSurface *srcSurf, NvBufSurface *dstSurf)
{
    if (!srcSurf || !dstSurf || srcSurf->batchSize != dstSurf->batchSize)
        return -1;
    const int src_device =
        srcSurf->memType == NVBUF_MEM_CUDA_DEVICE && !nvbuf_surface_host_alias_internal(srcSurf);
    const int dst_device =
        dstSurf->memType == NVBUF_MEM_CUDA_DEVICE && !nvbuf_surface_host_alias_internal(dstSurf);
#ifndef MAINSTREAM_HAVE_HIP
    if (src_device || dst_device)
        return -1;
#else
    if (src_device && dst_device && srcSurf->gpuId != dstSurf->gpuId)
        return -1;
#endif

    /* Validate the entire batch before changing any destination pixels. Pitch
     * may differ between VA and host memory; the logical plane shape may not. */
    for (uint32_t i = 0; i < srcSurf->batchSize; i++) {
        const NvBufSurfaceParams *a = &srcSurf->surfaceList[i];
        const NvBufSurfaceParams *b = &dstSurf->surfaceList[i];
        const NvBufSurfacePlaneParams *ap = &a->planeParams;
        const NvBufSurfacePlaneParams *bp = &b->planeParams;
        if (a->width != b->width || a->height != b->height || a->colorFormat != b->colorFormat ||
            a->layout != NVBUF_LAYOUT_PITCH || b->layout != NVBUF_LAYOUT_PITCH ||
            ap->num_planes == 0 || ap->num_planes != bp->num_planes ||
            ap->num_planes > NVBUF_MAX_PLANES)
            return -1;
        for (uint32_t p = 0; p < ap->num_planes; p++) {
            uint64_t bytes = (uint64_t)ap->width[p] * ap->bytesPerPix[p];
            if (ap->width[p] != bp->width[p] || ap->height[p] != bp->height[p] ||
                ap->bytesPerPix[p] != bp->bytesPerPix[p] || bytes == 0 || bytes > ap->pitch[p] ||
                bytes > bp->pitch[p])
                return -1;
        }
    }

    for (uint32_t i = 0; i < srcSurf->batchSize; i++) {
        NvBufSurfaceParams *a = &srcSurf->surfaceList[i];
        NvBufSurfaceParams *b = &dstSurf->surfaceList[i];
        int src_mapped = 0, dst_mapped = 0;
        int rc = -1;
        if (!src_device) {
            if (NvBufSurfaceMap(srcSurf, (int)i, -1, NVBUF_MAP_READ) != 0)
                return -1;
            src_mapped = 1;
        }
        if (!dst_device) {
            if (NvBufSurfaceMap(dstSurf, (int)i, -1, NVBUF_MAP_WRITE) != 0)
                goto copy_done;
            dst_mapped = 1;
        }
#ifdef MAINSTREAM_HAVE_HIP
        if (src_device && hipSetDevice((int)srcSurf->gpuId) != hipSuccess)
            goto copy_done;
        if (dst_device && hipSetDevice((int)dstSurf->gpuId) != hipSuccess)
            goto copy_done;
#endif
        for (uint32_t p = 0; p < a->planeParams.num_planes; p++) {
            const uint32_t bytes = a->planeParams.width[p] * a->planeParams.bytesPerPix[p];
            const uint32_t rows = a->planeParams.height[p];
            void *src = a->mappedAddr.addr[p];
            void *dst = b->mappedAddr.addr[p];
            if (src_device) {
#ifdef MAINSTREAM_HAVE_VA
                NvBufBatch *sb = nvbuf_batch_from_pub(srcSurf);
                if (sb && sb->items[i].va) {
                    if (nv_va_surface_hip_acquire(sb->items[i].va, &src, p) != NV_VA_OK)
                        goto copy_done;
                }
                else
#endif
                {
                    if (!a->dataPtr)
                        goto copy_done;
                    src = (uint8_t *)a->dataPtr + a->planeParams.offset[p];
                }
            }
            if (dst_device) {
#ifdef MAINSTREAM_HAVE_VA
                NvBufBatch *db = nvbuf_batch_from_pub(dstSurf);
                if (db && db->items[i].va) {
                    if (nv_va_surface_hip_acquire(db->items[i].va, &dst, p) != NV_VA_OK)
                        goto copy_done;
                }
                else
#endif
                {
                    if (!b->dataPtr)
                        goto copy_done;
                    dst = (uint8_t *)b->dataPtr + b->planeParams.offset[p];
                }
            }
            if (!src || !dst)
                goto copy_done;
            for (uint32_t y = 0; y < rows; y++) {
                uint8_t *drow = (uint8_t *)dst + (size_t)y * b->planeParams.pitch[p];
                const uint8_t *srow = (const uint8_t *)src + (size_t)y * a->planeParams.pitch[p];
#ifdef MAINSTREAM_HAVE_HIP
                if (src_device || dst_device) {
                    hipMemcpyKind kind =
                        src_device ? (dst_device ? hipMemcpyDeviceToDevice : hipMemcpyDeviceToHost)
                                   : hipMemcpyHostToDevice;
                    if (hipMemcpy(drow, srow, bytes, kind) != hipSuccess)
                        goto copy_done;
                    continue;
                }
#endif
                memcpy(drow, srow, bytes);
            }
        }
        rc = 0;
    copy_done:
        if (src_mapped && NvBufSurfaceUnMap(srcSurf, (int)i, -1) != 0)
            rc = -1;
        if (dst_mapped && NvBufSurfaceUnMap(dstSurf, (int)i, -1) != 0)
            rc = -1;
        if (rc != 0)
            return -1;
    }
    return 0;
}

int NvBufSurface2Raw(NvBufSurface *Surf, unsigned int index, unsigned int plane,
                     unsigned int out_width, unsigned int out_height, unsigned char *ptr)
{
    if (!Surf || !ptr || index >= Surf->batchSize)
        return -1;
    NvBufSurfaceParams *sp = &Surf->surfaceList[index];
    if (plane >= sp->planeParams.num_planes)
        return -1;
    int mapped = (sp->mappedAddr.addr[plane] != NULL);
    if (!mapped && NvBufSurfaceMap(Surf, (int)index, (int)plane, NVBUF_MAP_READ) != 0)
        return -1;
    uint32_t bpp = sp->planeParams.bytesPerPix[plane];
    uint32_t w =
        out_width < sp->planeParams.width[plane] ? out_width : sp->planeParams.width[plane];
    uint32_t h =
        out_height < sp->planeParams.height[plane] ? out_height : sp->planeParams.height[plane];
    uint8_t *src = (uint8_t *)sp->mappedAddr.addr[plane];
    for (uint32_t y = 0; y < h; y++)
        memcpy(ptr + y * out_width * bpp, src + y * sp->planeParams.pitch[plane], w * bpp);
    if (!mapped)
        NvBufSurfaceUnMap(Surf, (int)index, (int)plane);
    return 0;
}

int Raw2NvBufSurface(unsigned char *ptr, unsigned int index, unsigned int plane,
                     unsigned int in_width, unsigned int in_height, NvBufSurface *Surf)
{
    if (!Surf || !ptr || index >= Surf->batchSize)
        return -1;
    NvBufSurfaceParams *sp = &Surf->surfaceList[index];
    if (plane >= sp->planeParams.num_planes)
        return -1;
    if (NvBufSurfaceMap(Surf, (int)index, (int)plane, NVBUF_MAP_WRITE) != 0)
        return -1;
    uint32_t bpp = sp->planeParams.bytesPerPix[plane];
    uint32_t w = in_width < sp->planeParams.width[plane] ? in_width : sp->planeParams.width[plane];
    uint32_t h =
        in_height < sp->planeParams.height[plane] ? in_height : sp->planeParams.height[plane];
    uint8_t *dst = (uint8_t *)sp->mappedAddr.addr[plane];
    for (uint32_t y = 0; y < h; y++)
        memcpy(dst + y * sp->planeParams.pitch[plane], ptr + y * in_width * bpp, w * bpp);
    return NvBufSurfaceUnMap(Surf, (int)index, (int)plane);
}

int NvBufSurfaceSyncForCpu(NvBufSurface *surf, int index, int plane)
{
    if (valid_map_range(surf, index, plane) != 0)
        return -1;
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
#ifdef MAINSTREAM_HAVE_HIP
    if (surf->memType != NVBUF_MEM_SYSTEM && !b->host_alias) {
#ifdef MAINSTREAM_HAVE_VA
        if (!b->items[lo].va && sync_linear_hip(surf) != 0)
            return -1;
#else
        if (sync_linear_hip(surf) != 0)
            return -1;
#endif
    }
#endif
    for (uint32_t i = lo; i < hi; i++) {
#ifdef MAINSTREAM_HAVE_HIP
        if (b->items[i].device_only) {
            NvBufSurfaceParams *sp = &surf->surfaceList[i];
            for (uint32_t p = 0; p < sp->planeParams.num_planes; p++) {
                if ((plane >= 0 && (uint32_t)plane != p) || !b->items[i].cpu_plane_refs[p])
                    continue;
                size_t bytes = sp->planeParams.psize[p];
                if (hipMemcpy(b->items[i].cpu_shadow[p],
                              (uint8_t *)b->items[i].sys + sp->planeParams.offset[p], bytes,
                              hipMemcpyDeviceToHost) != hipSuccess)
                    return -1;
                if (CPU_SHADOW_MODE(b->items[i].cpu_shadow_flags[p]) == NVBUF_MAP_READ)
                    b->items[i].cpu_shadow_flags[p] &= ~CPU_SHADOW_PENDING;
                else
                    b->items[i].cpu_shadow_flags[p] |= CPU_SHADOW_PENDING;
            }
        }
#endif
#ifdef MAINSTREAM_HAVE_VA
        if (b->items[i].va) {
            if (nv_va_surface_sync_for_cpu(b->items[i].va) != NV_VA_OK)
                return -1;
        }
#endif
        if (b->items[i].imported_mmap && imported_sync(b->items[i].imported_fd, 1) != 0)
            return -1;
    }
    return 0;
}

int NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane)
{
    if (valid_map_range(surf, index, plane) != 0)
        return -1;
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
#ifdef MAINSTREAM_HAVE_HIP
    if (surf->memType != NVBUF_MEM_SYSTEM && !b->host_alias) {
#ifdef MAINSTREAM_HAVE_VA
        if (!b->items[lo].va && sync_linear_hip(surf) != 0)
            return -1;
#else
        if (sync_linear_hip(surf) != 0)
            return -1;
#endif
    }
#endif
    for (uint32_t i = lo; i < hi; i++) {
#ifdef MAINSTREAM_HAVE_HIP
        if (b->items[i].device_only) {
            NvBufSurfaceParams *sp = &surf->surfaceList[i];
            for (uint32_t p = 0; p < sp->planeParams.num_planes; p++) {
                if ((plane >= 0 && (uint32_t)plane != p) || !b->items[i].cpu_plane_refs[p] ||
                    CPU_SHADOW_MODE(b->items[i].cpu_shadow_flags[p]) == NVBUF_MAP_READ)
                    continue;
                size_t bytes = sp->planeParams.psize[p];
                if (hipMemcpy((uint8_t *)b->items[i].sys + sp->planeParams.offset[p],
                              b->items[i].cpu_shadow[p], bytes,
                              hipMemcpyHostToDevice) != hipSuccess)
                    return -1;
                b->items[i].cpu_shadow_flags[p] &= ~CPU_SHADOW_PENDING;
            }
        }
#endif
#ifdef MAINSTREAM_HAVE_VA
        if (b->items[i].va) {
            if (nv_va_surface_sync_for_device(b->items[i].va) != NV_VA_OK)
                return -1;
        }
#endif
        if (b->items[i].imported_mmap && imported_sync(b->items[i].imported_fd, 0) != 0)
            return -1;
    }
    return 0;
}

int NvBufSurfaceFromFd(int dmabuf_fd, void **buffer)
{
    struct stat wanted;
    if (dmabuf_fd < 0 || !buffer)
        return -1;
    *buffer = NULL;
    if (fstat(dmabuf_fd, &wanted) != 0)
        return -1;
    pthread_mutex_lock(&g_mu);
    /* Prefer the exact owned descriptor when two wrappers share one object. */
    for (int exact = 1; exact >= 0; exact--) {
        for (NvBufBatch *b = g_live; b; b = b->next) {
            for (uint32_t i = 0; i < b->nitem; i++) {
                uint64_t desc = b->pub.surfaceList[i].bufferDesc;
                struct stat owned;
                if (desc == 0 || desc > INT_MAX || (exact && (int)desc != dmabuf_fd) ||
                    (!exact && (int)desc == dmabuf_fd) || fstat((int)desc, &owned) != 0)
                    continue;
                if (owned.st_dev == wanted.st_dev && owned.st_ino == wanted.st_ino) {
                    *buffer = &b->pub;
                    pthread_mutex_unlock(&g_mu);
                    return 0;
                }
            }
        }
    }
    pthread_mutex_unlock(&g_mu);
    return -1;
}

int NvBufSurfaceMemSet(NvBufSurface *surf, int index, int plane, uint8_t value)
{
    if (!valid_index(surf, index))
        return -1;
    if (NvBufSurfaceMap(surf, index, plane, NVBUF_MAP_WRITE) != 0)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
    for (uint32_t i = lo; i < hi; i++) {
        NvBufSurfaceParams *sp = &surf->surfaceList[i];
        uint32_t plo = (plane == -1) ? 0 : (uint32_t)plane;
        uint32_t phi = (plane == -1) ? sp->planeParams.num_planes : (uint32_t)plane + 1;
        for (uint32_t p = plo; p < phi; p++) {
            if (!sp->mappedAddr.addr[p])
                continue;
            memset(sp->mappedAddr.addr[p], value, sp->planeParams.psize[p]);
        }
    }
    NvBufSurfaceUnMap(surf, index, plane);
    return 0;
}

int NvBufSurfaceMapEglImage(NvBufSurface *surf, int index)
{
#ifdef MAINSTREAM_HAVE_EGL
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    return b && b->owner_egl_map ? b->owner_egl_map(surf, index) : -1;
#else
    (void)surf;
    (void)index;
    return -1;
#endif
}
int NvBufSurfaceUnMapEglImage(NvBufSurface *surf, int index)
{
#ifdef MAINSTREAM_HAVE_EGL
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    return b && b->owner_egl_unmap ? b->owner_egl_unmap(surf, index) : -1;
#else
    (void)surf;
    (void)index;
    return -1;
#endif
}
int NvBufSurfaceMapNvmmBuffer(NvBufSurface *surf, int index)
{
    return NvBufSurfaceMapCudaBuffer(surf, index);
}
int NvBufSurfaceUnMapNvmmBuffer(NvBufSurface *surf, int index)
{
    return NvBufSurfaceUnMapCudaBuffer(surf, index);
}

static int import_map_metadata(NvBufSurfaceParams *sp, const NvBufSurfaceMapParams *params)
{
    if (params->scanformat != NVBUF_DISPLAYSCANFORMAT_PROGRESSIVE &&
        params->scanformat != NVBUF_DISPLAYSCANFORMAT_INTERLACED)
        return -1;
    sp->paramex = calloc(1, sizeof(*sp->paramex));
    if (!sp->paramex)
        return -1;
    sp->paramex->chromaSubsampling = params->chromaSubsampling;
    for (uint32_t i = 0; i < params->num_planes; i++) {
        sp->paramex->planeParamsex.scanformat[i] = params->scanformat;
        sp->paramex->planeParamsex.secondfieldoffset[i] = params->planes[i].secondfieldoffset;
        sp->paramex->planeParamsex.blockheightlog2[i] = params->planes[i].blockheightlog2;
        sp->paramex->planeParamsex.flags[i] = params->planes[i].flags;
    }
    return 0;
}

#ifdef MAINSTREAM_HAVE_VA
static int import_device_dmabuf(NvBufSurface **out, const NvBufSurfaceMapParams *params,
                                const NvBufSurfacePlaneParams *expected, uint32_t object_size)
{
    NvVaFormat format = nvbuf_to_va_format(params->colorFormat);
    NvVaSurfaceDesc desc = {0};
    NvBufBatch *b;
    NvBufSurfaceParams *sp;

    if ((int)format < 0)
        return -1;
    desc.width = params->planes[0].width;
    desc.height = params->planes[0].height;
    desc.format = format;
    desc.plane_count = params->num_planes;
    desc.external = true;
    for (uint32_t i = 0; i < desc.plane_count; i++) {
        desc.planes[i].dmabuf_fd = -1;
        desc.planes[i].offset = params->planes[i].offset;
        desc.planes[i].pitch = params->planes[i].pitch;
        desc.planes[i].size = object_size;
    }

    b = calloc(1, sizeof(*b));
    if (!b)
        return -1;
    init_owner(b);
    b->refs = 1;
    b->items = calloc(1, sizeof(NvBufItem));
    b->pub.surfaceList = calloc(1, sizeof(NvBufSurfaceParams));
    if (!b->items || !b->pub.surfaceList)
        goto fail;
    if (nv_va_backend_create(params->gpuId, NULL, &b->va_backend) != NV_VA_OK)
        goto fail;
    if (nv_va_surface_from_dmabuf(b->va_backend, (int)params->fd, &desc, &b->items[0].va) !=
        NV_VA_OK)
        goto fail;

    b->nitem = 1;
    b->pub.gpuId = params->gpuId;
    b->pub.batchSize = 1;
    b->pub.numFilled = 1;
    b->pub.memType = NVBUF_MEM_CUDA_DEVICE;
    b->pub.isImportedBuf = true;
    sp = &b->pub.surfaceList[0];
    sp->width = desc.width;
    sp->height = desc.height;
    sp->pitch = params->planes[0].pitch;
    sp->colorFormat = params->colorFormat;
    sp->layout = NVBUF_LAYOUT_PITCH;
    sp->dataSize = object_size;
    sp->planeParams.num_planes = desc.plane_count;
    {
        NvVaSurfaceDesc owned;
        if (nv_va_surface_desc(b->items[0].va, &owned) != NV_VA_OK)
            goto fail;
        sp->bufferDesc = (uint64_t)owned.planes[0].dmabuf_fd;
    }
    for (uint32_t i = 0; i < desc.plane_count; i++) {
        const NvBufSurfaceMapPlaneParams *p = &params->planes[i];
        sp->planeParams.width[i] = p->width;
        sp->planeParams.height[i] = p->height;
        sp->planeParams.pitch[i] = p->pitch;
        sp->planeParams.offset[i] = p->offset;
        sp->planeParams.psize[i] = p->psize ? p->psize : p->pitch * p->height;
        sp->planeParams.bytesPerPix[i] = expected->bytesPerPix[i];
    }
    if (import_map_metadata(sp, params) != 0)
        goto fail;
    void *device = NULL;
    if (nv_va_surface_hip_acquire(b->items[0].va, &device, 0) != NV_VA_OK)
        goto fail;
    sp->dataPtr = device;
    live_add(b);
    *out = &b->pub;
    return 0;

fail:
    if (b->items && b->items[0].va)
        nv_va_surface_unref(b->items[0].va);
    if (b->va_backend)
        nv_va_backend_destroy(b->va_backend);
    if (b->pub.surfaceList)
        free(b->pub.surfaceList[0].paramex);
    free(b->pub.surfaceList);
    free(b->items);
    free(b);
    return -1;
}
#endif

int NvBufSurfaceImport(NvBufSurface **out_nvbuf_surf, const NvBufSurfaceMapParams *in_params)
{
    NvBufSurfacePlaneParams expected;
    NvBufBatch *b;
    NvBufSurfaceParams *sp;
    struct stat st;
    uint64_t size = 0;
    int fd;
    void *mem;

    if (!out_nvbuf_surf || !in_params)
        return -1;
    *out_nvbuf_surf = NULL;
    if (in_params->memType != NVBUF_MEM_SYSTEM && in_params->memType != NVBUF_MEM_CUDA_DEVICE &&
        in_params->memType != NVBUF_MEM_DEFAULT)
        return -1;
    if (in_params->fd > INT_MAX || in_params->num_planes == 0 ||
        in_params->num_planes > NVBUF_MAX_PLANES || in_params->layout != NVBUF_LAYOUT_PITCH ||
        in_params->planes[0].width == 0 || in_params->planes[0].height == 0 ||
        nvbuf_format_planes(in_params->colorFormat, in_params->planes[0].width,
                            in_params->planes[0].height, 1, &expected) != 0 ||
        expected.num_planes != in_params->num_planes)
        return -1;
    for (uint32_t i = 0; i < in_params->num_planes; i++) {
        const NvBufSurfaceMapPlaneParams *p = &in_params->planes[i];
        uint64_t row = (uint64_t)p->width * expected.bytesPerPix[i];
        uint64_t needed = (uint64_t)p->pitch * p->height;
        uint64_t plane_size = p->psize ? p->psize : needed;
        uint64_t end = (uint64_t)p->offset + plane_size;
        if (p->width != expected.width[i] || p->height != expected.height[i] || p->pitch < row ||
            plane_size < needed || end > UINT32_MAX)
            return -1;
        if (end > size)
            size = end;
    }
    if (in_params->totalSize && size > in_params->totalSize)
        return -1;
    if (in_params->totalSize)
        size = in_params->totalSize;
    if (size == 0 || fstat((int)in_params->fd, &st) != 0 || st.st_size < (off_t)size)
        return -1;
    if (in_params->memType != NVBUF_MEM_SYSTEM) {
#ifdef MAINSTREAM_HAVE_VA
#ifdef DMA_BUF_IOCTL_SYNC
        /* A regular file can back the host importer, but not a device surface. */
        struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        if (ioctl((int)in_params->fd, DMA_BUF_IOCTL_SYNC, &sync) != 0)
            return -1;
        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
        if (ioctl((int)in_params->fd, DMA_BUF_IOCTL_SYNC, &sync) != 0)
            return -1;
#else
        return -1;
#endif
        if (st.st_size > UINT32_MAX)
            return -1;
        return import_device_dmabuf(out_nvbuf_surf, in_params, &expected, (uint32_t)st.st_size);
#else
        return -1;
#endif
    }
    fd = fcntl((int)in_params->fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    mem = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return -1;
    }
    b = calloc(1, sizeof(*b));
    if (!b) {
        munmap(mem, (size_t)size);
        close(fd);
        return -1;
    }
    init_owner(b);
    b->refs = 1;
    b->items = calloc(1, sizeof(NvBufItem));
    b->pub.surfaceList = calloc(1, sizeof(NvBufSurfaceParams));
    if (!b->items || !b->pub.surfaceList) {
        free(b->items);
        free(b->pub.surfaceList);
        free(b);
        munmap(mem, (size_t)size);
        close(fd);
        return -1;
    }
    b->nitem = 1;
    b->items[0].sys = mem;
    b->items[0].sys_size = (size_t)size;
    b->items[0].imported_mmap = true;
    b->items[0].imported_fd = fd;
    b->pub.gpuId = in_params->gpuId;
    b->pub.batchSize = 1;
    b->pub.numFilled = 1;
    b->pub.memType = NVBUF_MEM_SYSTEM;
    b->pub.isImportedBuf = true;
    sp = &b->pub.surfaceList[0];
    sp->width = in_params->planes[0].width;
    sp->height = in_params->planes[0].height;
    sp->pitch = in_params->planes[0].pitch;
    sp->colorFormat = in_params->colorFormat;
    sp->layout = NVBUF_LAYOUT_PITCH;
    sp->bufferDesc = (uint64_t)fd;
    sp->dataSize = (uint32_t)size;
    sp->dataPtr = mem;
    sp->planeParams.num_planes = in_params->num_planes;
    for (uint32_t i = 0; i < in_params->num_planes; i++) {
        const NvBufSurfaceMapPlaneParams *p = &in_params->planes[i];
        sp->planeParams.width[i] = p->width;
        sp->planeParams.height[i] = p->height;
        sp->planeParams.pitch[i] = p->pitch;
        sp->planeParams.offset[i] = p->offset;
        sp->planeParams.psize[i] = p->psize ? p->psize : p->pitch * p->height;
        sp->planeParams.bytesPerPix[i] = expected.bytesPerPix[i];
    }
    if (import_map_metadata(sp, in_params) != 0) {
        NvBufSurfaceDestroy(&b->pub);
        return -1;
    }
    live_add(b);
    *out_nvbuf_surf = &b->pub;
    return 0;
}

int NvBufSurfaceGetMapParams(const NvBufSurface *surf, int index, NvBufSurfaceMapParams *params)
{
    if (!surf || !params || !surf->surfaceList || index < 0 || (uint32_t)index >= surf->batchSize)
        return -1;
    const NvBufSurfaceParams *sp = &surf->surfaceList[index];
    if (sp->planeParams.num_planes == 0 || sp->planeParams.num_planes > NVBUF_MAX_PLANES)
        return -1;
    memset(params, 0, sizeof(*params));
    params->num_planes = sp->planeParams.num_planes;
    params->gpuId = surf->gpuId;
    params->fd = sp->bufferDesc;
    params->totalSize = sp->dataSize;
    params->memType = surf->memType;
    params->layout = sp->layout;
    params->colorFormat = sp->colorFormat;
    if (sp->paramex) {
        params->scanformat = sp->paramex->planeParamsex.scanformat[0];
        params->chromaSubsampling = sp->paramex->chromaSubsampling;
    }
    for (uint32_t i = 0; i < sp->planeParams.num_planes; i++) {
        params->planes[i].width = sp->planeParams.width[i];
        params->planes[i].height = sp->planeParams.height[i];
        params->planes[i].pitch = sp->planeParams.pitch[i];
        params->planes[i].offset = sp->planeParams.offset[i];
        params->planes[i].psize = sp->planeParams.psize[i];
        if (sp->paramex) {
            params->planes[i].secondfieldoffset = sp->paramex->planeParamsex.secondfieldoffset[i];
            params->planes[i].blockheightlog2 = sp->paramex->planeParamsex.blockheightlog2[i];
            params->planes[i].flags = sp->paramex->planeParamsex.flags[i];
        }
    }
    return 0;
}

int NvBufSurfaceMapCudaBuffer(NvBufSurface *surf, int index)
{
    if (!valid_index(surf, index))
        return -1;
#ifdef MAINSTREAM_HAVE_HIP
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b || b->host_alias)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
    int need_device = surf->memType == NVBUF_MEM_CUDA_PINNED;
#ifdef MAINSTREAM_HAVE_VA
    for (uint32_t k = lo; k < hi; k++) {
        if (b->items[k].va) {
            need_device = 1;
            break;
        }
    }
#endif
    int caller_device = -1;
    int switched = 0;
    if (need_device) {
        if (surf->gpuId > INT_MAX || hipGetDevice(&caller_device) != hipSuccess)
            return -1;
        if (caller_device != (int)surf->gpuId) {
            if (hipSetDevice((int)surf->gpuId) != hipSuccess) {
                (void)hipSetDevice(caller_device);
                return -1;
            }
            switched = 1;
        }
    }
    uint32_t i = lo;
    for (; i < hi; i++) {
        NvBufItem *it = &b->items[i];
        void *ptr = NULL;
        if (it->dev_mapped == INT_MAX)
            break;
#ifdef MAINSTREAM_HAVE_VA
        if (it->va) {
            if (nv_va_surface_hip_acquire(it->va, &ptr, 0) != NV_VA_OK)
                break;
        }
        else {
#else
        {
#endif
            if (surf->memType == NVBUF_MEM_SYSTEM || !it->sys)
                break;
            if (surf->memType == NVBUF_MEM_CUDA_PINNED) {
                NvBufItem *owner = it->borrowed ? &b->items[0] : it;
                void *base = NULL;
                if (hipHostGetDevicePointer(&base, owner->sys, 0) != hipSuccess)
                    break;
                ptr = (uint8_t *)base + ((uint8_t *)it->sys - (uint8_t *)owner->sys);
            }
            else
                ptr = it->sys;
        }
        if (!ptr)
            break;
        surf->surfaceList[i].mappedAddr.cudaPtr = ptr;
        it->dev_mapped++;
    }
    if (i == hi && (!switched || hipSetDevice(caller_device) == hipSuccess))
        return 0;
    /* A batch acquire is all or nothing for the mappings established by this
     * call. Cached HIP imports remain owned by the surface until Destroy. */
    for (uint32_t j = lo; j < i; j++) {
        NvBufItem *it = &b->items[j];
        if (--it->dev_mapped == 0)
            surf->surfaceList[j].mappedAddr.cudaPtr = NULL;
    }
    if (switched)
        (void)hipSetDevice(caller_device);
    return -1;
#else
    return -1;
#endif
}

int NvBufSurfaceUnMapCudaBuffer(NvBufSurface *surf, int index)
{
    if (!valid_index(surf, index))
        return -1;
#ifdef MAINSTREAM_HAVE_HIP
    NvBufBatch *b = nvbuf_batch_from_pub(surf);
    if (!b)
        return -1;
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? surf->batchSize : (uint32_t)index + 1;
    for (uint32_t i = lo; i < hi; i++) {
        /* Allocation owns the cached HIP import until Destroy. A public
         * unmap must not invalidate the allocation's dataPtr. */
        if (b->items[i].dev_mapped > 0)
            b->items[i].dev_mapped--;
        if (b->items[i].dev_mapped == 0)
            surf->surfaceList[i].mappedAddr.cudaPtr = NULL;
    }
    return 0;
#else
    return -1;
#endif
}

int NvBufSurfaceGetDeviceInfo(NvBufSurfaceDeviceInfo *info)
{
    if (!info)
        return -1;
    memset(info, 0, sizeof(*info));
    info->driverType = NVBUF_DRIVER_TYPE_UNKNOWN;
    info->isVicPresent = false;
    info->isIntegratedGpu = false;
    info->platformType = NVBUF_PLATFORM_TYPE_UNKNOWN;
    return 0;
}

int NvBufSurfaceSyncGpuL2CacheForDevice(NvBufSurface *surf, int index,
                                        NvBufSurfaceGPUL2SyncParams *params)
{
    if (!valid_index(surf, index) || !params)
        return -1;
    return 0; /* documented AMD divergence: L2 model differs, no-op OK */
}
