/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* A7 accessor shim — Python never mirrors object-meta layout.
 * Links libnvds_meta / libnvdsgst_meta (does not compile A1 sources). */
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "gstnvdsinfer.h"
#include "nvdsgstutils.h"
#include "nvds_latency_meta.h"

#include <gst/gst.h>
#include <stddef.h>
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
void *shim_obj_classifier_list(NvDsObjectMeta *o)
{
    return o ? o->classifier_meta_list : NULL;
}
void *shim_obj_user_list(NvDsObjectMeta *o)
{
    return o ? o->obj_user_meta_list : NULL;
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
void *shim_frame_display_list(NvDsFrameMeta *f)
{
    return f ? f->display_meta_list : NULL;
}
void *shim_frame_user_list(NvDsFrameMeta *f)
{
    return f ? f->frame_user_meta_list : NULL;
}
unsigned shim_frame_batch_id(NvDsFrameMeta *f)
{
    return f ? f->batch_id : 0;
}
int shim_frame_num(NvDsFrameMeta *f)
{
    return f ? f->frame_num : 0;
}
unsigned shim_frame_source_id(NvDsFrameMeta *f)
{
    return f ? f->source_id : 0;
}
unsigned shim_frame_pad_index(NvDsFrameMeta *f)
{
    return f ? f->pad_index : 0;
}
unsigned long long shim_frame_buf_pts(NvDsFrameMeta *f)
{
    return f ? f->buf_pts : 0;
}
void *shim_batch_frame_list(NvDsBatchMeta *b)
{
    return b ? b->frame_meta_list : NULL;
}
void *shim_batch_user_list(NvDsBatchMeta *b)
{
    return b ? b->batch_user_meta_list : NULL;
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

NvDsClassifierMeta *shim_acquire_classifier(NvDsBatchMeta *b)
{
    return b ? nvds_acquire_classifier_meta_from_pool(b) : NULL;
}
void shim_add_classifier(NvDsObjectMeta *o, NvDsClassifierMeta *c)
{
    if (o && c)
        nvds_add_classifier_meta_to_object(o, c);
}
int shim_classifier_unique_id(NvDsClassifierMeta *c)
{
    return c ? c->unique_component_id : 0;
}
void shim_classifier_set_unique_id(NvDsClassifierMeta *c, int id)
{
    if (c)
        c->unique_component_id = id;
}
unsigned shim_classifier_num_labels(NvDsClassifierMeta *c)
{
    return c ? c->num_labels : 0;
}
void *shim_classifier_label_list(NvDsClassifierMeta *c)
{
    return c ? c->label_info_list : NULL;
}
const char *shim_classifier_type(NvDsClassifierMeta *c)
{
    return c ? c->classifier_type : NULL;
}

NvDsLabelInfo *shim_acquire_label(NvDsBatchMeta *b)
{
    return b ? nvds_acquire_label_info_meta_from_pool(b) : NULL;
}
void shim_add_label(NvDsClassifierMeta *c, NvDsLabelInfo *l)
{
    if (c && l)
        nvds_add_label_info_meta_to_classifier(c, l);
}
const char *shim_label_result(NvDsLabelInfo *l)
{
    return l ? l->result_label : NULL;
}
void shim_label_set_result(NvDsLabelInfo *l, const char *s)
{
    if (!l)
        return;
    g_strlcpy(l->result_label, s ? s : "", MAX_LABEL_SIZE);
}
float shim_label_prob(NvDsLabelInfo *l)
{
    return l ? l->result_prob : 0.f;
}
void shim_label_set_prob(NvDsLabelInfo *l, float p)
{
    if (l)
        l->result_prob = p;
}
unsigned shim_label_class_id(NvDsLabelInfo *l)
{
    return l ? l->result_class_id : 0;
}
void shim_label_set_class_id(NvDsLabelInfo *l, unsigned id)
{
    if (l)
        l->result_class_id = id;
}
unsigned shim_label_id(NvDsLabelInfo *l)
{
    return l ? l->label_id : 0;
}
void shim_label_set_id(NvDsLabelInfo *l, unsigned id)
{
    if (l)
        l->label_id = id;
}
unsigned shim_label_num_classes(NvDsLabelInfo *l)
{
    return l ? l->num_classes : 0;
}

NvDsDisplayMeta *shim_acquire_display(NvDsBatchMeta *b)
{
    return b ? nvds_acquire_display_meta_from_pool(b) : NULL;
}
void shim_add_display(NvDsFrameMeta *f, NvDsDisplayMeta *d)
{
    if (f && d)
        nvds_add_display_meta_to_frame(f, d);
}

static unsigned clamp_display_n(unsigned n)
{
    return n > MAX_ELEMENTS_IN_DISPLAY_META ? MAX_ELEMENTS_IN_DISPLAY_META : n;
}

unsigned shim_display_num_rects(NvDsDisplayMeta *d)
{
    return d ? d->num_rects : 0;
}
void shim_display_set_num_rects(NvDsDisplayMeta *d, unsigned n)
{
    if (d)
        d->num_rects = clamp_display_n(n);
}
unsigned shim_display_num_labels(NvDsDisplayMeta *d)
{
    return d ? d->num_labels : 0;
}
void shim_display_set_num_labels(NvDsDisplayMeta *d, unsigned n)
{
    if (d)
        d->num_labels = clamp_display_n(n);
}
unsigned shim_display_num_lines(NvDsDisplayMeta *d)
{
    return d ? d->num_lines : 0;
}
void shim_display_set_num_lines(NvDsDisplayMeta *d, unsigned n)
{
    if (d)
        d->num_lines = clamp_display_n(n);
}
unsigned shim_display_num_arrows(NvDsDisplayMeta *d)
{
    return d ? d->num_arrows : 0;
}
void shim_display_set_num_arrows(NvDsDisplayMeta *d, unsigned n)
{
    if (d)
        d->num_arrows = clamp_display_n(n);
}
unsigned shim_display_num_circles(NvDsDisplayMeta *d)
{
    return d ? d->num_circles : 0;
}
void shim_display_set_num_circles(NvDsDisplayMeta *d, unsigned n)
{
    if (d)
        d->num_circles = clamp_display_n(n);
}

static int display_idx_ok(int i)
{
    return i >= 0 && i < (int)MAX_ELEMENTS_IN_DISPLAY_META;
}

void *shim_display_rect_at(NvDsDisplayMeta *d, int i)
{
    return (d && display_idx_ok(i)) ? (void *)&d->rect_params[i] : NULL;
}
void *shim_display_text_at(NvDsDisplayMeta *d, int i)
{
    return (d && display_idx_ok(i)) ? (void *)&d->text_params[i] : NULL;
}
void *shim_display_line_at(NvDsDisplayMeta *d, int i)
{
    return (d && display_idx_ok(i)) ? (void *)&d->line_params[i] : NULL;
}
void *shim_display_arrow_at(NvDsDisplayMeta *d, int i)
{
    return (d && display_idx_ok(i)) ? (void *)&d->arrow_params[i] : NULL;
}
void *shim_display_circle_at(NvDsDisplayMeta *d, int i)
{
    return (d && display_idx_ok(i)) ? (void *)&d->circle_params[i] : NULL;
}
const char *shim_display_text(NvDsDisplayMeta *d, int i)
{
    if (!d || !display_idx_ok(i))
        return NULL;
    return d->text_params[i].display_text;
}
void shim_display_set_text(NvDsDisplayMeta *d, int i, const char *s)
{
    if (!d || !display_idx_ok(i))
        return;
    g_free(d->text_params[i].display_text);
    d->text_params[i].display_text = g_strdup(s ? s : "");
}

NvDsUserMeta *shim_acquire_user(NvDsBatchMeta *b)
{
    return b ? nvds_acquire_user_meta_from_pool(b) : NULL;
}
void shim_add_user_frame(NvDsFrameMeta *f, NvDsUserMeta *u)
{
    if (f && u)
        nvds_add_user_meta_to_frame(f, u);
}
void shim_add_user_obj(NvDsObjectMeta *o, NvDsUserMeta *u)
{
    if (o && u)
        nvds_add_user_meta_to_obj(o, u);
}
void shim_add_user_batch(NvDsBatchMeta *b, NvDsUserMeta *u)
{
    if (b && u)
        nvds_add_user_meta_to_batch(b, u);
}
void *shim_user_data(NvDsUserMeta *u)
{
    return u ? u->user_meta_data : NULL;
}
void shim_user_set_data(NvDsUserMeta *u, void *p)
{
    if (u)
        u->user_meta_data = p;
}
void *shim_user_base(NvDsUserMeta *u)
{
    return u ? (void *)&u->base_meta : NULL;
}
int shim_base_meta_type(NvDsBaseMeta *b)
{
    return b ? (int)b->meta_type : (int)NVDS_INVALID_META;
}
void shim_base_set_meta_type(NvDsBaseMeta *b, int t)
{
    if (b)
        b->meta_type = (NvDsMetaType)t;
}

int shim_enum_nvdsinfer_segmentation_meta(void)
{
    return (int)NVDSINFER_SEGMENTATION_META;
}
int shim_enum_nvds_user_meta(void)
{
    return (int)NVDS_USER_META;
}
int shim_max_label_size(void)
{
    return MAX_LABEL_SIZE;
}
int shim_max_display_elements(void)
{
    return MAX_ELEMENTS_IN_DISPLAY_META;
}

void *shim_test_alloc_seg(unsigned w, unsigned h, unsigned classes)
{
    NvDsInferSegmentationMeta *m = g_malloc0(sizeof(*m));
    m->width = w;
    m->height = h;
    m->classes = classes;
    if (w && h)
        m->class_map = g_malloc0(sizeof(gint) * w * h);
    return m;
}
void shim_test_seg_set(void *p, unsigned y, unsigned x, int cls)
{
    NvDsInferSegmentationMeta *m = p;
    if (!m || !m->class_map || x >= m->width || y >= m->height)
        return;
    m->class_map[y * m->width + x] = cls;
}
void shim_test_free_seg(void *p)
{
    NvDsInferSegmentationMeta *m = p;
    if (!m)
        return;
    g_free(m->class_map);
    g_free(m);
}
unsigned shim_seg_width(void *p)
{
    NvDsInferSegmentationMeta *m = p;
    return m ? m->width : 0;
}
unsigned shim_seg_height(void *p)
{
    NvDsInferSegmentationMeta *m = p;
    return m ? m->height : 0;
}
unsigned shim_seg_classes(void *p)
{
    NvDsInferSegmentationMeta *m = p;
    return m ? m->classes : 0;
}
int shim_seg_unique_id(void *p)
{
    NvDsInferSegmentationMeta *m = p;
    return m ? m->unique_id : 0;
}
void *shim_seg_class_map(void *p)
{
    NvDsInferSegmentationMeta *m = p;
    return m ? m->class_map : NULL;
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

static void nvbuf_destroy_notify(gpointer p)
{
    NvBufSurfaceDestroy((NvBufSurface *)p);
}

static NvBufSurface *nvbuf_create_mem(unsigned w, unsigned h, unsigned mem)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof p);
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = (NvBufSurfaceMemType)mem;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    return s;
}

NvBufSurface *shim_nvbuf_create(unsigned w, unsigned h)
{
    return nvbuf_create_mem(w, h, NVBUF_MEM_SYSTEM);
}
NvBufSurface *shim_nvbuf_create_mem(unsigned w, unsigned h, unsigned mem)
{
    return nvbuf_create_mem(w, h, mem);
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
void *shim_nvbuf_device_addr(NvBufSurface *s, int index, int plane)
{
    (void)plane;
    if (!s || index < 0 || (uint32_t)index >= s->batchSize)
        return NULL;
    if (s->memType == NVBUF_MEM_SYSTEM)
        return NULL;
    if (s->surfaceList[index].mappedAddr.cudaPtr)
        return s->surfaceList[index].mappedAddr.cudaPtr;
    return s->surfaceList[index].dataPtr;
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

NvBufSurface *shim_gst_buffer_to_nvbuf(void *p)
{
    if (!p || !GST_IS_BUFFER(p))
        return NULL;
    /* The surface attached as buffer qdata comes first. Otherwise a
     * descriptor-sized memory is the NvBufSurface itself, as memory:NVMM
     * buffers carry it (a shallow copy keeps the memory but not the qdata). */
    NvBufSurface *s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(p),
                                                g_quark_from_static_string("nvbufsurface"));
    if (s)
        return s;
    GstMapInfo map;
    if (!gst_buffer_map(GST_BUFFER(p), &map, GST_MAP_READ))
        return NULL;
    s = (map.size == sizeof(NvBufSurface)) ? (NvBufSurface *)map.data : NULL;
    gst_buffer_unmap(GST_BUFFER(p), &map);
    return s;
}

void *shim_test_gst_buffer_with_surface(unsigned w, unsigned h)
{
    NvBufSurface *s = shim_nvbuf_create(w, h);
    if (!s)
        return NULL;
    GstBuffer *buf =
        gst_buffer_new_wrapped_full(0, s, sizeof(*s), 0, sizeof(*s), s, nvbuf_destroy_notify);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    return buf;
}

void *shim_test_gst_buffer_with_raw_surface(unsigned w, unsigned h)
{
    NvBufSurface *s = shim_nvbuf_create(w, h);
    if (!s)
        return NULL;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)w * h * 4, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              s, nvbuf_destroy_notify);
    return buf;
}

