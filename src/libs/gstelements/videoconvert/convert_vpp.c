/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * VA VPP path for nvvideoconvert (DESIGN.md §4: VPP first, host fallback).
 * cpu-ci has no libva: this file is only compiled when MAINSTREAM_HAVE_VA.
 */
#include "convert.h"
#include "../../surface/nvbufsurface_priv.h"

#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <va/va_vpp.h>
#include <drm_fourcc.h>

#ifdef MAINSTREAM_HAVE_GSTVA
#define GST_USE_UNSTABLE_API
#include <gst/va/gstva.h>
#endif

typedef struct {
    pthread_mutex_t lock;
    int drm_fd;
    VADisplay dpy;
    int ready; /* 0 unknown, 1 yes, -1 no */
    VAConfigID config;
    int have_config;
} VppState;

static VppState g_vpp = {.lock = PTHREAD_MUTEX_INITIALIZER, .drm_fd = -1};

static int fourcc_of(GstVideoFormat fmt)
{
    switch (fmt) {
        case GST_VIDEO_FORMAT_NV12:
            return VA_FOURCC_NV12;
        case GST_VIDEO_FORMAT_I420:
            return VA_FOURCC_I420;
        case GST_VIDEO_FORMAT_RGBA:
            return VA_FOURCC_RGBA;
        case GST_VIDEO_FORMAT_BGRx:
            return VA_FOURCC_BGRX;
        case GST_VIDEO_FORMAT_BGRA:
            return VA_FOURCC_BGRA;
        case GST_VIDEO_FORMAT_RGBx:
            return VA_FOURCC_RGBX;
        default:
            return 0;
    }
}

#ifdef MAINSTREAM_HAVE_GSTVA
typedef struct {
    GstVaDisplay *display;
    VADisplay dpy;
    VAConfigID config;
    VAContextID context;
    VABufferID params;
    guint width, height;
} CopyVppState;

static void copy_vpp_clear(CopyVppState *state)
{
    if (state->dpy) {
        if (state->params != VA_INVALID_ID)
            vaDestroyBuffer(state->dpy, state->params);
        if (state->context != VA_INVALID_ID)
            vaDestroyContext(state->dpy, state->context);
        if (state->config != VA_INVALID_ID)
            vaDestroyConfig(state->dpy, state->config);
    }
    if (state->display)
        gst_object_unref(state->display);
    memset(state, 0, sizeof *state);
    state->config = state->context = state->params = VA_INVALID_ID;
}

static gboolean copy_vpp_prepare(CopyVppState *state, GstVaDisplay *display, VADisplay dpy,
                                 guint width, guint height)
{
    if (state->dpy == dpy && state->width == width && state->height == height &&
        state->params != VA_INVALID_ID)
        return TRUE;
    copy_vpp_clear(state);
    state->display = gst_object_ref(display);
    state->dpy = dpy;
    state->width = width;
    state->height = height;
    /* Render targets are a VA context creation hint. Each submission supplies
     * its actual destination to vaBeginPicture, including recycled surfaces.
     * This assumes the driver accepts a context created without render
     * targets; only Mesa radeonsi has been exercised. A driver that refuses
     * fails the import here and the caller leaves the direct path. */
    if (vaCreateConfig(dpy, VAProfileNone, VAEntrypointVideoProc, NULL, 0, &state->config) !=
            VA_STATUS_SUCCESS ||
        vaCreateContext(dpy, state->config, (int)width, (int)height, VA_PROGRESSIVE, NULL, 0,
                        &state->context) != VA_STATUS_SUCCESS ||
        vaCreateBuffer(dpy, state->context, VAProcPipelineParameterBufferType,
                       sizeof(VAProcPipelineParameterBuffer), 1, NULL,
                       &state->params) != VA_STATUS_SUCCESS) {
        copy_vpp_clear(state);
        return FALSE;
    }
    return TRUE;
}

static gboolean copy_va_to_linear_dst(CopyVppState *state, GstVaDisplay *display, VADisplay dpy,
                                      VASurfaceID src, VASurfaceID dst, guint width, guint height)
{
    CopyVppState local = {0};
    gboolean transient = state == NULL;
    if (transient)
        state = &local;
    gboolean ok = FALSE;
    if (!copy_vpp_prepare(state, display, dpy, width, height))
        return FALSE;
    VAProcPipelineParameterBuffer *params = NULL;
    if (vaMapBuffer(dpy, state->params, (void **)&params) != VA_STATUS_SUCCESS || !params)
        goto done;
    memset(params, 0, sizeof *params);
    params->surface = src;
    if (vaUnmapBuffer(dpy, state->params) != VA_STATUS_SUCCESS ||
        vaBeginPicture(dpy, state->context, dst) != VA_STATUS_SUCCESS)
        goto done;
    VAStatus render = vaRenderPicture(dpy, state->context, &state->params, 1);
    VAStatus end = vaEndPicture(dpy, state->context);
    ok = render == VA_STATUS_SUCCESS && end == VA_STATUS_SUCCESS &&
         vaSyncSurface(dpy, dst) == VA_STATUS_SUCCESS;
done:
    if (!ok || transient)
        copy_vpp_clear(state);
    return ok;
}

