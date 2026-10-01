/* SPDX-License-Identifier: Apache-2.0 */
#include "nvbufsurface.h"
int other_create(NvBufSurface **s)
{
    NvBufSurfaceCreateParams p = {0};
    p.width = p.height = 4;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    return NvBufSurfaceCreate(s, 1, &p);
}
int other_lookup(int fd, void **out)
{
    return NvBufSurfaceFromFd(fd, out);
}
