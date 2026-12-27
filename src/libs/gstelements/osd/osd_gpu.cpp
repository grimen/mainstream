/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Host wrapper around A3 HIP drawBoundingBox kernels plus a HIP glyph
 * atlas blit. Does not edit src/utils/nvll_osd_hip/.
 * Device-resident draws do not copy the frame. The atlas is uploaded once
 * per (device, font, size). Pairs beyond the fixed slots go to heap entries,
 * as in the host cache (osd_text.c), so text never falls back to the CPU.
 */
#include "osd_gpu.h"
#include "osd_gpu_bbox.h"
#include "osd_gpu_shapes.h"
#include "osd_gpu_text.h"
#include "osd_text.h"

#include "drawBbox.h"

#include <hip/hip_runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mutex>

#define OSD_DEV_ATLAS_SLOTS 32

static OsdGpuXferStats g_xfer;

struct DevAtlas {
    int live;
    int gpu_id;
    unsigned font_size;
    char key[160];
    uint8_t *dev;
    int w, h;
    struct DevAtlas *next; /* overflow list only */
};

static struct DevAtlas g_dev_atlas[OSD_DEV_ATLAS_SLOTS];
static struct DevAtlas *g_dev_overflow;
/* Every stream's OSD element shares the device atlases. */
static std::mutex g_dev_lock;

int osd_gpu_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n > 0;
}

void osd_gpu_xfer_stats(OsdGpuXferStats *out)
{
    if (out)
        *out = g_xfer;
}

void osd_gpu_xfer_reset(void)
{
    std::lock_guard<std::mutex> lock(g_dev_lock);
    for (int i = 0; i < OSD_DEV_ATLAS_SLOTS; i++) {
        if (g_dev_atlas[i].live && g_dev_atlas[i].dev) {
            (void)hipSetDevice(g_dev_atlas[i].gpu_id);
            (void)hipFree(g_dev_atlas[i].dev);
        }
        memset(&g_dev_atlas[i], 0, sizeof(g_dev_atlas[i]));
    }
    while (g_dev_overflow) {
        struct DevAtlas *next = g_dev_overflow->next;
        (void)hipSetDevice(g_dev_overflow->gpu_id);
        (void)hipFree(g_dev_overflow->dev);
        free(g_dev_overflow);
        g_dev_overflow = next;
    }
    memset(&g_xfer, 0, sizeof(g_xfer));
}

static void font_key(char *dst, size_t n, const char *font_name)
{
    const char *s =
        (!font_name || !font_name[0] || strcmp(font_name, "builtin") == 0) ? "builtin" : font_name;
    snprintf(dst, n, "%s", s);
}

static int texts_ok(const OsdGpuText *texts, int nt)
{
    if (nt == 0)
        return 0;
    if (!texts)
        return -1;
    for (int i = 0; i < nt; i++) {
        if (!texts[i].text || osd_text_validate(texts[i].text) != 0)
            return -1;
    }
    return 0;
}