static VASurfaceID copy_va_to_linear(CopyVppState *state, GstVaDisplay *display, VADisplay dpy,
                                     VASurfaceID src, guint width, guint height)
{
    uint64_t modifier = DRM_FORMAT_MOD_LINEAR;
    VADRMFormatModifierList modifiers = {.num_modifiers = 1, .modifiers = &modifier};
    VASurfaceAttrib attrs[3] = {0};
    attrs[0].type = VASurfaceAttribPixelFormat;
    attrs[0].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[0].value.type = VAGenericValueTypeInteger;
    attrs[0].value.value.i = VA_FOURCC_NV12;
    attrs[1].type = VASurfaceAttribMemoryType;
    attrs[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[1].value.type = VAGenericValueTypeInteger;
    attrs[1].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
    attrs[2].type = VASurfaceAttribDRMFormatModifiers;
    attrs[2].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[2].value.type = VAGenericValueTypePointer;
    attrs[2].value.value.p = &modifiers;

    VASurfaceID dst = VA_INVALID_ID;
    if (vaCreateSurfaces(dpy, VA_RT_FORMAT_YUV420, width, height, &dst, 1, attrs, 3) !=
        VA_STATUS_SUCCESS)
        return VA_INVALID_ID;
    if (!copy_va_to_linear_dst(state, display, dpy, src, dst, width, height)) {
        vaDestroySurfaces(dpy, &dst, 1);
        return VA_INVALID_ID;
    }
    return dst;
}
#endif

#define VA_CACHE_CAPACITY 32

typedef struct {
    VADisplay dpy;
    VASurfaceID source;
    VASurfaceID linear;
    guint gpu_id;
    guint width;
    guint height;
    NvBufSurface *surface;
#ifdef MAINSTREAM_HAVE_GSTVA
    GstVaDisplay *display;
#endif
} VaCacheEntry;

/* A device output surface wrapped as a VA render target on the producer's
 * display. The key is the DMABUF identity: the dup'd descriptor keeps the
 * object, and with it the inode, alive for as long as the entry exists. */
#define VA_TARGET_CAPACITY 16

typedef struct {
    VADisplay dpy;
    dev_t dev;
    ino_t ino;
    int fd;
    guint width;
    guint height;
    guint offset[2];
    guint pitch[2];
    VASurfaceID id;
#ifdef MAINSTREAM_HAVE_GSTVA
    GstVaDisplay *display;
#endif
} VaTargetEntry;

struct GstNvConvertVaCache {
    VaCacheEntry entries[VA_CACHE_CAPACITY];
    guint count;
    VaTargetEntry targets[VA_TARGET_CAPACITY];
    guint target_count;
    guint target_next;
#ifdef MAINSTREAM_HAVE_GSTVA
    CopyVppState copy;
#endif
};

GstNvConvertVaCache *gst_nv_convert_va_cache_new(void)
{
    return calloc(1, sizeof(GstNvConvertVaCache));
}

static void va_cache_entry_clear(VaCacheEntry *entry)
{
#ifdef MAINSTREAM_HAVE_GSTVA
    if (entry->surface)
        NvBufSurfaceDestroy(entry->surface);
    if (entry->linear != VA_INVALID_ID)
        vaDestroySurfaces(entry->dpy, &entry->linear, 1);
    if (entry->display)
        gst_object_unref(entry->display);
#else
    (void)entry;
#endif
}

#ifdef MAINSTREAM_HAVE_GSTVA
/* Targets exist only where a VA producer can hand over its display. */
static void va_target_entry_clear(VaTargetEntry *entry)
{
    if (entry->id != VA_INVALID_ID && entry->dpy)
        vaDestroySurfaces(entry->dpy, &entry->id, 1);
    if (entry->display)
        gst_object_unref(entry->display);
    if (entry->fd >= 0)
        close(entry->fd);
    memset(entry, 0, sizeof *entry);
    entry->fd = -1;
    entry->id = VA_INVALID_ID;
}
#endif

/* Issues VA destroy calls; the element serializes this with its VA/HIP
 * transform section. */
void gst_nv_convert_va_cache_free(GstNvConvertVaCache *cache)
{
    if (!cache)
        return;
#ifdef MAINSTREAM_HAVE_GSTVA
    copy_vpp_clear(&cache->copy);
#endif
    for (guint i = 0; i < cache->count; i++)
        va_cache_entry_clear(&cache->entries[i]);
#ifdef MAINSTREAM_HAVE_GSTVA
    for (guint i = 0; i < cache->target_count; i++)
        va_target_entry_clear(&cache->targets[i]);
#endif
    free(cache);
}

#ifdef MAINSTREAM_HAVE_GSTVA
/* Wrap one NV12 plane pair of a DMABUF-backed device surface as a VA surface
 * on dpy. Plane offsets are relative to the DMABUF object. */
static VASurfaceID va_target_import(VADisplay dpy, int fd, guint width, guint height,
                                    const guint offset[2], const guint pitch[2])
{
    off_t size = lseek(fd, 0, SEEK_END);
    if (size <= 0 || (uint64_t)size > UINT32_MAX)
        return VA_INVALID_ID;
    VADRMPRIMESurfaceDescriptor desc;
    memset(&desc, 0, sizeof desc);
    desc.fourcc = VA_FOURCC_NV12;
    desc.width = width;
    desc.height = height;
    desc.num_objects = 1;
    desc.objects[0].fd = fd;
    desc.objects[0].size = (uint32_t)size;
    desc.objects[0].drm_format_modifier = DRM_FORMAT_MOD_LINEAR;
    desc.num_layers = 1;
    desc.layers[0].drm_format = DRM_FORMAT_NV12;
    desc.layers[0].num_planes = 2;
    for (guint p = 0; p < 2; p++) {
        desc.layers[0].object_index[p] = 0;
        desc.layers[0].offset[p] = offset[p];
        desc.layers[0].pitch[p] = pitch[p];
    }
    VASurfaceAttrib attrs[2];
    memset(attrs, 0, sizeof attrs);
    attrs[0].type = VASurfaceAttribMemoryType;
    attrs[0].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[0].value.type = VAGenericValueTypeInteger;
    attrs[0].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
    attrs[1].type = VASurfaceAttribExternalBufferDescriptor;
    attrs[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attrs[1].value.type = VAGenericValueTypePointer;
    attrs[1].value.value.p = &desc;
    VASurfaceID id = VA_INVALID_ID;
    if (vaCreateSurfaces(dpy, VA_RT_FORMAT_YUV420, width, height, &id, 1, attrs, 2) !=
        VA_STATUS_SUCCESS)
        return VA_INVALID_ID;
    return id;
}

static VaTargetEntry *va_target_lookup(GstNvConvertVaCache *cache, GstVaDisplay *display,
                                       VADisplay dpy, int fd, guint width, guint height,
                                       const guint offset[2], const guint pitch[2])
{
    struct stat st;
    if (fstat(fd, &st) != 0)
        return NULL;
    for (guint i = 0; i < cache->target_count; i++) {
        VaTargetEntry *e = &cache->targets[i];
        if (e->dpy == dpy && e->dev == st.st_dev && e->ino == st.st_ino && e->width == width &&
            e->height == height && e->offset[0] == offset[0] && e->offset[1] == offset[1] &&
            e->pitch[0] == pitch[0] && e->pitch[1] == pitch[1])
            return e;
    }
    VaTargetEntry *slot;
    if (cache->target_count < VA_TARGET_CAPACITY)
        slot = &cache->targets[cache->target_count++];
    else {
        /* Round-robin eviction; an evicted surface is only a wrapper, the
         * device output it describes stays owned by its NvBufSurface. */
        slot = &cache->targets[cache->target_next];
        cache->target_next = (cache->target_next + 1) % VA_TARGET_CAPACITY;
        va_target_entry_clear(slot);
    }
    memset(slot, 0, sizeof *slot);
    slot->fd = -1;
    slot->id = VA_INVALID_ID;
    int owned = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    VASurfaceID id =
        owned >= 0 ? va_target_import(dpy, owned, width, height, offset, pitch) : VA_INVALID_ID;
    if (id == VA_INVALID_ID) {
        if (owned >= 0)
            close(owned);
        /* Keep the table dense: drop the slot just claimed. */
        guint index = (guint)(slot - cache->targets);
        if (index + 1 == cache->target_count)
            cache->target_count--;
        else {
            *slot = cache->targets[cache->target_count - 1];
            memset(&cache->targets[cache->target_count - 1], 0, sizeof *slot);
            cache->targets[cache->target_count - 1].fd = -1;
            cache->targets[cache->target_count - 1].id = VA_INVALID_ID;
            cache->target_count--;
        }
        if (cache->target_next >= MAX(cache->target_count, 1u))
            cache->target_next = 0;
        return NULL;
    }
    slot->dpy = dpy;
    slot->dev = st.st_dev;
    slot->ino = st.st_ino;
    slot->fd = owned;
    slot->width = width;
    slot->height = height;
    slot->offset[0] = offset[0];
    slot->offset[1] = offset[1];
    slot->pitch[0] = pitch[0];
    slot->pitch[1] = pitch[1];
    slot->id = id;
    slot->display = gst_object_ref(display);
    return slot;
}
#endif

gboolean gst_nv_convert_va_buffer_to_surface(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                             const GstVideoInfo *in_info, NvBufSurface *out,
                                             guint out_idx)
{
#ifndef MAINSTREAM_HAVE_GSTVA
    (void)cache;
    (void)inbuf;
    (void)in_info;
    (void)out;
    (void)out_idx;
    return FALSE;
#else
    if (!cache || !inbuf || !in_info || !out || out_idx >= out->batchSize ||
        GST_VIDEO_INFO_FORMAT(in_info) != GST_VIDEO_FORMAT_NV12)
        return FALSE;
    const NvBufSurfaceParams *sp = &out->surfaceList[out_idx];
    guint width = GST_VIDEO_INFO_WIDTH(in_info), height = GST_VIDEO_INFO_HEIGHT(in_info);
    if (sp->colorFormat != NVBUF_COLOR_FORMAT_NV12 || sp->layout != NVBUF_LAYOUT_PITCH ||
        sp->width != width || sp->height != height || (width & 1) || (height & 1))
        return FALSE;
    /* Only a VA-allocated device surface whose two planes share one linear
     * DMABUF object qualifies; plain HIP allocations have no VA surface. */
    NvBufBatch *batch = nvbuf_batch_from_pub(out);
    NvVaSurfaceDesc vd;
    if (!batch || out_idx >= batch->nitem || !batch->items[out_idx].va ||
        nv_va_surface_desc(batch->items[out_idx].va, &vd) != NV_VA_OK ||
        vd.format != NV_VA_FORMAT_NV12 || vd.plane_count != 2 || vd.width != width ||
        vd.height != height || vd.planes[0].dmabuf_fd < 0 ||
        vd.planes[1].dmabuf_fd != vd.planes[0].dmabuf_fd ||
        vd.planes[0].modifier != DRM_FORMAT_MOD_LINEAR ||
        vd.planes[1].modifier != DRM_FORMAT_MOD_LINEAR)
        return FALSE;
    int fd = vd.planes[0].dmabuf_fd;
    guint offset[2] = {vd.planes[0].offset, vd.planes[1].offset};
    guint pitch[2] = {vd.planes[0].pitch, vd.planes[1].pitch};
    if (pitch[0] < width || pitch[1] < width)
        return FALSE;
    VASurfaceID id = gst_va_buffer_get_surface(inbuf);
    GstVaDisplay *display = gst_va_buffer_peek_display(inbuf);
    if (id == VA_INVALID_ID || !display)
        return FALSE;
    VADisplay dpy = (VADisplay)gst_va_display_get_va_dpy(display);
    if (!dpy || vaSyncSurface(dpy, id) != VA_STATUS_SUCCESS)
        return FALSE;
    VaTargetEntry *target = va_target_lookup(cache, display, dpy, fd, width, height, offset, pitch);
    /* The VPP writes the device output itself and completes before this
     * returns, so no HIP copy or private linear staging is needed. */
    return target &&
           copy_va_to_linear_dst(&cache->copy, display, dpy, id, target->id, width, height);
#endif
}

/* Export the decoder's NV12 VA surface as a single DRM PRIME object and
 * import it into the HIP-compatible NvBufSurface. The imported allocation
 * retains its own fd/VA lifetime after the decoder releases its buffer. */
NvBufSurface *gst_nv_convert_import_va_buffer(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                              const GstVideoInfo *in_info, guint gpu_id)
{
    return gst_nv_convert_import_va_buffer_ready(cache, inbuf, in_info, gpu_id, NULL);
}

NvBufSurface *gst_nv_convert_import_va_buffer_ready(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                                    const GstVideoInfo *in_info, guint gpu_id,
                                                    gboolean *ready)
{
    if (ready)
        *ready = FALSE;
#ifndef MAINSTREAM_HAVE_GSTVA
    (void)cache;
    (void)inbuf;
    (void)in_info;
    (void)gpu_id;
    return NULL;
#else
    if (!inbuf || !in_info || GST_VIDEO_INFO_FORMAT(in_info) != GST_VIDEO_FORMAT_NV12)
        return NULL;
    VASurfaceID id = gst_va_buffer_get_surface(inbuf);
    GstVaDisplay *display = gst_va_buffer_peek_display(inbuf);
    if (id == VA_INVALID_ID || !display)
        return NULL;
    VADisplay dpy = (VADisplay)gst_va_display_get_va_dpy(display);
    if (!dpy || vaSyncSurface(dpy, id) != VA_STATUS_SUCCESS)
        return NULL;
    guint width = GST_VIDEO_INFO_WIDTH(in_info), height = GST_VIDEO_INFO_HEIGHT(in_info);
    if (cache) {
        for (guint i = 0; i < cache->count; i++) {
            VaCacheEntry *entry = &cache->entries[i];
            if (entry->dpy != dpy || entry->source != id || entry->gpu_id != gpu_id ||
                entry->width != width || entry->height != height)
                continue;
            if (entry->linear != VA_INVALID_ID &&
                !copy_va_to_linear_dst(&cache->copy, display, dpy, id, entry->linear, width,
                                       height))
                return NULL;
            if (nvbuf_surface_ref_internal(entry->surface) != 0)
                return NULL;
            if (ready)
                *ready = entry->linear != VA_INVALID_ID;
            return entry->surface;
        }
    }
    if (cache && cache->count >= VA_CACHE_CAPACITY) {
        for (guint i = 0; i < cache->count; i++) {
            if (!nvbuf_surface_unique_internal(cache->entries[i].surface))
                continue;
            va_cache_entry_clear(&cache->entries[i]);
            memmove(&cache->entries[i], &cache->entries[i + 1],
                    (cache->count - i - 1) * sizeof(cache->entries[0]));
            memset(&cache->entries[cache->count - 1], 0, sizeof(cache->entries[0]));
            cache->count--;
            break;
        }
    }
    VADRMPRIMESurfaceDescriptor desc;
    memset(&desc, 0, sizeof desc);
    if (vaExportSurfaceHandle(dpy, id, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                              VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS,
                              &desc) != VA_STATUS_SUCCESS)
        return NULL;
    NvBufSurface *surface = NULL;
    VASurfaceID linear = VA_INVALID_ID;
    if ((cache && cache->count < VA_CACHE_CAPACITY) || desc.num_objects != 1 ||
        desc.objects[0].drm_format_modifier != DRM_FORMAT_MOD_LINEAR) {
        for (uint32_t i = 0; i < desc.num_objects; i++)
            close(desc.objects[i].fd);
        linear = copy_va_to_linear(cache ? &cache->copy : NULL, display, dpy, id, width, height);
        if (linear == VA_INVALID_ID)
            return NULL;
        memset(&desc, 0, sizeof desc);
        if (vaExportSurfaceHandle(dpy, linear, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                                  VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS,
                                  &desc) != VA_STATUS_SUCCESS) {
            vaDestroySurfaces(dpy, &linear, 1);
            return NULL;
        }
    }
    if (desc.fourcc == VA_FOURCC_NV12 && desc.num_objects == 1 && desc.objects[0].fd >= 0 &&
        desc.objects[0].drm_format_modifier == DRM_FORMAT_MOD_LINEAR &&
        desc.objects[0].size <= UINT32_MAX && width > 0 && height > 0 && !(width & 1) &&
        !(height & 1)) {
        NvBufSurfaceMapParams mp = {0};
        mp.gpuId = gpu_id;
        mp.fd = (uint64_t)desc.objects[0].fd;
        mp.totalSize = desc.objects[0].size;
        mp.memType = NVBUF_MEM_CUDA_DEVICE;
        mp.layout = NVBUF_LAYOUT_PITCH;
        mp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        for (uint32_t layer = 0; layer < desc.num_layers && mp.num_planes < 2; layer++) {
            for (uint32_t plane = 0; plane < desc.layers[layer].num_planes && mp.num_planes < 2;
                 plane++) {
                if (desc.layers[layer].object_index[plane] != 0)
                    break;
                NvBufSurfaceMapPlaneParams *p = &mp.planes[mp.num_planes];
                p->width = mp.num_planes ? width / 2 : width;
                p->height = mp.num_planes ? height / 2 : height;
                p->pitch = desc.layers[layer].pitch[plane];
                p->offset = desc.layers[layer].offset[plane];
                p->psize = p->pitch * p->height;
                mp.num_planes++;
            }
        }
        if (mp.num_planes == 2 && NvBufSurfaceImport(&surface, &mp) != 0)
            surface = NULL;
    }
    for (uint32_t i = 0; i < desc.num_objects; i++)
        close(desc.objects[i].fd);
    if (surface && cache && cache->count < VA_CACHE_CAPACITY &&
        nvbuf_surface_ref_internal(surface) == 0) {
        VaCacheEntry *entry = &cache->entries[cache->count++];
        entry->dpy = dpy;
        entry->source = id;
        entry->linear = linear;
        entry->gpu_id = gpu_id;
        entry->width = width;
        entry->height = height;
        entry->surface = surface;
        entry->display = gst_object_ref(display);
        if (ready)
            *ready = linear != VA_INVALID_ID;
        linear = VA_INVALID_ID;
    }
    if (linear != VA_INVALID_ID)
        vaDestroySurfaces(dpy, &linear, 1);
    return surface;
#endif
}

static int open_display(void)
{
    static const char *nodes[] = {"/dev/dri/renderD128", "/dev/dri/renderD129",
                                  "/dev/dri/renderD130", NULL};
    const char *env = getenv("MAINSTREAM_VA_RENDER");
    const char *try_nodes[5];
    int n = 0;
    if (env && env[0])
        try_nodes[n++] = env;
    for (int i = 0; nodes[i]; i++)
        try_nodes[n++] = nodes[i];
    try_nodes[n] = NULL;
    for (int i = 0; try_nodes[i]; i++) {
        int fd = open(try_nodes[i], O_RDWR);
        if (fd < 0)
            continue;
        VADisplay dpy = vaGetDisplayDRM(fd);
        if (!dpy) {
            close(fd);
            continue;
        }
        int maj = 0, min = 0;
        if (vaInitialize(dpy, &maj, &min) != VA_STATUS_SUCCESS) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        int nent = vaMaxNumEntrypoints(dpy);
        if (nent <= 0 || nent > 64) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        VAEntrypoint eps[64];
        int got = 0;
        if (vaQueryConfigEntrypoints(dpy, VAProfileNone, eps, &got) != VA_STATUS_SUCCESS) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        int vpp = 0;
        for (int e = 0; e < got; e++)
            if (eps[e] == VAEntrypointVideoProc)
                vpp = 1;
        if (!vpp) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        VAConfigID cfg = 0;
        if (vaCreateConfig(dpy, VAProfileNone, VAEntrypointVideoProc, NULL, 0, &cfg) !=
            VA_STATUS_SUCCESS) {
            vaTerminate(dpy);
            close(fd);
            continue;
        }
        g_vpp.drm_fd = fd;
        g_vpp.dpy = dpy;
        g_vpp.config = cfg;
        g_vpp.have_config = 1;
        return 1;
    }
    return 0;
}

gboolean gst_nv_vpp_available(void)
{
    pthread_mutex_lock(&g_vpp.lock);
    if (g_vpp.ready == 0)
        g_vpp.ready = open_display() ? 1 : -1;
    int ok = g_vpp.ready == 1;
    pthread_mutex_unlock(&g_vpp.lock);
    return ok;
}

static VASurfaceID make_surface(VADisplay dpy, int fourcc, gint w, gint h)
{
    VASurfaceAttrib attr;
    memset(&attr, 0, sizeof attr);
    attr.type = VASurfaceAttribPixelFormat;
    attr.flags = VA_SURFACE_ATTRIB_SETTABLE;
    attr.value.type = VAGenericValueTypeInteger;
    attr.value.value.i = fourcc;
    VASurfaceID id = VA_INVALID_ID;
    if (vaCreateSurfaces(dpy, VA_RT_FORMAT_YUV420, (unsigned)w, (unsigned)h, &id, 1, &attr, 1) !=
            VA_STATUS_SUCCESS &&
        vaCreateSurfaces(dpy, VA_RT_FORMAT_RGB32, (unsigned)w, (unsigned)h, &id, 1, &attr, 1) !=
            VA_STATUS_SUCCESS)
        return VA_INVALID_ID;
    return id;
}

static int copy_plane(guint8 *dst, gint dpitch, const guint8 *src, gint spitch, gint wbytes,
                      gint rows)
{
    if (!dst || !src || wbytes <= 0 || rows <= 0)
        return -1;
    for (gint y = 0; y < rows; y++)
        memcpy(dst + (size_t)y * (size_t)dpitch, src + (size_t)y * (size_t)spitch, (size_t)wbytes);
    return 0;
}

static int upload_frame(VADisplay dpy, VASurfaceID id, const GstVideoFrame *f)
{
    VAImage img;
    if (vaDeriveImage(dpy, id, &img) != VA_STATUS_SUCCESS)
        return -1;
    void *p = NULL;
    if (vaMapBuffer(dpy, img.buf, &p) != VA_STATUS_SUCCESS) {
        vaDestroyImage(dpy, img.image_id);
        return -1;
    }
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    int rc = 0;
    if (fmt == GST_VIDEO_FORMAT_NV12 && img.num_planes >= 2) {
        rc |= copy_plane((guint8 *)p + img.offsets[0], (gint)img.pitches[0],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         w, h);
        rc |= copy_plane((guint8 *)p + img.offsets[1], (gint)img.pitches[1],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 1), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1),
                         w, h / 2);
    }
    else if (fmt == GST_VIDEO_FORMAT_I420 && img.num_planes >= 3) {
        rc |= copy_plane((guint8 *)p + img.offsets[0], (gint)img.pitches[0],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         w, h);
        rc |= copy_plane((guint8 *)p + img.offsets[1], (gint)img.pitches[1],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 1), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1),
                         w / 2, h / 2);
        rc |= copy_plane((guint8 *)p + img.offsets[2], (gint)img.pitches[2],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 2), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 2),
                         w / 2, h / 2);
    }
    else if ((fmt == GST_VIDEO_FORMAT_RGBA || fmt == GST_VIDEO_FORMAT_BGRx ||
              fmt == GST_VIDEO_FORMAT_BGRA || fmt == GST_VIDEO_FORMAT_RGBx) &&
             img.num_planes >= 1) {
        rc |= copy_plane((guint8 *)p + img.offsets[0], (gint)img.pitches[0],
                         GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         w * 4, h);
    }
    else {
        rc = -1;
    }
    vaUnmapBuffer(dpy, img.buf);
    vaDestroyImage(dpy, img.image_id);
    return rc;
}

