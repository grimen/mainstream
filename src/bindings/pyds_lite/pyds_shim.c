/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* A7 accessor shim — Python never mirrors object-meta layout.
 * Links libnvds_meta / libnvdsgst_meta (does not compile A1 sources). */
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"

#include <gst/gst.h>
#include <string.h>

__attribute__((constructor)) static void pyds_shim_gst_init(void)
{
    gst_init(NULL, NULL);
}

const char *shim_obj_label(NvDsObjectMeta *o)
{
    return o ? o->obj_label : NULL;
}
void shim_obj_set_label(NvDsObjectMeta *o, const char *s)
{
    if (!o)
        return;
    g_strlcpy(o->obj_label, s ? s : "", MAX_LABEL_SIZE);
}
int shim_obj_class_id(NvDsObjectMeta *o)
{
    return o ? o->class_id : 0;
}
void shim_obj_set_class_id(NvDsObjectMeta *o, int id)
{
    if (o)
        o->class_id = id;
}
unsigned long long shim_obj_object_id(NvDsObjectMeta *o)
{
    return o ? o->object_id : 0;
}
float shim_obj_confidence(NvDsObjectMeta *o)
{
    return o ? o->confidence : 0.f;
}
void shim_obj_bbox(NvDsObjectMeta *o, float *out)
{
    if (!o || !out)
        return;
    out[0] = o->rect_params.left;
    out[1] = o->rect_params.top;
    out[2] = o->rect_params.width;
    out[3] = o->rect_params.height;
}
void shim_obj_set_bbox(NvDsObjectMeta *o, const float *in)
{
    if (!o || !in)
        return;
    o->rect_params.left = in[0];
    o->rect_params.top = in[1];
    o->rect_params.width = in[2];
    o->rect_params.height = in[3];
}
void *shim_obj_rect_params(NvDsObjectMeta *o)
{
    return o ? (void *)&o->rect_params : NULL;
}
void *shim_list_data(void *list_node)
{
    return list_node ? ((GList *)list_node)->data : NULL;
}
void *shim_list_next(void *list_node)
{
    return list_node ? (void *)((GList *)list_node)->next : NULL;
}
NvDsBatchMeta *shim_create_batch(unsigned n)
{
    return nvds_create_batch_meta(n);
}
NvDsFrameMeta *shim_acquire_frame(NvDsBatchMeta *b)
{
    return b ? nvds_acquire_frame_meta_from_pool(b) : NULL;
}
void shim_add_frame(NvDsBatchMeta *b, NvDsFrameMeta *f)
{
    if (b && f)
        nvds_add_frame_meta_to_batch(b, f);
}
NvDsObjectMeta *shim_acquire_obj(NvDsBatchMeta *b)
{
    return b ? nvds_acquire_obj_meta_from_pool(b) : NULL;
}
void shim_add_obj(NvDsFrameMeta *f, NvDsObjectMeta *o, NvDsObjectMeta *p)
{
    if (f && o)
        nvds_add_obj_meta_to_frame(f, o, p);
}
void *shim_frame_obj_list(NvDsFrameMeta *f)
{
    return f ? f->obj_meta_list : NULL;
}
unsigned shim_frame_num_objs(NvDsFrameMeta *f)
{
    return f ? f->num_obj_meta : 0;
}
void *shim_batch_frame_list(NvDsBatchMeta *b)
{
    return b ? b->frame_meta_list : NULL;
}
int shim_destroy_batch(NvDsBatchMeta *b)
{
    return b ? nvds_destroy_batch_meta(b) : 1;
}
void shim_acquire_meta_lock(NvDsBatchMeta *b)
{
    if (b)
        nvds_acquire_meta_lock(b);
}
void shim_release_meta_lock(NvDsBatchMeta *b)
{
    if (b)
        nvds_release_meta_lock(b);
}

void *shim_test_gst_buffer_with_batch(unsigned n)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(n);
    if (!b)
        return NULL;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
    if (!buf) {
        nvds_destroy_batch_meta(b);
        return NULL;
    }
    gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func, nvds_batch_meta_release_func);
    return buf;
}
void *shim_gst_buffer_get_nvds_batch_meta(void *buf)
{
    return buf ? gst_buffer_get_nvds_batch_meta((GstBuffer *)buf) : NULL;
}
void shim_gst_buffer_unref(void *buf)
{
    if (buf)
        gst_buffer_unref((GstBuffer *)buf);
}

NvBufSurface *shim_nvbuf_create(unsigned w, unsigned h)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof p);
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    return s;
}
int shim_nvbuf_destroy(NvBufSurface *s)
{
    return s ? NvBufSurfaceDestroy(s) : 0;
}
int shim_nvbuf_map(NvBufSurface *s, int index)
{
    return s ? NvBufSurfaceMap(s, index, -1, NVBUF_MAP_READ_WRITE) : -1;
}
int shim_nvbuf_unmap(NvBufSurface *s, int index)
{
    return s ? NvBufSurfaceUnMap(s, index, -1) : -1;
}
void *shim_nvbuf_addr(NvBufSurface *s, int index, int plane)
{
    if (!s || index < 0 || (uint32_t)index >= s->batchSize)
        return NULL;
    return s->surfaceList[index].mappedAddr.addr[plane];
}
unsigned shim_nvbuf_width(NvBufSurface *s, int index)
{
    return (!s || index < 0) ? 0 : s->surfaceList[index].width;
}
unsigned shim_nvbuf_height(NvBufSurface *s, int index)
{
    return (!s || index < 0) ? 0 : s->surfaceList[index].height;
}
unsigned shim_nvbuf_pitch(NvBufSurface *s, int index, int plane)
{
    if (!s || index < 0)
        return 0;
    return s->surfaceList[index].planeParams.pitch[plane];
}
unsigned shim_nvbuf_bpp(NvBufSurface *s, int index, int plane)
{
    if (!s || index < 0)
        return 0;
    return s->surfaceList[index].planeParams.bytesPerPix[plane];
}
unsigned shim_nvbuf_memtype(NvBufSurface *s)
{
    return s ? (unsigned)s->memType : 0;
}
