/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* libnvdsgst_meta — GstBuffer <-> NvDsBatchMeta attach/extract (packet A9).
 * Contract: includes/gstnvdsmeta.h (frozen). Depends on A1 (libnvds_meta).
 * Clean-room inputs: header + Apache-2.0 call sites only. */
#include <string.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include "gstnvdsmeta.h"

/* ---- GstMetaInfo registration ------------------------------------------ */

GType nvds_meta_api_get_type(void)
{
    static GType type = 0;
    static const gchar *tags[] = {NULL};
    if (!type) {
        /* MODULE plugins each link this static lib; reuse the process-wide
         * registration so mux/osd share one GstMetaInfo. */
        type = g_type_from_name("NvDsMetaApi");
        if (!type)
            type = gst_meta_api_type_register("NvDsMetaApi", tags);
    }
    return type;
}

static gboolean nvds_meta_init(GstMeta *meta, gpointer params, GstBuffer *buffer)
{
    (void)params;
    (void)buffer;
    NvDsMeta *m = (NvDsMeta *)meta;
    m->meta_data = NULL;
    m->user_data = NULL;
    m->meta_type = NVDS_BATCH_GST_META; /* default; callers override */
    m->copyfunc = NULL;
    m->freefunc = NULL;
    m->gst_to_nvds_meta_transform_func = NULL;
    m->gst_to_nvds_meta_release_func = NULL;
    return TRUE;
}

static void nvds_meta_free(GstMeta *meta, GstBuffer *buffer)
{
    (void)buffer;
    NvDsMeta *m = (NvDsMeta *)meta;
    if (m->gst_to_nvds_meta_release_func)
        m->gst_to_nvds_meta_release_func(m->meta_data, m->user_data);
    else if (m->freefunc)
        m->freefunc(m->meta_data, m->user_data);
}

static gboolean nvds_meta_transform(GstBuffer *dest, GstMeta *meta, GstBuffer *src, GQuark type,
                                    gpointer data)
{
    if (!GST_META_TRANSFORM_IS_COPY(type))
        return TRUE; /* other transforms: metadata stays with source */
    GstMetaTransformCopy *copy = data;
    (void)copy;
    NvDsMeta *m = (NvDsMeta *)meta;
    gpointer new_data = m->meta_data;
    NvDsMetaCopyFunc xf = m->gst_to_nvds_meta_transform_func;
    if (xf)
        new_data = xf(m->meta_data, m->user_data);
    else if (m->copyfunc)
        new_data = m->copyfunc(m->meta_data, m->user_data);
    /* else: shared pointer (NVIDIA behavior without copy funcs) */
    NvDsMeta *nm = (NvDsMeta *)gst_buffer_add_nvds_meta(dest, new_data, m->user_data, m->copyfunc,
                                                        m->freefunc);
    if (!nm)
        return FALSE;
    nm->meta_type = m->meta_type;
    nm->gst_to_nvds_meta_transform_func = m->gst_to_nvds_meta_transform_func;
    nm->gst_to_nvds_meta_release_func = m->gst_to_nvds_meta_release_func;
    (void)src;
    return TRUE;
}

const GstMetaInfo *nvds_meta_get_info(void)
{
    static const GstMetaInfo *info = NULL;
    if (!info) {
        info = gst_meta_get_info("NvDsMeta");
        if (!info)
            info = gst_meta_register(nvds_meta_api_get_type(), "NvDsMeta", sizeof(NvDsMeta),
                                     nvds_meta_init, nvds_meta_free, nvds_meta_transform);
    }
    return info;
}

/* ---- attach / extract API ---------------------------------------------- */

NvDsMeta *gst_buffer_add_nvds_meta(GstBuffer *buffer, gpointer meta_data, gpointer user_data,
                                   NvDsMetaCopyFunc copy_func, NvDsMetaReleaseFunc release_func)
{
    NvDsMeta *m = (NvDsMeta *)gst_buffer_add_meta(buffer, nvds_meta_get_info(), NULL);
    if (!m)
        return NULL;
    m->meta_data = meta_data;
    m->user_data = user_data;
    m->copyfunc = copy_func;
    m->freefunc = release_func;
    return m;
}

NvDsMeta *gst_buffer_get_nvds_meta(GstBuffer *buffer)
{
    return (NvDsMeta *)gst_buffer_get_meta(buffer, nvds_meta_api_get_type());
}

NvDsBatchMeta *gst_buffer_get_nvds_batch_meta(GstBuffer *buffer)
{
    gpointer state = NULL;
    GstMeta *gm;
    while ((gm = gst_buffer_iterate_meta(buffer, &state)) != NULL) {
        if (gm->info != nvds_meta_get_info())
            continue;
        NvDsMeta *m = (NvDsMeta *)gm;
        if (m->meta_type == NVDS_BATCH_GST_META)
            return (NvDsBatchMeta *)m->meta_data;
    }
    return NULL;
}

/* ---- upstream GstMeta -> frame user meta conversion --------------------- */

static guint copy_gst_metas_to_frame(GstBuffer *src, NvDsBatchMeta *batch,
                                     NvDsUserMetaList **list_head,
                                     void (*add)(void *, NvDsUserMeta *), void *owner)
{
    (void)add;
    (void)owner;
    guint n = 0;
    gpointer state = NULL;
    GstMeta *gm;
    while ((gm = gst_buffer_iterate_meta(src, &state)) != NULL) {
        if (gm->info != nvds_meta_get_info())
            continue;
        NvDsMeta *m = (NvDsMeta *)gm;
        if (m->meta_type != NVDS_DECODER_GST_META &&
            m->meta_type != NVDS_BUFFER_GST_AS_FRAME_USER_META)
            continue;
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
        um->base_meta.meta_type = m->meta_type;
        if (m->copyfunc) {
            /* own copy: frame meta and buffer meta own independent data */
            um->user_meta_data = m->copyfunc(m->meta_data, m->user_data);
            um->base_meta.copy_func = m->copyfunc;
            um->base_meta.release_func = m->freefunc;
        }
        else {
            /* shared pointer: frame meta does NOT own -> no release func
               (double-free found by conformance test under ASAN) */
            um->user_meta_data = m->meta_data;
            um->base_meta.copy_func = NULL;
            um->base_meta.release_func = NULL;
        }
        *list_head = g_list_append(*list_head, um);
        n++;
    }
    return n;
}

void nvds_copy_gst_meta_to_frame_meta(GstBuffer *src_gst_buffer, NvDsBatchMeta *batch_meta,
                                      NvDsFrameMeta *frame_meta)
{
    copy_gst_metas_to_frame(src_gst_buffer, batch_meta, &frame_meta->frame_user_meta_list, NULL,
                            NULL);
}

void nvds_copy_gst_meta_to_audio_frame_meta(GstBuffer *src_gst_buffer, NvDsBatchMeta *batch_meta,
                                            NvDsAudioFrameMeta *frame_meta)
{
    /* audio is OUT of v1 scope; structural parity only (same list attach) */
    copy_gst_metas_to_frame(src_gst_buffer, batch_meta,
                            (NvDsUserMetaList **)&frame_meta->frame_user_meta_list, NULL, NULL);
}