static int download_frame(VADisplay dpy, VASurfaceID id, GstVideoFrame *f)
{
    if (vaSyncSurface(dpy, id) != VA_STATUS_SUCCESS)
        return -1;
    VAImage img;
    if (vaDeriveImage(dpy, id, &img) != VA_STATUS_SUCCESS)
        return -1;
    void *p = NULL;
    if (vaMapBuffer(dpy, img.buf, &p) != VA_STATUS_SUCCESS) {
        vaDestroyImage(dpy, img.image_id);
        return -1;
    }
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    gint w = (gint)GST_VIDEO_FRAME_WIDTH(f);
    gint h = (gint)GST_VIDEO_FRAME_HEIGHT(f);
    int rc = 0;
    if (fmt == GST_VIDEO_FORMAT_NV12 && img.num_planes >= 2) {
        rc |= copy_plane(GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         (guint8 *)p + img.offsets[0], (gint)img.pitches[0], w, h);
        rc |= copy_plane(GST_VIDEO_FRAME_PLANE_DATA(f, 1), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1),
                         (guint8 *)p + img.offsets[1], (gint)img.pitches[1], w, h / 2);
    }
    else if ((fmt == GST_VIDEO_FORMAT_RGBA || fmt == GST_VIDEO_FORMAT_BGRx ||
              fmt == GST_VIDEO_FORMAT_BGRA || fmt == GST_VIDEO_FORMAT_RGBx) &&
             img.num_planes >= 1) {
        rc |= copy_plane(GST_VIDEO_FRAME_PLANE_DATA(f, 0), (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0),
                         (guint8 *)p + img.offsets[0], (gint)img.pitches[0], w * 4, h);
    }
    else {
        rc = -1;
    }
    vaUnmapBuffer(dpy, img.buf);
    vaDestroyImage(dpy, img.image_id);
    return rc;
}