/* ---- Header field table ------------------------------------------
 * Offsets and sizes come from the compiler over the frozen headers, so the
 * Python side never hardcodes an offset. kind: i=int32 I=uint32 q=int64
 * Q=uint64 f=float d=double p=pointer s=nested struct. size is the whole
 * member (arrays: n * element). */

typedef struct {
    const char *st;
    const char *field;
    size_t offset;
    size_t size;
    char kind;
} ShimField;

#define SHIM_F(S, fld, k) {#S, #fld, offsetof(S, fld), sizeof(((S *)0)->fld), k}

static const ShimField shim_fields[] = {
    SHIM_F(NvDsBaseMeta, batch_meta, 'p'),
    SHIM_F(NvDsBaseMeta, meta_type, 'i'),
    SHIM_F(NvDsBaseMeta, uContext, 'p'),
    SHIM_F(NvDsBaseMeta, copy_func, 'p'),
    SHIM_F(NvDsBaseMeta, release_func, 'p'),

    SHIM_F(NvDsBatchMeta, base_meta, 's'),
    SHIM_F(NvDsBatchMeta, max_frames_in_batch, 'I'),
    SHIM_F(NvDsBatchMeta, num_frames_in_batch, 'I'),
    SHIM_F(NvDsBatchMeta, misc_batch_info, 'q'),

    SHIM_F(NvDsFrameMeta, base_meta, 's'),
    SHIM_F(NvDsFrameMeta, pad_index, 'I'),
    SHIM_F(NvDsFrameMeta, batch_id, 'I'),
    SHIM_F(NvDsFrameMeta, frame_num, 'i'),
    SHIM_F(NvDsFrameMeta, buf_pts, 'Q'),
    SHIM_F(NvDsFrameMeta, ntp_timestamp, 'Q'),
    SHIM_F(NvDsFrameMeta, source_id, 'I'),
    SHIM_F(NvDsFrameMeta, num_surfaces_per_frame, 'i'),
    SHIM_F(NvDsFrameMeta, source_frame_width, 'I'),
    SHIM_F(NvDsFrameMeta, source_frame_height, 'I'),
    SHIM_F(NvDsFrameMeta, surface_type, 'I'),
    SHIM_F(NvDsFrameMeta, surface_index, 'I'),
    SHIM_F(NvDsFrameMeta, num_obj_meta, 'I'),
    SHIM_F(NvDsFrameMeta, bInferDone, 'i'),
    SHIM_F(NvDsFrameMeta, misc_frame_info, 'q'),
    SHIM_F(NvDsFrameMeta, pipeline_width, 'I'),
    SHIM_F(NvDsFrameMeta, pipeline_height, 'I'),

    SHIM_F(NvDsObjectMeta, base_meta, 's'),
    SHIM_F(NvDsObjectMeta, parent, 'p'),
    SHIM_F(NvDsObjectMeta, unique_component_id, 'i'),
    SHIM_F(NvDsObjectMeta, class_id, 'i'),
    SHIM_F(NvDsObjectMeta, object_id, 'Q'),
    SHIM_F(NvDsObjectMeta, detector_bbox_info, 's'),
    SHIM_F(NvDsObjectMeta, tracker_bbox_info, 's'),
    SHIM_F(NvDsObjectMeta, confidence, 'f'),
    SHIM_F(NvDsObjectMeta, tracker_confidence, 'f'),
    SHIM_F(NvDsObjectMeta, rect_params, 's'),
    SHIM_F(NvDsObjectMeta, mask_params, 's'),
    SHIM_F(NvDsObjectMeta, text_params, 's'),
    SHIM_F(NvDsObjectMeta, misc_obj_info, 'q'),

    SHIM_F(NvDsComp_BboxInfo, org_bbox_coords, 's'),

    SHIM_F(NvBbox_Coords, left, 'f'),
    SHIM_F(NvBbox_Coords, top, 'f'),
    SHIM_F(NvBbox_Coords, width, 'f'),
    SHIM_F(NvBbox_Coords, height, 'f'),

    SHIM_F(NvOSD_ColorParams, red, 'd'),
    SHIM_F(NvOSD_ColorParams, green, 'd'),
    SHIM_F(NvOSD_ColorParams, blue, 'd'),
    SHIM_F(NvOSD_ColorParams, alpha, 'd'),

    SHIM_F(NvOSD_FontParams, font_name, 'p'),
    SHIM_F(NvOSD_FontParams, font_size, 'I'),
    SHIM_F(NvOSD_FontParams, font_color, 's'),

    SHIM_F(NvOSD_TextParams, display_text, 'p'),
    SHIM_F(NvOSD_TextParams, x_offset, 'I'),
    SHIM_F(NvOSD_TextParams, y_offset, 'I'),
    SHIM_F(NvOSD_TextParams, font_params, 's'),
    SHIM_F(NvOSD_TextParams, set_bg_clr, 'i'),
    SHIM_F(NvOSD_TextParams, text_bg_clr, 's'),

    SHIM_F(NvOSD_RectParams, left, 'f'),
    SHIM_F(NvOSD_RectParams, top, 'f'),
    SHIM_F(NvOSD_RectParams, width, 'f'),
    SHIM_F(NvOSD_RectParams, height, 'f'),
    SHIM_F(NvOSD_RectParams, border_width, 'I'),
    SHIM_F(NvOSD_RectParams, border_color, 's'),
    SHIM_F(NvOSD_RectParams, has_bg_color, 'I'),
    SHIM_F(NvOSD_RectParams, reserved, 'I'),
    SHIM_F(NvOSD_RectParams, bg_color, 's'),
    SHIM_F(NvOSD_RectParams, has_color_info, 'i'),
    SHIM_F(NvOSD_RectParams, color_id, 'i'),
    SHIM_F(NvOSD_RectParams, rotation_angle, 'f'),

    SHIM_F(NvOSD_MaskParams, data, 'p'),
    SHIM_F(NvOSD_MaskParams, size, 'I'),
    SHIM_F(NvOSD_MaskParams, threshold, 'f'),
    SHIM_F(NvOSD_MaskParams, width, 'I'),
    SHIM_F(NvOSD_MaskParams, height, 'I'),

    SHIM_F(NvOSD_LineParams, x1, 'I'),
    SHIM_F(NvOSD_LineParams, y1, 'I'),
    SHIM_F(NvOSD_LineParams, x2, 'I'),
    SHIM_F(NvOSD_LineParams, y2, 'I'),
    SHIM_F(NvOSD_LineParams, line_width, 'I'),
    SHIM_F(NvOSD_LineParams, line_color, 's'),

    SHIM_F(NvOSD_ArrowParams, x1, 'I'),
    SHIM_F(NvOSD_ArrowParams, y1, 'I'),
    SHIM_F(NvOSD_ArrowParams, x2, 'I'),
    SHIM_F(NvOSD_ArrowParams, y2, 'I'),
    SHIM_F(NvOSD_ArrowParams, arrow_width, 'I'),
    SHIM_F(NvOSD_ArrowParams, arrow_head, 'i'),
    SHIM_F(NvOSD_ArrowParams, arrow_color, 's'),
    SHIM_F(NvOSD_ArrowParams, reserved, 'I'),

    SHIM_F(NvOSD_CircleParams, xc, 'I'),
    SHIM_F(NvOSD_CircleParams, yc, 'I'),
    SHIM_F(NvOSD_CircleParams, radius, 'I'),
    SHIM_F(NvOSD_CircleParams, circle_color, 's'),
    SHIM_F(NvOSD_CircleParams, has_bg_color, 'I'),
    SHIM_F(NvOSD_CircleParams, bg_color, 's'),
    SHIM_F(NvOSD_CircleParams, circle_width, 'I'),
    SHIM_F(NvOSD_CircleParams, reserved, 'I'),
};

