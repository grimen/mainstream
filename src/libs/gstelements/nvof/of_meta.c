/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "of_meta.h"

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#include <string.h>

NvDsOpticalFlowMeta *of_meta_new(unsigned int rows, unsigned int cols, unsigned long frame_num)
{
    NvDsOpticalFlowMeta *m = g_malloc0(sizeof(*m));
    gsize n = (gsize)rows * (gsize)cols;
    m->rows = rows;
    m->cols = cols;
    m->mv_size = (unsigned int)sizeof(NvOFFlowVector);
    m->cost_size = (unsigned int)sizeof(unsigned int);
    m->frame_num = frame_num;
    if (n) {
        m->data = g_malloc0(n * sizeof(NvOFFlowVector));
        m->cost = g_malloc0(n * sizeof(unsigned int));
    }
    return m;
}

void of_meta_free(NvDsOpticalFlowMeta *m)
{
    if (!m)
        return;
    g_free(m->data);
    g_free(m->cost);
    g_free(m);
}

NvDsOpticalFlowMeta *of_meta_dup(const NvDsOpticalFlowMeta *src)
{
    NvDsOpticalFlowMeta *d;
    gsize n;
    if (!src)
        return NULL;
    d = of_meta_new(src->rows, src->cols, src->frame_num);
    d->mv_size = src->mv_size;
    d->cost_size = src->cost_size;
    n = (gsize)src->rows * (gsize)src->cols;
    if (src->data && d->data && n)
        memcpy(d->data, src->data, n * sizeof(NvOFFlowVector));
    if (src->cost && d->cost && n)
        memcpy(d->cost, src->cost, n * sizeof(unsigned int));
    return d;
}

gpointer of_gst_copy(gpointer data, gpointer user_data)
{
    (void)user_data;
    return of_meta_dup((const NvDsOpticalFlowMeta *)data);
}

void of_gst_free(gpointer data, gpointer user_data)
{
    (void)user_data;
    of_meta_free((NvDsOpticalFlowMeta *)data);
}

gpointer of_user_copy(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user_data;
    if (!um)
        return NULL;
    return of_meta_dup((const NvDsOpticalFlowMeta *)um->user_meta_data);
}

void of_user_release(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user_data;
    if (!um)
        return;
    of_meta_free((NvDsOpticalFlowMeta *)um->user_meta_data);
    um->user_meta_data = NULL;
}

NvDsOpticalFlowMeta *of_meta_from_buffer(GstBuffer *buf)
{
    NvDsBatchMeta *batch;
    gpointer state = NULL;
    GstMeta *meta;
    if (!buf)
        return NULL;
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch) {
        GList *fl, *ul;
        for (fl = batch->frame_meta_list; fl; fl = fl->next) {
            NvDsFrameMeta *f = (NvDsFrameMeta *)fl->data;
            if (!f)
                continue;
            for (ul = f->frame_user_meta_list; ul; ul = ul->next) {
                NvDsUserMeta *um = (NvDsUserMeta *)ul->data;
                if (um && um->base_meta.meta_type == NVDS_OPTICAL_FLOW_META)
                    return (NvDsOpticalFlowMeta *)um->user_meta_data;
            }
        }
    }
    while ((meta = gst_buffer_iterate_meta(buf, &state))) {
        NvDsMeta *m;
        if (!meta->info || meta->info->api != NVDS_META_API_TYPE)
            continue;
        m = (NvDsMeta *)meta;
        if (m->meta_type == (gint)NVDS_OPTICAL_FLOW_META)
            return (NvDsOpticalFlowMeta *)m->meta_data;
    }
    return NULL;
}

static void remove_old_gst_flow_meta(GstBuffer *buf)
{
    gpointer state = NULL;
    GstMeta *gm;

    while ((gm = gst_buffer_iterate_meta(buf, &state))) {
        NvDsMeta *m;
        if (!gm->info || gm->info->api != NVDS_META_API_TYPE)
            continue;
        m = (NvDsMeta *)gm;
        if (m->meta_type != (gint)NVDS_OPTICAL_FLOW_META)
            continue;
        if (!gst_buffer_remove_meta(buf, gm))
            break;
        state = NULL; /* The iterator is invalid after removal. */
    }
}

void of_meta_attach_frame(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsOpticalFlowMeta *of)
{
    NvDsUserMeta *um;
    GList *ul, *next;
    if (!batch || !frame || !of) {
        of_meta_free(of);
        return;
    }
    nvds_acquire_meta_lock(batch);
    for (ul = frame->frame_user_meta_list; ul; ul = next) {
        NvDsUserMeta *old = (NvDsUserMeta *)ul->data;
        next = ul->next;
        if (old && old->base_meta.meta_type == NVDS_OPTICAL_FLOW_META)
            nvds_remove_user_meta_from_frame(frame, old);
    }
    um = nvds_acquire_user_meta_from_pool(batch);
    if (um) {
        um->user_meta_data = of;
        um->base_meta.meta_type = NVDS_OPTICAL_FLOW_META;
        um->base_meta.copy_func = of_user_copy;
        um->base_meta.release_func = of_user_release;
        nvds_add_user_meta_to_frame(frame, um);
        /* deepstream-opticalflow.py casts the first user meta and stops at
         * StopIteration. Streammux may already have parked a GstBuffer
         * wrapper at the head, so the flow payload has to lead the list. */
        frame->frame_user_meta_list = g_list_remove(frame->frame_user_meta_list, um);
        frame->frame_user_meta_list = g_list_prepend(frame->frame_user_meta_list, um);
    }
    else {
        of_meta_free(of);
    }
    nvds_release_meta_lock(batch);
}

void of_meta_attach(GstBuffer *buf, NvDsOpticalFlowMeta *of)
{
    NvDsBatchMeta *batch;
    NvDsMeta *meta;
    if (!buf || !of) {
        of_meta_free(of);
        return;
    }
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch && batch->frame_meta_list && batch->frame_meta_list->data)
        of_meta_attach_frame(batch, (NvDsFrameMeta *)batch->frame_meta_list->data, of_meta_dup(of));
    remove_old_gst_flow_meta(buf);
    meta = gst_buffer_add_nvds_meta(buf, of, NULL, of_gst_copy, of_gst_free);
    if (!meta) {
        of_meta_free(of);
        return;
    }
    meta->meta_type = (gint)NVDS_OPTICAL_FLOW_META;
}