static int ensure_dev_atlas(int gpu_id, unsigned font_size, const char *font_name,
                            const uint8_t **dev, int *aw, int *ah)
{
    char key[160];
    struct DevAtlas *slot = NULL;
    const OsdTextAtlas *host;
    uint8_t *fresh = NULL;
    size_t bytes;
    std::lock_guard<std::mutex> lock(g_dev_lock);
    font_key(key, sizeof(key), font_name);
    for (int i = 0; i < OSD_DEV_ATLAS_SLOTS; i++) {
        struct DevAtlas *s = &g_dev_atlas[i];
        if (s->live && s->gpu_id == gpu_id && s->font_size == font_size &&
            strcmp(s->key, key) == 0) {
            *dev = s->dev;
            *aw = s->w;
            *ah = s->h;
            return 0;
        }
        if (!s->live && !slot)
            slot = s;
    }
    for (struct DevAtlas *s = g_dev_overflow; s; s = s->next) {
        if (s->gpu_id == gpu_id && s->font_size == font_size && strcmp(s->key, key) == 0) {
            *dev = s->dev;
            *aw = s->w;
            *ah = s->h;
            return 0;
        }
    }
    host = osd_text_atlas_acquire(font_size, font_name);
    if (!host || !host->a8 || host->width <= 0 || host->height <= 0)
        return -1;
    bytes = (size_t)host->width * (size_t)host->height;
    if (hipMalloc((void **)&fresh, bytes) != hipSuccess)
        return -1;
    if (hipMemcpy(fresh, host->a8, bytes, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(fresh);
        return -1;
    }
    if (!slot) {
        slot = (struct DevAtlas *)calloc(1, sizeof(*slot));
        if (!slot) {
            (void)hipFree(fresh);
            return -1;
        }
        slot->next = g_dev_overflow;
        g_dev_overflow = slot;
    }
    slot->live = 1;
    slot->gpu_id = gpu_id;
    slot->font_size = font_size;
    slot->dev = fresh;
    slot->w = host->width;
    slot->h = host->height;
    snprintf(slot->key, sizeof(slot->key), "%s", key);
    g_xfer.atlas_h2d_bytes += (uint64_t)bytes;
    g_xfer.atlas_uploads += 1;
    *dev = fresh;
    *aw = host->width;
    *ah = host->height;
    return 0;
}

static int draw_texts_device(unsigned char *dev, int w, int h, int pitch, int gpu_id,
                             const OsdGpuText *texts, int nt, hipStream_t stream)
{
    for (int i = 0; i < nt; i++) {
        const OsdGpuText *tp = &texts[i];
        OsdTextSpec spec;
        OsdTextBlit blits[OSD_TEXT_MAX_BLITS];
        const OsdTextAtlas *host;
        const uint8_t *atlas = NULL;
        int aw = 0, ah = 0, n = 0, max_w = 1, max_h = 1;
        OsdTextBlit *dev_blits = NULL;
        memset(&spec, 0, sizeof(spec));
        spec.x = tp->x;
        spec.y = tp->y;
        spec.text = tp->text;
        spec.font_size = tp->font_size;
        spec.r = tp->r;
        spec.g = tp->g;
        spec.b = tp->b;
        spec.a = tp->a;
        spec.has_bg = tp->has_bg;
        spec.br = tp->br;
        spec.bg = tp->bg;
        spec.bb = tp->bb;
        spec.ba = tp->ba;
        spec.font_name = tp->font_name;
        if (tp->has_bg && tp->ba > 0.f) {
            int x0, y0, x1, y1;
            osd_text_bounds(&spec, &x0, &y0, &x1, &y1);
            if (x1 > x0 && y1 > y0)
                bboxAlphaFill_cuda(dev, w, h, pitch, x0, y0, x1 - 1, y1 - 1, tp->br, tp->bg, tp->bb,
                                   tp->ba, stream);
        }
        if (tp->a <= 0.f)
            continue;
        host = osd_text_atlas_acquire(tp->font_size, tp->font_name);
        if (!host)
            return -1;
        n = osd_text_layout_atlas(host, &spec, blits, OSD_TEXT_MAX_BLITS);
        if (n < 0)
            return -1;
        if (n == 0)
            continue;
        if (ensure_dev_atlas(gpu_id, tp->font_size, tp->font_name, &atlas, &aw, &ah) != 0)
            return -1;
        for (int b = 0; b < n; b++) {
            if (blits[b].dst_w > max_w)
                max_w = blits[b].dst_w;
            if (blits[b].dst_h > max_h)
                max_h = blits[b].dst_h;
        }
        if (hipMalloc((void **)&dev_blits, sizeof(OsdTextBlit) * (size_t)n) != hipSuccess)
            return -1;
        if (hipMemcpy(dev_blits, blits, sizeof(OsdTextBlit) * (size_t)n, hipMemcpyHostToDevice) !=
            hipSuccess) {
            (void)hipFree(dev_blits);
            return -1;
        }
        osd_gpu_blit_glyphs(dev, w, h, pitch, atlas, aw, ah, dev_blits, n, max_w, max_h, stream);
        if (hipGetLastError() != hipSuccess) {
            (void)hipFree(dev_blits);
            return -1;
        }
        /* The blit list is tiny and not the frame. Free it after the kernel has finished
         * so a later string cannot reuse the allocation underneath an in-flight launch. */
        if (hipDeviceSynchronize() != hipSuccess) {
            (void)hipFree(dev_blits);
            return -1;
        }
        (void)hipFree(dev_blits);
    }
    return 0;
}

int osd_gpu_blur_scratch_clear(OsdGpuBlurScratch *scratch)
{
    if (!scratch->device)
        return 0;
    int current;
    if (hipGetDevice(&current) != hipSuccess || hipSetDevice(scratch->gpu_id) != hipSuccess)
        return -1;
    hipError_t released = hipFree(scratch->device);
    if (released == hipSuccess)
        scratch->device = nullptr;
    hipError_t restored = hipSetDevice(current);
    return released == hipSuccess && restored == hipSuccess ? 0 : -1;
}

static uint32_t *prepare_blur_scratch(OsdGpuBlurScratch *scratch, int gpu_id)
{
    if (!scratch)
        return nullptr;
    if (scratch->device && scratch->gpu_id != gpu_id && osd_gpu_blur_scratch_clear(scratch) != 0)
        return nullptr;
    if (!scratch->device) {
        uint32_t *dev = nullptr;
        if (hipMalloc((void **)&dev, OSD_BLUR_GRID * OSD_BLUR_GRID * sizeof(*dev)) != hipSuccess)
            return nullptr;
        scratch->device = dev;
        scratch->gpu_id = gpu_id;
    }
    return scratch->device;
}

static int finish_device_draw(int rc)
{
    hipError_t sync = hipDeviceSynchronize();
    return rc == 0 && sync == hipSuccess ? 0 : OSD_GPU_DRAW_INCOMPLETE;
}

int osd_gpu_draw_rgba_device_overlays(unsigned char *dev_rgba, int w, int h, int pitch, int gpu_id,
                                      const OsdGpuOverlays *overlays)
{
    hipStream_t stream = 0;
    if (!dev_rgba || w <= 0 || h <= 0 || w > pitch / 4 || (pitch % 4) != 0)
        return OSD_GPU_DRAW_UNAVAILABLE;
    int n = overlays->rects && overlays->nrects > 0 ? overlays->nrects : 0;
    int nt = overlays->texts && overlays->ntexts > 0 ? overlays->ntexts : 0;
    int ns = overlays->shapes && overlays->nshapes > 0 ? overlays->nshapes : 0;
    int nb = overlays->blurs && overlays->nblurs > 0 ? overlays->nblurs : 0;
    if (n == 0 && nt == 0 && ns == 0 && nb == 0 && !overlays->clock)
        return 0;
    if (texts_ok(overlays->texts, nt) != 0 ||
        (overlays->clock && texts_ok(overlays->clock, 1) != 0))
        return OSD_GPU_DRAW_UNAVAILABLE;
    if (hipSetDevice(gpu_id) != hipSuccess)
        return OSD_GPU_DRAW_UNAVAILABLE;
    if (nb > 0) {
        uint32_t *scratch = prepare_blur_scratch(overlays->blur_scratch, gpu_id);
        if (!scratch)
            return OSD_GPU_DRAW_UNAVAILABLE;
        for (int i = 0; i < nb; i++)
            if (osd_gpu_draw_blur(dev_rgba, w, h, pitch, &overlays->blurs[i], scratch, stream) !=
                hipSuccess)
                return finish_device_draw(OSD_GPU_DRAW_INCOMPLETE);
    }
    for (int i = 0; i < n; i++) {
        if (osd_gpu_draw_bbox(dev_rgba, w, h, pitch, &overlays->rects[i], stream) != hipSuccess)
            return finish_device_draw(OSD_GPU_DRAW_INCOMPLETE);
    }
    if (nt > 0) {
        if (draw_texts_device(dev_rgba, w, h, pitch, gpu_id, overlays->texts, nt, stream) != 0)
            return finish_device_draw(OSD_GPU_DRAW_INCOMPLETE);
    }
    for (int i = 0; i < ns; i++) {
        if (osd_gpu_draw_shape(dev_rgba, w, h, pitch, &overlays->shapes[i], stream) != hipSuccess)
            return finish_device_draw(OSD_GPU_DRAW_INCOMPLETE);
    }
    if (overlays->clock &&
        draw_texts_device(dev_rgba, w, h, pitch, gpu_id, overlays->clock, 1, stream) != 0)
        return finish_device_draw(OSD_GPU_DRAW_INCOMPLETE);
    return finish_device_draw(0);
}

int osd_gpu_draw_rgba_device(unsigned char *dev_rgba, int w, int h, int pitch, int gpu_id,
                             const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt)
{
    OsdGpuOverlays overlays{};
    overlays.rects = rects;
    overlays.nrects = n;
    overlays.texts = texts;
    overlays.ntexts = nt;
    return osd_gpu_draw_rgba_device_overlays(dev_rgba, w, h, pitch, gpu_id, &overlays) == 0 ? 0
                                                                                            : -1;
}

int osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                      const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt)
{
    uint8_t *dev = NULL;
    size_t pitch = (size_t)w * 4;
    size_t nbytes;
    unsigned char *packed = NULL;
    int need_pack = stride != (int)pitch;
    if (!rgba || w <= 0 || h <= 0)
        return -1;
    if (n < 0)
        n = 0;
    if (nt < 0)
        nt = 0;
    if ((n == 0 || !rects) && (nt == 0 || !texts))
        return 0;
    if (texts_ok(texts, nt) != 0)
        return -1;
    if (hipSetDevice(gpu_id) != hipSuccess)
        return -1;
    if (need_pack) {
        packed = (unsigned char *)malloc(pitch * (size_t)h);
        if (!packed)
            return -1;
        for (int y = 0; y < h; y++)
            memcpy(packed + (size_t)y * pitch, rgba + (size_t)y * (size_t)stride, pitch);
    }
    if (hipMalloc((void **)&dev, pitch * (size_t)h) != hipSuccess) {
        free(packed);
        return -1;
    }
    nbytes = pitch * (size_t)h;
    if (hipMemcpy(dev, packed ? packed : rgba, nbytes, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(dev);
        free(packed);
        return -1;
    }
    g_xfer.frame_h2d_bytes += (uint64_t)nbytes;
    if (osd_gpu_draw_rgba_device(dev, w, h, (int)pitch, gpu_id, rects, n, texts, nt) != 0) {
        (void)hipFree(dev);
        free(packed);
        return -1;
    }
    if (hipMemcpy(packed ? packed : rgba, dev, nbytes, hipMemcpyDeviceToHost) != hipSuccess) {
        (void)hipFree(dev);
        free(packed);
        return -1;
    }
    g_xfer.frame_d2h_bytes += (uint64_t)nbytes;
    (void)hipFree(dev);
    if (packed) {
        for (int y = 0; y < h; y++)
            memcpy(rgba + (size_t)y * (size_t)stride, packed + (size_t)y * pitch, pitch);
        free(packed);
    }
    return 0;
}