#define SHIM_S(S) {#S, sizeof(S)}
static const struct {
    const char *st;
    size_t size;
} shim_sizes[] = {
    SHIM_S(NvDsBaseMeta),      SHIM_S(NvDsBatchMeta),      SHIM_S(NvDsFrameMeta),
    SHIM_S(NvDsObjectMeta),    SHIM_S(NvDsComp_BboxInfo),  SHIM_S(NvBbox_Coords),
    SHIM_S(NvOSD_ColorParams), SHIM_S(NvOSD_FontParams),   SHIM_S(NvOSD_TextParams),
    SHIM_S(NvOSD_RectParams),  SHIM_S(NvOSD_MaskParams),   SHIM_S(NvOSD_LineParams),
    SHIM_S(NvOSD_ArrowParams), SHIM_S(NvOSD_CircleParams),
};

static const ShimField *shim_field_find(const char *st, const char *field)
{
    if (!st || !field)
        return NULL;
    for (size_t i = 0; i < G_N_ELEMENTS(shim_fields); i++)
        if (!strcmp(shim_fields[i].st, st) && !strcmp(shim_fields[i].field, field))
            return &shim_fields[i];
    return NULL;
}
long shim_field_offset(const char *st, const char *field)
{
    const ShimField *f = shim_field_find(st, field);
    return f ? (long)f->offset : -1;
}
long shim_field_size(const char *st, const char *field)
{
    const ShimField *f = shim_field_find(st, field);
    return f ? (long)f->size : -1;
}
int shim_field_kind(const char *st, const char *field)
{
    const ShimField *f = shim_field_find(st, field);
    return f ? f->kind : 0;
}
long shim_struct_size(const char *st)
{
    if (!st)
        return -1;
    for (size_t i = 0; i < G_N_ELEMENTS(shim_sizes); i++)
        if (!strcmp(shim_sizes[i].st, st))
            return (long)shim_sizes[i].size;
    return -1;
}

