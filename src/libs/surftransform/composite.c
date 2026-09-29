/* SPDX-License-Identifier: Apache-2.0 */
/* NvBufSurfTransformComposite: validate the entire batch before dispatch. */
#include "composite_pixel.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "transform_hip.h"
#ifdef MAINSTREAM_HAVE_VA
#include "../surface/nvbufsurface_priv.h"
#endif

static NvBufSurfTransform_Error describe(const NvBufSurface *s, unsigned index, CompositeImage *im,
                                         int gpu)
{
    const NvBufSurfaceParams *p = &s->surfaceList[index];
    int bpp = cp_bpp(p->colorFormat), planes = cp_nv12(p->colorFormat) ? 2 : 1;
    if (!bpp || p->layout != NVBUF_LAYOUT_PITCH)
        return NvBufSurfTransformError_Unsupported;
    if (!p->width || !p->height || p->width > INT_MAX / 2 || p->height > INT_MAX / 2 ||
        p->planeParams.num_planes != (unsigned)planes)
        return NvBufSurfTransformError_Invalid_Params;
    switch (s->memType) {
        case NVBUF_MEM_SYSTEM:
        case NVBUF_MEM_CUDA_PINNED:
            im->device = 0;
            break;
        case NVBUF_MEM_DEFAULT:
        case NVBUF_MEM_CUDA_DEVICE:
        case NVBUF_MEM_CUDA_UNIFIED:
            im->device = 1;
            if (s->gpuId != (unsigned)gpu)
                return NvBufSurfTransformError_Invalid_Params;
            break;
        default:
            return NvBufSurfTransformError_Unsupported;
    }
    im->format = p->colorFormat;
    im->width = p->width;
    im->height = p->height;
#ifdef MAINSTREAM_HAVE_VA
    /* Only dereference private storage after the live-fd registry identifies
     * this exact surface. Caller-owned public HIP descriptors have no tail.
     * VA maps each plane separately: dataPtr + exported offset is not valid
     * for a multi-object import or a nonzero first-plane offset. */
    void *owner = NULL;
    NvVaSurface *va = NULL;
    if (im->device && p->bufferDesc <= INT_MAX &&
        NvBufSurfaceFromFd((int)p->bufferDesc, &owner) == 0 && owner == s) {
        NvBufBatch *batch = nvbuf_batch_from_pub(owner);
        if (index < batch->nitem)
            va = batch->items[index].va;
    }
#endif
    for (int k = 0; k < planes; ++k) {
        unsigned w = k ? (p->width + 1) / 2 : p->width, h = k ? (p->height + 1) / 2 : p->height;
        unsigned pixel_size = k ? 2 : (unsigned)bpp;
        size_t row = (size_t)w * pixel_size, pitch = p->planeParams.pitch[k];
        if (pitch < row || p->planeParams.width[k] < w || p->planeParams.height[k] < h ||
            p->planeParams.bytesPerPix[k] != pixel_size || pitch > SIZE_MAX / h ||
            p->planeParams.psize[k] < pitch * h)
            return NvBufSurfTransformError_Invalid_Params;
        im->pitch[k] = pitch;
        im->bytes[k] = pitch * h;
#ifdef MAINSTREAM_HAVE_VA
        if (va) {
            void *ptr = NULL;
            if (nv_va_surface_hip_acquire(va, &ptr, k) != NV_VA_OK || !ptr)
                return NvBufSurfTransformError_Execution_Error;
            im->plane[k] = ptr;
            im->device = 2; /* native DMABUF import, bound to surface gpuId */
            continue;
        }
#endif
        if (p->dataPtr) {
            size_t off = p->planeParams.offset[k];
            if (off > p->dataSize || im->bytes[k] > p->dataSize - off ||
                (uintptr_t)p->dataPtr > UINTPTR_MAX - off - im->bytes[k])
                return NvBufSurfTransformError_Invalid_Params;
            im->plane[k] = (unsigned char *)p->dataPtr + off;
        }
        else if (!im->device && p->mappedAddr.addr[k])
            im->plane[k] = p->mappedAddr.addr[k];
        else
            return NvBufSurfTransformError_Invalid_Params;
    }
    return NvBufSurfTransformError_Success;
}
static int valid_rect(NvBufSurfTransformRect r, const CompositeImage *im)
{
    if (!r.width || !r.height || r.left >= im->width || r.top >= im->height ||
        r.width > im->width - r.left || r.height > im->height - r.top)
        return 0;
    /* Shared chroma cannot describe a partial 2x2 cell without changing its
     * neighbour outside the requested rectangle. Reject unaligned NV12 ROIs. */
    return !cp_nv12(im->format) || ((r.left | r.top | r.width | r.height) & 1) == 0;
}
static int overlaps(const CompositeImage *s, const CompositeImage *d)
{
    for (int i = 0; i < (cp_nv12(s->format) ? 2 : 1); ++i)
        for (int k = 0; k < (cp_nv12(d->format) ? 2 : 1); ++k) {
            uintptr_t a = (uintptr_t)s->plane[i], b = (uintptr_t)d->plane[k];
            if (a <= b ? b - a < s->bytes[i] : a - b < d->bytes[k])
                return 1;
        }
    return 0;
}
NvBufSurfTransform_Error NvBufSurfTransformComposite(NvBufSurface *src, NvBufSurface *dst,
                                                     NvBufSurfTransformCompositeParams *p)
{
    if (!src || !dst || !p || !src->surfaceList || !dst->surfaceList || !p->src_comp_rect ||
        !p->dst_comp_rect || !dst->batchSize || !p->input_buf_count ||
        p->input_buf_count > src->batchSize || src->numFilled > src->batchSize ||
        p->input_buf_count > src->numFilled || !(p->composite_flag & NVBUFSURF_TRANSFORM_COMPOSITE))
        return NvBufSurfTransformError_Invalid_Params;
    if (p->composite_flag & ~(NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_COMPOSITE_FILTER))
        return NvBufSurfTransformError_Unsupported;
    int filter = (p->composite_flag & NVBUFSURF_TRANSFORM_COMPOSITE_FILTER)
                     ? p->composite_filter
                     : NvBufSurfTransformInter_Default;
    if (filter < 0 || filter > NvBufSurfTransformInter_Default)
        return NvBufSurfTransformError_Invalid_Params;
    NvBufSurfTransformConfigParams session;
    NvBufSurfTransformGetSessionParams(&session);
    if (session.compute_mode == NvBufSurfTransformCompute_VIC)
        return NvBufSurfTransformError_Unsupported;
    if (session.gpu_id < 0)
        return NvBufSurfTransformError_Invalid_Params;
    unsigned n = p->input_buf_count;
    CompositeJob *jobs = calloc(n, sizeof(*jobs));
    if (!jobs)
        return NvBufSurfTransformError_Execution_Error;
    CompositeImage out = {0};
    NvBufSurfTransform_Error e = describe(dst, 0, &out, session.gpu_id);
    int device = out.device;
    if (e != 0)
        goto done;
    for (unsigned i = 0; i < n; ++i) {
        e = describe(src, i, &jobs[i].src, session.gpu_id);
        if (e != 0)
            goto done;
        jobs[i].dst = out;
        jobs[i].sr = p->src_comp_rect[i];
        jobs[i].dr = p->dst_comp_rect[i];
        jobs[i].filter = filter;
        if (!valid_rect(jobs[i].sr, &jobs[i].src) || !valid_rect(jobs[i].dr, &out)) {
            e = NvBufSurfTransformError_ROI_Error;
            goto done;
        }
        if (overlaps(&jobs[i].src, &out)) {
            e = NvBufSurfTransformError_Invalid_Params;
            goto done;
        }
        device |= jobs[i].src.device;
    }
#ifdef MAINSTREAM_HAVE_HIP
    /* Explicit GPU requests must not silently succeed through a CPU fallback.
     * Default host-only work stays available on machines without a HIP device. */
    if (device || session.compute_mode == NvBufSurfTransformCompute_GPU || nvbst_hip_available()) {
        e = nvbst_composite_hip(jobs, n, session.gpu_id, session.cuda_stream) == 0
                ? NvBufSurfTransformError_Success
                : NvBufSurfTransformError_Execution_Error;
        goto done;
    }
#else
    if (device || session.compute_mode == NvBufSurfTransformCompute_GPU) {
        e = NvBufSurfTransformError_Unsupported;
        goto done;
    }
#endif
    for (unsigned i = 0; i < n; ++i)
        for (unsigned y = 0; y < jobs[i].dr.height; ++y)
            for (unsigned x = 0; x < jobs[i].dr.width; ++x)
                cp_pixel(&jobs[i], x, y);
    e = NvBufSurfTransformError_Success;
done:
    free(jobs);
    return e;
}