gboolean gst_nv_convert_frame_vpp(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd)
{
    (void)interpolation;
    if (!in || !out)
        return FALSE;
    if (flip != 0 && flip != 4 && flip != 6)
        return FALSE; /* odd flips stay on host */
    int in_cc = fourcc_of(GST_VIDEO_FRAME_FORMAT(in));
    int out_cc = fourcc_of(GST_VIDEO_FRAME_FORMAT(out));
    if (!in_cc || !out_cc)
        return FALSE;
    if (!gst_nv_vpp_available())
        return FALSE;

    pthread_mutex_lock(&g_vpp.lock);
    VADisplay dpy = g_vpp.dpy;
    VAConfigID cfg = g_vpp.config;
    gint iw = (gint)GST_VIDEO_FRAME_WIDTH(in);
    gint ih = (gint)GST_VIDEO_FRAME_HEIGHT(in);
    gint ow = (gint)GST_VIDEO_FRAME_WIDTH(out);
    gint oh = (gint)GST_VIDEO_FRAME_HEIGHT(out);
    GstNvCrop sc = {0}, dc = {0};
    if (src_crop)
        sc = *src_crop;
    if (dst_crop)
        dc = *dst_crop;
    gst_nv_clamp_crop(&sc, iw, ih, allow_odd);
    gst_nv_clamp_crop(&dc, ow, oh, allow_odd);
    if (sc.left > G_MAXSHORT || sc.top > G_MAXSHORT || dc.left > G_MAXSHORT ||
        dc.top > G_MAXSHORT || sc.width > G_MAXUSHORT || sc.height > G_MAXUSHORT ||
        dc.width > G_MAXUSHORT || dc.height > G_MAXUSHORT) {
        pthread_mutex_unlock(&g_vpp.lock);
        return FALSE;
    }
    VASurfaceID src = make_surface(dpy, in_cc, iw, ih);
    VASurfaceID dst = make_surface(dpy, out_cc, ow, oh);
    if (src == VA_INVALID_ID || dst == VA_INVALID_ID) {
        if (src != VA_INVALID_ID)
            vaDestroySurfaces(dpy, &src, 1);
        if (dst != VA_INVALID_ID)
            vaDestroySurfaces(dpy, &dst, 1);
        pthread_mutex_unlock(&g_vpp.lock);
        return FALSE;
    }
    if (upload_frame(dpy, src, in) != 0) {
        vaDestroySurfaces(dpy, &src, 1);
        vaDestroySurfaces(dpy, &dst, 1);
        pthread_mutex_unlock(&g_vpp.lock);
        return FALSE;
    }

    VAContextID ctx = 0;
    if (vaCreateContext(dpy, cfg, ow, oh, VA_PROGRESSIVE, &dst, 1, &ctx) != VA_STATUS_SUCCESS) {
        vaDestroySurfaces(dpy, &src, 1);
        vaDestroySurfaces(dpy, &dst, 1);
        pthread_mutex_unlock(&g_vpp.lock);
        return FALSE;
    }

    VARectangle sreg = {(short)sc.left, (short)sc.top, (unsigned short)sc.width,
                        (unsigned short)sc.height};
    VARectangle dreg = {(short)dc.left, (short)dc.top, (unsigned short)dc.width,
                        (unsigned short)dc.height};

    VAProcPipelineParameterBuffer param;
    memset(&param, 0, sizeof param);
    param.surface = src;
    param.surface_region = &sreg;
    param.output_region = &dreg;
    param.output_background_color = 0xff000000;
    if (flip == 4)
        param.mirror_state = VA_MIRROR_HORIZONTAL;
    else if (flip == 6)
        param.mirror_state = VA_MIRROR_VERTICAL;

    VABufferID pbuf = VA_INVALID_ID;
    int ok = 0;
    if (vaCreateBuffer(dpy, ctx, VAProcPipelineParameterBufferType, sizeof param, 1, &param,
                       &pbuf) == VA_STATUS_SUCCESS &&
        vaBeginPicture(dpy, ctx, dst) == VA_STATUS_SUCCESS) {
        if (vaRenderPicture(dpy, ctx, &pbuf, 1) == VA_STATUS_SUCCESS &&
            vaEndPicture(dpy, ctx) == VA_STATUS_SUCCESS)
            ok = download_frame(dpy, dst, out) == 0;
        else
            vaEndPicture(dpy, ctx);
    }
    if (pbuf != VA_INVALID_ID)
        vaDestroyBuffer(dpy, pbuf);
    vaDestroyContext(dpy, ctx);
    vaDestroySurfaces(dpy, &src, 1);
    vaDestroySurfaces(dpy, &dst, 1);
    pthread_mutex_unlock(&g_vpp.lock);
    return ok ? TRUE : FALSE;
}