/* ---- Strings, buffers, module functions --------------------------- */

/* NvOSD_TextParams.display_text is g_free'd by the meta engine on pool
 * return (display and object metas), so it is g_strdup'd here. */
const char *shim_text_params_get(NvOSD_TextParams *t)
{
    return t ? t->display_text : NULL;
}
void shim_text_params_set(NvOSD_TextParams *t, const char *s)
{
    if (!t)
        return;
    g_free(t->display_text);
    t->display_text = s ? g_strdup(s) : NULL;
}
/* font_name is never freed by the meta engine (string literals in C
 * plugins); interned strings live for the process and are safe to copy. */
const char *shim_intern_string(const char *s)
{
    return s ? g_intern_string(s) : NULL;
}

void *shim_alloc_buffer(size_t size)
{
    return g_malloc0(size ? size : 1);
}
void shim_free_buffer(void *p)
{
    g_free(p);
}

void shim_remove_obj(NvDsFrameMeta *f, NvDsObjectMeta *o)
{
    if (f && o && f->base_meta.batch_meta)
        nvds_remove_obj_meta_from_frame(f, o);
}
int shim_get_user_meta_type(const char *descriptor)
{
    return descriptor ? (int)nvds_get_user_meta_type((gchar *)descriptor) : (int)NVDS_INVALID_META;
}

