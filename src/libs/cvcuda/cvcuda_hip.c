/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "cvcuda_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
int cvcuda_hip_available(void)
{
    return 0;
}

int cvcuda_hip_alloc(void **p, size_t n)
{
    (void)n;
    if (p)
        *p = NULL;
    return CVCUDA_ERR_DEVICE;
}

void cvcuda_hip_free(void *p)
{
    (void)p;
}

int cvcuda_hip_memcpy(void *dst, const void *src, size_t n, int kind)
{
    (void)dst;
    (void)src;
    (void)n;
    (void)kind;
    return CVCUDA_ERR_DEVICE;
}

int cvcuda_hip_resize(const CvcudaTensor *src, CvcudaTensor *dst, int interp)
{
    (void)src;
    (void)dst;
    (void)interp;
    return CVCUDA_ERR_DEVICE;
}

int cvcuda_hip_cvtcolor(const CvcudaTensor *src, CvcudaTensor *dst, int code)
{
    (void)src;
    (void)dst;
    (void)code;
    return CVCUDA_ERR_DEVICE;
}

int cvcuda_hip_customcrop(const CvcudaTensor *src, CvcudaTensor *dst, int x, int y, int w, int h)
{
    (void)src;
    (void)dst;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    return CVCUDA_ERR_DEVICE;
}

int cvcuda_hip_normalize(const CvcudaTensor *src, CvcudaTensor *dst, const float *base, int nbase,
                         const float *scale, int nscale, int flags, float globalscale,
                         float globalshift, float epsilon)
{
    (void)src;
    (void)dst;
    (void)base;
    (void)nbase;
    (void)scale;
    (void)nscale;
    (void)flags;
    (void)globalscale;
    (void)globalshift;
    (void)epsilon;
    return CVCUDA_ERR_DEVICE;
}

int cvcuda_hip_convertto(const CvcudaTensor *src, CvcudaTensor *dst, float scale, float offset)
{
    (void)src;
    (void)dst;
    (void)scale;
    (void)offset;
    return CVCUDA_ERR_DEVICE;
}

int cvcuda_hip_gaussian(const CvcudaTensor *src, CvcudaTensor *dst, int ksize, float sigma)
{
    (void)src;
    (void)dst;
    (void)ksize;
    (void)sigma;
    return CVCUDA_ERR_DEVICE;
}

int cvcuda_hip_composite(const CvcudaTensor *fg, const CvcudaTensor *bg, const CvcudaTensor *mask,
                         CvcudaTensor *dst)
{
    (void)fg;
    (void)bg;
    (void)mask;
    (void)dst;
    return CVCUDA_ERR_DEVICE;
}

int cvcuda_hip_warp_affine(const CvcudaTensor *src, CvcudaTensor *dst, const float *inv23,
                           int interp)
{
    (void)src;
    (void)dst;
    (void)inv23;
    (void)interp;
    return CVCUDA_ERR_DEVICE;
}
#endif