NvBufSurfTransform_Error nvbst_multi_composite(NvBufSurface **src, NvBufSurface *dst,
                                               NvBufSurfTransformCompositeBlendParamsEx *p)
{
    if (!src || !dst || !p || !dst->surfaceList || !p->src_comp_rect || !p->dst_comp_rect ||
        !p->params.input_buf_count || dst->batchSize != 1 || dst->numFilled > 1)
        return NvBufSurfTransformError_Invalid_Params;
    unsigned n = p->params.input_buf_count;
    unsigned flags = p->params.composite_blend_flag;
    if (flags & ~(NVBUFSURF_TRANSFORM_COMPOSITE | NVBUFSURF_TRANSFORM_BLEND |
                  NVBUFSURF_TRANSFORM_COMPOSITE_FILTER))
        return NvBufSurfTransformError_Unsupported;
    if (!(flags & NVBUFSURF_TRANSFORM_COMPOSITE))
        return NvBufSurfTransformError_Invalid_Params;
    NvBufSurfTransformConfigParams session;
    NvBufSurfTransformGetSessionParams(&session);
    if (session.compute_mode == NvBufSurfTransformCompute_VIC)
        return NvBufSurfTransformError_Unsupported;
    if (session.gpu_id < 0)
        return NvBufSurfTransformError_Invalid_Params;
    CompositeJob *jobs = calloc(n, sizeof(*jobs));
    if (!jobs)
        return NvBufSurfTransformError_Execution_Error;
    CompositeImage out = {0};
    NvBufSurfTransform_Error e = describe(dst, 0, &out, session.gpu_id);
    int device = out.device;
    if (e != NvBufSurfTransformError_Success)
        goto done;
    for (unsigned i = 0; i < n; ++i) {
        if (!src[i] || !src[i]->surfaceList || src[i]->batchSize != 1 || src[i]->numFilled > 1) {
            e = NvBufSurfTransformError_Invalid_Params;
            goto done;
        }
        e = describe(src[i], 0, &jobs[i].src, session.gpu_id);
        if (e != NvBufSurfTransformError_Success)
            goto done;
        jobs[i].dst = out;
        jobs[i].sr = p->src_comp_rect[i];
        jobs[i].dr = p->dst_comp_rect[i];
        jobs[i].filter = (flags & NVBUFSURF_TRANSFORM_COMPOSITE_FILTER)
                             ? (p->composite_blend_filter ? p->composite_blend_filter[i]
                                                          : p->params.composite_blend_filter)
                             : NvBufSurfTransformInter_Default;
        if (jobs[i].filter < NvBufSurfTransformInter_Nearest ||
            jobs[i].filter > NvBufSurfTransformInter_Default) {
            e = NvBufSurfTransformError_Invalid_Params;
            goto done;
        }
        jobs[i].alpha = 1.0f;
        if (flags & NVBUFSURF_TRANSFORM_BLEND) {
            if (p->params.perform_blending && p->params.perform_blending[i] > 1) {
                e = NvBufSurfTransformError_Invalid_Params;
                goto done;
            }
            jobs[i].blend = !p->params.perform_blending || p->params.perform_blending[i];
            if (jobs[i].blend) {
                jobs[i].alpha = p->alpha ? p->alpha[i] : 1.0f;
                if (!isfinite(jobs[i].alpha) || jobs[i].alpha < 0.0f || jobs[i].alpha > 1.0f) {
                    e = NvBufSurfTransformError_Invalid_Params;
                    goto done;
                }
            }
        }
        if (jobs[i].blend && p->params.color_bg) {
            const NvBufSurfTransform_ColorParams *bg = &p->params.color_bg[i];
            const double color[4] = {bg->red, bg->green, bg->blue, bg->alpha};
            for (int c = 0; c < 4; ++c) {
                if (!isfinite(color[c]) || color[c] < 0.0 || color[c] > 1.0) {
                    e = NvBufSurfTransformError_Invalid_Params;
                    goto done;
                }
                jobs[i].color_bg[c] = (float)(color[c] * 255.0);
            }
            jobs[i].has_color_bg = 1;
        }
        if (!valid_rect(jobs[i].sr, &jobs[i].src) || !valid_rect(jobs[i].dr, &out)) {
            e = NvBufSurfTransformError_ROI_Error;
            goto done;
        }
        if (overlaps(&jobs[i].src, &out)) {
            e = NvBufSurfTransformError_Invalid_Params;
            goto done;
        }
        device |= jobs[i].src.device;
    }
#ifdef MAINSTREAM_HAVE_HIP
    if (device || session.compute_mode == NvBufSurfTransformCompute_GPU || nvbst_hip_available()) {
        e = nvbst_composite_hip(jobs, n, session.gpu_id, session.cuda_stream) == 0
                ? NvBufSurfTransformError_Success
                : NvBufSurfTransformError_Execution_Error;
        goto done;
    }
#else
    if (device || session.compute_mode == NvBufSurfTransformCompute_GPU) {
        e = NvBufSurfTransformError_Unsupported;
        goto done;
    }
#endif
    unsigned char *snapshot[2] = {NULL, NULL};
    if (cp_nv12(out.format)) {
        for (unsigned i = 0; i < n; ++i)
            if (jobs[i].blend && jobs[i].alpha < 1.0f && !jobs[i].has_color_bg) {
                for (int plane = 0; plane < 2; ++plane) {
                    snapshot[plane] = malloc(out.bytes[plane]);
                    if (!snapshot[plane]) {
                        free(snapshot[0]);
                        free(snapshot[1]);
                        e = NvBufSurfTransformError_Execution_Error;
                        goto done;
                    }
                }
                break;
            }
    }
    for (unsigned i = 0; i < n; ++i) {
        if (snapshot[0] && jobs[i].blend && jobs[i].alpha < 1.0f && !jobs[i].has_color_bg) {
            jobs[i].background = out;
            for (int plane = 0; plane < 2; ++plane) {
                memcpy(snapshot[plane], out.plane[plane], out.bytes[plane]);
                jobs[i].background.plane[plane] = snapshot[plane];
            }
        }
        for (unsigned y = 0; y < jobs[i].dr.height; ++y)
            for (unsigned x = 0; x < jobs[i].dr.width; ++x)
                cp_pixel(&jobs[i], x, y);
    }
    free(snapshot[0]);
    free(snapshot[1]);
    e = NvBufSurfTransformError_Success;
done:
    free(jobs);
    return e;
}