void *shim_test_gst_buffer_copy(void *buf)
{
    return (buf && GST_IS_BUFFER(buf)) ? gst_buffer_copy(GST_BUFFER(buf)) : NULL;
}

void *shim_test_gst_buffer_new(void)
{
    return gst_buffer_new();
}

void *shim_gst_buffer_add_nvds_meta(void *buffer, void *meta_data, void *user_data, void *copy_func,
                                    void *release_func)
{
    if (!buffer || !GST_IS_BUFFER(buffer))
        return NULL;
    return gst_buffer_add_nvds_meta((GstBuffer *)buffer, meta_data, user_data,
                                    (NvDsMetaCopyFunc)copy_func, (NvDsMetaReleaseFunc)release_func);
}

void *shim_nvds_batch_meta_copy_func(void)
{
    return (void *)nvds_batch_meta_copy_func;
}

void *shim_nvds_batch_meta_release_func(void)
{
    return (void *)nvds_batch_meta_release_func;
}

void shim_configure_source_for_ntp_sync(void *elem)
{
    if (elem)
        configure_source_for_ntp_sync((GstElement *)elem);
}

void *shim_nvds_set_input_system_timestamp(void *buffer, const char *element_name)
{
    if (!buffer || !GST_IS_BUFFER(buffer))
        return NULL;
    return nvds_set_input_system_timestamp((GstBuffer *)buffer, (gchar *)element_name);
}

