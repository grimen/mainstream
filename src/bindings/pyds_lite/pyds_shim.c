/* SPDX-License-Identifier: Apache-2.0 */
/* A7 v0: field-accessor shim so Python needs no struct-layout mirroring.
 * Views are read/write through these only — ABI truth stays in the C headers. */
#include "nvdsmeta.h"
const char *shim_obj_label(NvDsObjectMeta *o)
{
    return o->obj_label;
}
void shim_obj_set_label(NvDsObjectMeta *o, const char *s)
{
    g_strlcpy(o->obj_label, s, MAX_LABEL_SIZE);
}
int shim_obj_class_id(NvDsObjectMeta *o)
{
    return o->class_id;
}
unsigned long long shim_obj_object_id(NvDsObjectMeta *o)
{
    return o->object_id;
}
float shim_obj_confidence(NvDsObjectMeta *o)
{
    return o->confidence;
}
void shim_obj_bbox(NvDsObjectMeta *o, float *out)
{
    out[0] = o->rect_params.left;
    out[1] = o->rect_params.top;
    out[2] = o->rect_params.width;
    out[3] = o->rect_params.height;
}
void *shim_list_data(void *list_node)
{
    return ((GList *)list_node)->data;
}
void *shim_list_next(void *list_node)
{
    return (void *)((GList *)list_node)->next;
}
/* re-export thin wrappers so the module needs no glib symbols */
NvDsBatchMeta *shim_create_batch(unsigned n)
{
    return nvds_create_batch_meta(n);
}
NvDsFrameMeta *shim_acquire_frame(NvDsBatchMeta *b)
{
    return nvds_acquire_frame_meta_from_pool(b);
}
void shim_add_frame(NvDsBatchMeta *b, NvDsFrameMeta *f)
{
    nvds_add_frame_meta_to_batch(b, f);
}
NvDsObjectMeta *shim_acquire_obj(NvDsBatchMeta *b)
{
    return nvds_acquire_obj_meta_from_pool(b);
}
void shim_add_obj(NvDsFrameMeta *f, NvDsObjectMeta *o, NvDsObjectMeta *p)
{
    nvds_add_obj_meta_to_frame(f, o, p);
}
void *shim_frame_obj_list(NvDsFrameMeta *f)
{
    return f->obj_meta_list;
}
unsigned shim_frame_num_objs(NvDsFrameMeta *f)
{
    return f->num_obj_meta;
}
int shim_destroy_batch(NvDsBatchMeta *b)
{
    return nvds_destroy_batch_meta(b);
}

#include "nvbufsurface.h"

NvBufSurface *shim_nvbuf_create(unsigned w, unsigned h)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = {0};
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
    return NvBufSurfaceDestroy(s);
}
int shim_nvbuf_map(NvBufSurface *s, int index)
{
    return NvBufSurfaceMap(s, index, -1, NVBUF_MAP_READ_WRITE);
}
int shim_nvbuf_unmap(NvBufSurface *s, int index)
{
    return NvBufSurfaceUnMap(s, index, -1);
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