/* Consume the decoder's VA surface directly. The output is downloaded only
 * when downstream requested ordinary video/x-raw memory. */
gboolean gst_nv_convert_va_buffer_vpp(GstBuffer *inbuf, const GstVideoInfo *in_info,
                                      GstBuffer *outbuf, const GstVideoInfo *out_info,
                                      const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                      gint interpolation, gint flip, gboolean allow_odd)
{
#ifndef MAINSTREAM_HAVE_GSTVA
    (void)inbuf;
    (void)in_info;
    (void)outbuf;
    (void)out_info;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    return FALSE;
#else
    (void)interpolation;
    if (!inbuf || !in_info || !outbuf || !out_info || (flip != 0 && flip != 4 && flip != 6))
        return FALSE;
    VASurfaceID src = gst_va_buffer_get_surface(inbuf);
    GstVaDisplay *display = gst_va_buffer_peek_display(inbuf);
    if (src == VA_INVALID_ID || !display)
        return FALSE;
    VADisplay dpy = (VADisplay)gst_va_display_get_va_dpy(display);
    gint iw = (gint)GST_VIDEO_INFO_WIDTH(in_info);
    gint ih = (gint)GST_VIDEO_INFO_HEIGHT(in_info);
    gint ow = (gint)GST_VIDEO_INFO_WIDTH(out_info);
    gint oh = (gint)GST_VIDEO_INFO_HEIGHT(out_info);
    int out_cc = fourcc_of(GST_VIDEO_INFO_FORMAT(out_info));
    if (!dpy || !out_cc)
        return FALSE;
    /* Four URI sources can reach the same VA display concurrently. Keep the
     * surface render/map/copy lifetime serialized, as in the host-frame path. */
    pthread_mutex_lock(&g_vpp.lock);
    GstNvCrop sc = {0}, dc = {0};
    if (src_crop)
        sc = *src_crop;
    if (dst_crop)
        dc = *dst_crop;
    gst_nv_clamp_crop(&sc, iw, ih, allow_odd);
    gst_nv_clamp_crop(&dc, ow, oh, allow_odd);
    if (sc.left > G_MAXSHORT || sc.top > G_MAXSHORT || dc.left > G_MAXSHORT ||
        dc.top > G_MAXSHORT || sc.width > G_MAXUSHORT || sc.height > G_MAXUSHORT ||
        dc.width > G_MAXUSHORT || dc.height > G_MAXUSHORT) {
        pthread_mutex_unlock(&g_vpp.lock);
        return FALSE;
    }

    VAConfigID cfg = VA_INVALID_ID;
    VAContextID ctx = VA_INVALID_ID;
    VABufferID pbuf = VA_INVALID_ID;
    VASurfaceID dst = VA_INVALID_ID;
    GstVideoFrame out;
    gboolean mapped = FALSE, ok = FALSE;
    if (vaCreateConfig(dpy, VAProfileNone, VAEntrypointVideoProc, NULL, 0, &cfg) !=
        VA_STATUS_SUCCESS)
        goto done;
    dst = make_surface(dpy, out_cc, ow, oh);
    if (dst == VA_INVALID_ID ||
        vaCreateContext(dpy, cfg, ow, oh, VA_PROGRESSIVE, &dst, 1, &ctx) != VA_STATUS_SUCCESS)
        goto done;
    VARectangle sreg = {(short)sc.left, (short)sc.top, (unsigned short)sc.width,
                        (unsigned short)sc.height};
    VARectangle dreg = {(short)dc.left, (short)dc.top, (unsigned short)dc.width,
                        (unsigned short)dc.height};
    VAProcPipelineParameterBuffer param;
    memset(&param, 0, sizeof param);
    param.surface = src;
    param.surface_region = &sreg;
    param.output_region = &dreg;
    param.output_background_color = 0xff000000;
    if (flip == 4)
        param.mirror_state = VA_MIRROR_HORIZONTAL;
    else if (flip == 6)
        param.mirror_state = VA_MIRROR_VERTICAL;
    if (vaCreateBuffer(dpy, ctx, VAProcPipelineParameterBufferType, sizeof param, 1, &param,
                       &pbuf) != VA_STATUS_SUCCESS)
        goto done;
    if (vaBeginPicture(dpy, ctx, dst) != VA_STATUS_SUCCESS)
        goto done;
    VAStatus render_status = vaRenderPicture(dpy, ctx, &pbuf, 1);
    VAStatus end_status = vaEndPicture(dpy, ctx);
    if (render_status != VA_STATUS_SUCCESS || end_status != VA_STATUS_SUCCESS)
        goto done;
    if (!gst_video_frame_map(&out, out_info, outbuf, GST_MAP_WRITE))
        goto done;
    mapped = TRUE;
    ok = download_frame(dpy, dst, &out) == 0;

done:
    if (mapped)
        gst_video_frame_unmap(&out);
    if (pbuf != VA_INVALID_ID)
        vaDestroyBuffer(dpy, pbuf);
    if (ctx != VA_INVALID_ID)
        vaDestroyContext(dpy, ctx);
    if (dst != VA_INVALID_ID)
        vaDestroySurfaces(dpy, &dst, 1);
    if (cfg != VA_INVALID_ID)
        vaDestroyConfig(dpy, cfg);
    pthread_mutex_unlock(&g_vpp.lock);
    return ok;
#endif
}