void shim_nvds_add_reference_timestamp_meta(void *buffer, const char *element_name,
                                            unsigned frame_id)
{
    if (!buffer || !GST_IS_BUFFER(buffer))
        return;
    nvds_add_reference_timestamp_meta((GstBuffer *)buffer, (gchar *)element_name, frame_id);
}

void shim_test_latency_set_ids(void *user_meta, unsigned source_id, unsigned frame_num)
{
    NvDsUserMeta *um = user_meta;
    if (!um || um->base_meta.meta_type != NVDS_LATENCY_MEASUREMENT_META || !um->user_meta_data)
        return;
    NvDsMetaCompLatency *latency = um->user_meta_data;
    latency->source_id = source_id;
    latency->frame_num = frame_num;
}

double shim_test_latency_in_timestamp(void *user_meta)
{
    NvDsUserMeta *um = user_meta;
    if (!um || !um->user_meta_data)
        return 0.0;
    return ((NvDsMetaCompLatency *)um->user_meta_data)->in_system_timestamp;
}

void *shim_test_alloc_tensor(void)
{
    NvDsInferTensorMeta *meta = g_new0(NvDsInferTensorMeta, 1);
    float *buf = g_new(float, 3);
    buf[0] = 0.25f;
    buf[1] = 0.5f;
    buf[2] = 0.75f;
    meta->unique_id = 3;
    meta->num_output_layers = 1;
    meta->output_layers_info = g_new0(NvDsInferLayerInfo, 1);
    meta->output_layers_info[0].dataType = FLOAT;
    meta->output_layers_info[0].layerName = g_strdup("probe");
    meta->output_layers_info[0].inferDims.numDims = 1;
    meta->output_layers_info[0].inferDims.d[0] = 3;
    meta->output_layers_info[0].inferDims.numElements = 3;
    meta->output_layers_info[0].buffer = buf;
    meta->out_buf_ptrs_host = g_new(void *, 1);
    meta->out_buf_ptrs_host[0] = buf;
    meta->out_buf_ptrs_dev = g_new(void *, 1);
    meta->out_buf_ptrs_dev[0] = buf;
    return meta;
}

