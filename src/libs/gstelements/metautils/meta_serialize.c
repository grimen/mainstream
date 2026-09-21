/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Built-in CPU serialization of NvDs object labels/bboxes into GstVideoSEIMeta.
 * Used when serialize-lib / deserialize-lib are unset (v1; no NVIDIA .so).
 */
#include "meta_serialize.h"

#include <string.h>

#include "gstnvdsmeta.h"
#include "gstnvdsseimeta.h"

#define MAGIC_N 0x4Eu
#define MAGIC_D 0x44u
#define MAGIC_S 0x53u
#define MAGIC_M 0x4Du
#define SER_VERSION 1u

static void put_u32(GByteArray *a, guint32 v)
{
    guint32 le = GUINT32_TO_LE(v);
    g_byte_array_append(a, (const guint8 *)&le, 4);
}

static void put_u64(GByteArray *a, guint64 v)
{
    guint64 le = GUINT64_TO_LE(v);
    g_byte_array_append(a, (const guint8 *)&le, 8);
}

static void put_f32(GByteArray *a, gfloat v)
{
    guint32 bits;
    memcpy(&bits, &v, sizeof(bits));
    put_u32(a, bits);
}

static gboolean need(const guint8 *p, const guint8 *end, gsize n)
{
    return p && end && (gsize)(end - p) >= n;
}

static gboolean take_u32(const guint8 **p, const guint8 *end, guint32 *out)
{
    guint32 le;
    if (!need(*p, end, 4))
        return FALSE;
    memcpy(&le, *p, 4);
    *out = GUINT32_FROM_LE(le);
    *p += 4;
    return TRUE;
}

static gboolean take_u64(const guint8 **p, const guint8 *end, guint64 *out)
{
    guint64 le;
    if (!need(*p, end, 8))
        return FALSE;
    memcpy(&le, *p, 8);
    *out = GUINT64_FROM_LE(le);
    *p += 8;
    return TRUE;
}

static gboolean take_f32(const guint8 **p, const guint8 *end, gfloat *out)
{
    guint32 bits;
    if (!take_u32(p, end, &bits))
        return FALSE;
    memcpy(out, &bits, sizeof(*out));
    return TRUE;
}

void nvds_meta_serialize_builtin(GstBuffer *buf)
{
    NvDsBatchMeta *batch;
    NvDsMetaList *lf, *lo;
    GByteArray *a;
    GstVideoSEIMeta *sei;
    guint32 n_frames = 0;

    if (!buf)
        return;
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return;

    for (lf = batch->frame_meta_list; lf; lf = lf->next)
        n_frames++;

    a = g_byte_array_new();
    g_byte_array_append(a, (const guint8 *)"NDSM", 4);
    put_u32(a, SER_VERSION);
    put_u32(a, n_frames);
    for (lf = batch->frame_meta_list; lf; lf = lf->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)lf->data;
        guint32 n_obj = 0;
        for (lo = f->obj_meta_list; lo; lo = lo->next)
            n_obj++;
        put_u32(a, f->source_id);
        put_u32(a, f->frame_num);
        put_u64(a, f->buf_pts);
        put_u32(a, n_obj);
        for (lo = f->obj_meta_list; lo; lo = lo->next) {
            NvDsObjectMeta *o = (NvDsObjectMeta *)lo->data;
            gchar label[MAX_LABEL_SIZE];
            memset(label, 0, sizeof(label));
            g_strlcpy(label, o->obj_label, MAX_LABEL_SIZE);
            put_u32(a, (guint32)o->unique_component_id);
            put_u32(a, (guint32)o->class_id);
            put_f32(a, o->confidence);
            put_f32(a, o->rect_params.left);
            put_f32(a, o->rect_params.top);
            put_f32(a, o->rect_params.width);
            put_f32(a, o->rect_params.height);
            g_byte_array_append(a, (const guint8 *)label, MAX_LABEL_SIZE);
        }
    }

    sei = gst_buffer_get_video_sei_meta(buf);
    if (!sei)
        sei = gst_buffer_add_video_sei_meta(buf);
    if (!sei) {
        g_byte_array_free(a, TRUE);
        return;
    }
    g_free(sei->sei_metadata_ptr);
    sei->sei_metadata_type = (guint)GST_USER_SEI_META;
    sei->sei_metadata_size = a->len;
    sei->sei_metadata_ptr = g_byte_array_free(a, FALSE);
}

void nvds_meta_deserialize_builtin(GstBuffer *buf)
{
    GstVideoSEIMeta *sei;
    const guint8 *p, *end;
    guint32 version = 0, n_frames = 0, i;
    NvDsBatchMeta *batch;
    NvDsMeta *existing;

    if (!buf)
        return;
    sei = gst_buffer_get_video_sei_meta(buf);
    if (!sei || !sei->sei_metadata_ptr || sei->sei_metadata_size < 12)
        return;
    p = (const guint8 *)sei->sei_metadata_ptr;
    end = p + sei->sei_metadata_size;
    if (!need(p, end, 4) || p[0] != MAGIC_N || p[1] != MAGIC_D || p[2] != MAGIC_S ||
        p[3] != MAGIC_M)
        return;
    p += 4;
    if (!take_u32(&p, end, &version) || version != SER_VERSION)
        return;
    if (!take_u32(&p, end, &n_frames))
        return;

    while ((existing = gst_buffer_get_nvds_meta(buf)) != NULL)
        gst_buffer_remove_meta(buf, (GstMeta *)existing);

    batch = nvds_create_batch_meta(n_frames > 0 ? n_frames : 1);
    for (i = 0; i < n_frames; i++) {
        guint32 source_id = 0, frame_num = 0, n_obj = 0, j;
        guint64 pts = 0;
        NvDsFrameMeta *f;
        if (!take_u32(&p, end, &source_id) || !take_u32(&p, end, &frame_num) ||
            !take_u64(&p, end, &pts) || !take_u32(&p, end, &n_obj))
            break;
        f = nvds_acquire_frame_meta_from_pool(batch);
        f->source_id = source_id;
        f->frame_num = frame_num;
        f->buf_pts = pts;
        nvds_add_frame_meta_to_batch(batch, f);
        for (j = 0; j < n_obj; j++) {
            guint32 uid = 0, cid = 0;
            gfloat conf = 0, left = 0, top = 0, width = 0, height = 0;
            NvDsObjectMeta *o;
            if (!take_u32(&p, end, &uid) || !take_u32(&p, end, &cid) || !take_f32(&p, end, &conf) ||
                !take_f32(&p, end, &left) || !take_f32(&p, end, &top) ||
                !take_f32(&p, end, &width) || !take_f32(&p, end, &height) ||
                !need(p, end, MAX_LABEL_SIZE))
                break;
            o = nvds_acquire_obj_meta_from_pool(batch);
            o->unique_component_id = (gint)uid;
            o->class_id = (gint)cid;
            o->confidence = conf;
            o->rect_params.left = left;
            o->rect_params.top = top;
            o->rect_params.width = width;
            o->rect_params.height = height;
            memcpy(o->obj_label, p, MAX_LABEL_SIZE);
            o->obj_label[MAX_LABEL_SIZE - 1] = '\0';
            p += MAX_LABEL_SIZE;
            nvds_add_obj_meta_to_frame(f, o, NULL);
        }
    }
    gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
}
