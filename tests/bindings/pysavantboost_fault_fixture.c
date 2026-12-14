/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Helper fixture building GstBuffers with synthetic NvBufSurface pointer layouts. */
#include <gst/gst.h>
#include <nvbufsurface.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    NvBufSurface surf;
    NvBufSurfaceParams params;
    NvBufSurfaceCudaBuffer cuda_buf;
    unsigned char pixels[64];
} FakeSurfaceWrap;

static void free_wrap(gpointer p)
{
    free(p);
}

/* mode:
 *  0 = dataPtr set (host)
 *  1 = dataPtr=NULL, cudaBuffer->dataPtr set
 *  2 = dataPtr=NULL, cudaBuffer=NULL, mappedAddr.cudaPtr set
 *  3 = dataPtr=NULL, cudaBuffer=NULL, mappedAddr.cudaPtr=NULL, mappedAddr.addr[0] set
 *  4 = all pointers NULL
 */
void *sb_make_surface_buffer(int mode, int via_qdata)
{
    static int inited = 0;
    if (!inited) {
        gst_init(NULL, NULL);
        inited = 1;
    }
    FakeSurfaceWrap *w = (FakeSurfaceWrap *)calloc(1, sizeof(*w));
    if (!w)
        return NULL;
    w->surf.batchSize = 1;
    w->surf.numFilled = 1;
    w->surf.surfaceList = &w->params;
    w->params.width = 4;
    w->params.height = 4;
    w->params.pitch = 16;
    w->params.dataSize = sizeof(w->pixels);
    if (mode == 0) {
        w->params.dataPtr = w->pixels;
    }
    else if (mode == 1) {
        w->cuda_buf.dataPtr = w->pixels;
        w->params.cudaBuffer = &w->cuda_buf;
    }
    else if (mode == 2) {
        w->params.mappedAddr.cudaPtr = w->pixels;
    }
    else if (mode == 3) {
        w->params.mappedAddr.addr[0] = w->pixels;
    }

    if (via_qdata) {
        GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf),
                                  g_quark_from_static_string("nvbufsurface"), &w->surf, free_wrap);
        return buf;
    }
    return gst_buffer_new_wrapped_full(0, &w->surf, sizeof(w->surf), 0, sizeof(w->surf), w,
                                       free_wrap);
}

void sb_unref_buffer(void *buf)
{
    if (buf)
        gst_buffer_unref((GstBuffer *)buf);
}