void shim_test_free_tensor(void *p)
{
    NvDsInferTensorMeta *meta = p;
    if (!meta)
        return;
    if (meta->output_layers_info) {
        g_free((char *)meta->output_layers_info[0].layerName);
        g_free(meta->output_layers_info);
    }
    if (meta->out_buf_ptrs_host)
        g_free(meta->out_buf_ptrs_host[0]);
    g_free(meta->out_buf_ptrs_host);
    g_free(meta->out_buf_ptrs_dev);
    g_free(meta);
}

/* Property-bearing element so configure_source_for_ntp_sync can be observed.
 * fakesrc has no ntp-sync property; the helper must tolerate that too. */
typedef struct {
    GstElement parent;
    gboolean ntp_sync;
} NtpSrc;
typedef struct {
    GstElementClass parent_class;
} NtpSrcClass;

static void ntp_src_set_property(GObject *object, guint prop_id, const GValue *value,
                                 GParamSpec *pspec)
{
    (void)prop_id;
    if (!strcmp(pspec->name, "ntp-sync"))
        ((NtpSrc *)object)->ntp_sync = g_value_get_boolean(value);
}

static void ntp_src_get_property(GObject *object, guint prop_id, GValue *value, GParamSpec *pspec)
{
    (void)prop_id;
    if (!strcmp(pspec->name, "ntp-sync"))
        g_value_set_boolean(value, ((NtpSrc *)object)->ntp_sync);
}

