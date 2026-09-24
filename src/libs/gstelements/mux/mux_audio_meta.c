/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Audio batch meta for nvstreammux (#336). Shape from includes/nvds_audio_meta.h
 * and the fork's audio batch path (gstnvstreammux.cpp: batch meta attached as
 * NVDS_BATCH_GST_META, max_frames_in_batch = batch size; frame metas listed in
 * frame_meta_list). Only public nvdsmeta.h / gstnvdsmeta.h calls are used:
 * frame metas are heap-owned here, user/classifier metas come from the batch
 * pools so their release funcs run through libnvds_meta.
 */
#include "mux_audio_meta.h"

#include <string.h>

#include "gstnvdsmeta.h"

NvDsBatchMeta *gst_nv_mux_audio_batch_meta_new(guint max_batch_size)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(max_batch_size);
    if (!b)
        return NULL;
    b->base_meta.meta_type = NVDS_AUDIO_BATCH_META;
    b->base_meta.batch_meta = b;
    b->base_meta.copy_func = gst_nv_mux_audio_batch_meta_copy;
    b->base_meta.release_func = gst_nv_mux_audio_batch_meta_release;
    b->max_frames_in_batch = max_batch_size;
    return b;
}

NvDsAudioFrameMeta *gst_nv_mux_audio_frame_meta_acquire(NvDsBatchMeta *batch)
{
    NvDsAudioFrameMeta *f = g_new0(NvDsAudioFrameMeta, 1);
    f->base_meta.meta_type = NVDS_AUDIO_FRAME_META;
    f->base_meta.batch_meta = batch;
    return f;
}

void gst_nv_mux_audio_frame_meta_add(NvDsBatchMeta *batch, NvDsAudioFrameMeta *frame)
{
    batch->frame_meta_list = g_list_append(batch->frame_meta_list, frame);
    batch->num_frames_in_batch++;
}

/* nvds_copy_batch_user_meta_list deep-copies into the batch-level list;
 * borrow it and move the copies onto the frame. */
static void copy_user_list(NvDsUserMetaList *src, NvDsAudioFrameMeta *dst)
{
    NvDsBatchMeta *b = dst->base_meta.batch_meta;
    NvDsUserMetaList *saved;
    if (!src || !b)
        return;
    saved = b->batch_user_meta_list;
    b->batch_user_meta_list = NULL;
    nvds_copy_batch_user_meta_list(src, b);
    dst->frame_user_meta_list = g_list_concat(dst->frame_user_meta_list, b->batch_user_meta_list);
    b->batch_user_meta_list = saved;
}

static void copy_classifier_list(NvDsClassifierMetaList *src, NvDsAudioFrameMeta *dst)
{
    NvDsBatchMeta *b = dst->base_meta.batch_meta;
    for (GList *l = src; l && b; l = l->next) {
        NvDsClassifierMeta *sc = l->data;
        NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
        nvds_copy_classifier_meta(sc, c);
        c->label_info_list = NULL;
        nvds_copy_label_info_list(sc->label_info_list, c);
        dst->classifier_meta_list = g_list_append(dst->classifier_meta_list, c);
    }
}

void gst_nv_mux_audio_frame_meta_copy(NvDsAudioFrameMeta *src, NvDsAudioFrameMeta *dst)
{
    NvDsBaseMeta base = dst->base_meta;
    NvDsClassifierMetaList *cl = dst->classifier_meta_list;
    NvDsUserMetaList *ul = dst->frame_user_meta_list;
    *dst = *src;
    dst->base_meta = base;
    dst->classifier_meta_list = cl;
    dst->frame_user_meta_list = ul;
    copy_classifier_list(src->classifier_meta_list, dst);
    copy_user_list(src->frame_user_meta_list, dst);
}

gpointer gst_nv_mux_audio_batch_meta_copy(gpointer data, gpointer user_data)
{
    NvDsBatchMeta *src = data;
    NvDsBatchMeta *dst;
    (void)user_data;
    if (!src)
        return NULL;
    dst = gst_nv_mux_audio_batch_meta_new(src->max_frames_in_batch);
    memcpy(dst->misc_batch_info, src->misc_batch_info, sizeof(src->misc_batch_info));
    for (GList *l = src->frame_meta_list; l; l = l->next) {
        NvDsAudioFrameMeta *f = gst_nv_mux_audio_frame_meta_acquire(dst);
        gst_nv_mux_audio_frame_meta_copy(l->data, f);
        gst_nv_mux_audio_frame_meta_add(dst, f);
    }
    nvds_copy_batch_user_meta_list(src->batch_user_meta_list, dst);
    return dst;
}

void gst_nv_mux_audio_batch_meta_release(gpointer data, gpointer user_data)
{
    NvDsBatchMeta *b = data;
    (void)user_data;
    if (!b)
        return;
    for (GList *l = b->frame_meta_list; l; l = l->next) {
        NvDsAudioFrameMeta *f = l->data;
        /* user metas: release funcs + back to the pool */
        nvds_clear_batch_user_meta_list(b, f->frame_user_meta_list);
        f->frame_user_meta_list = NULL;
        for (GList *c = f->classifier_meta_list; c; c = c->next) {
            NvDsClassifierMeta *cm = c->data;
            nvds_clear_label_info_meta_list(cm, cm->label_info_list);
            cm->label_info_list = NULL;
        }
        nvds_clear_meta_list(b, f->classifier_meta_list, b->classifier_meta_pool);
        f->classifier_meta_list = NULL;
        g_free(f);
    }
    g_list_free(b->frame_meta_list);
    b->frame_meta_list = NULL;
    b->num_frames_in_batch = 0;
    nvds_destroy_batch_meta(b);
}

gboolean gst_nv_mux_audio_batch_meta_attach(GstBuffer *buf, NvDsBatchMeta *batch)
{
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, gst_nv_mux_audio_batch_meta_copy,
                                              gst_nv_mux_audio_batch_meta_release);
    if (!meta)
        return FALSE;
    meta->meta_type = NVDS_BATCH_GST_META;
    return TRUE;
}