static void ntp_src_init(NtpSrc *src)
{
    src->ntp_sync = FALSE;
}

static void ntp_src_class_init(NtpSrcClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    gobject_class->set_property = ntp_src_set_property;
    gobject_class->get_property = ntp_src_get_property;
    g_object_class_install_property(
        gobject_class, 1,
        g_param_spec_boolean("ntp-sync", "ntp-sync", "NTP sync", FALSE, G_PARAM_READWRITE));
}

G_DEFINE_TYPE(NtpSrc, ntp_src, GST_TYPE_ELEMENT)

void *shim_test_make_ntp_src(void)
{
    return g_object_new(ntp_src_get_type(), NULL);
}

void *shim_test_make_fakesrc(void)
{
    return gst_element_factory_make("fakesrc", NULL);
}

int shim_test_ntp_sync_value(void *elem)
{
    if (!elem || !G_IS_OBJECT(elem))
        return -1;
    if (!g_object_class_find_property(G_OBJECT_GET_CLASS(elem), "ntp-sync"))
        return -1;
    gboolean value = FALSE;
    g_object_get(elem, "ntp-sync", &value, NULL);
    return value ? 1 : 0;
}

void shim_gst_object_unref(void *obj)
{
    if (obj && GST_IS_OBJECT(obj))
        gst_object_unref(obj);
}
