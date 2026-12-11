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
    static gsize type;
    static const gchar *tags[] = {NULL};
    gsize value = (gsize)g_atomic_pointer_get(&type);
    if (G_LIKELY(value))
        return value;
    if (g_once_init_enter(&type)) {
        GType registered;
        /* MODULE plugins each link this static lib; reuse the process-wide
         * registration so mux/osd share one GstMetaInfo. */
        registered = g_type_from_name("NvDsMetaApi");
        if (!registered)
            registered = gst_meta_api_type_register("NvDsMetaApi", tags);
        /* Another module's copy of this library can register the name
         * between the lookup and the registration above. */
        if (!registered)
            registered = g_type_from_name("NvDsMetaApi");
        /* g_once_init_leave() rejects 0 and would leave every later caller
         * blocked in g_once_init_enter(). */
        if (!registered)
            g_error("NvDsMetaApi: GstMeta API type registration failed");
        g_once_init_leave(&type, registered);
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
    /* GstBuffer finalize: payload destructor only. gst_to_nvds_* is the
     * NvDsUserMeta converter pair (Apache: deepstream-gst-metadata-test,
     * nvdewarper) and must not run here. */
    if (m->freefunc)
        m->freefunc(m->meta_data, m->user_data);
}

static gboolean nvds_meta_transform(GstBuffer *dest, GstMeta *meta, GstBuffer *src, GQuark type,
                                    gpointer data)
{
    if (!GST_META_TRANSFORM_IS_COPY(type))
        return TRUE; /* other transforms: metadata stays with source */
    (void)data;
    NvDsMeta *m = (NvDsMeta *)meta;
    gpointer new_data = m->meta_data;
    NvDsMetaReleaseFunc dest_free = m->freefunc;
    if (m->copyfunc)
        new_data = m->copyfunc(m->meta_data, m->user_data);
    else
        dest_free = NULL; /* shared pointer: dest must not free */
    NvDsMeta *nm =
        (NvDsMeta *)gst_buffer_add_nvds_meta(dest, new_data, m->user_data, m->copyfunc, dest_free);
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
    static gsize cached;
    gsize value = (gsize)g_atomic_pointer_get(&cached);
    if (G_LIKELY(value))
        return (const GstMetaInfo *)value;
    if (g_once_init_enter(&cached)) {
        const GstMetaInfo *info = gst_meta_get_info("NvDsMeta");
        if (!info)
            info = gst_meta_register(nvds_meta_api_get_type(), "NvDsMeta", sizeof(NvDsMeta),
                                     nvds_meta_init, nvds_meta_free, nvds_meta_transform);
        /* Same race and same g_once_init_leave() rule as the API type. */
        if (!info)
            info = gst_meta_get_info("NvDsMeta");
        if (!info)
            g_error("NvDsMeta: GstMeta registration failed");
        g_once_init_leave(&cached, (gsize)info);
    }
    return (const GstMetaInfo *)cached;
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

/* gstnvdsmeta.h: "gst_buffer_get_nvds_meta() gets the last added NvDsMeta".
 * GStreamer iterates metas in attach order, so the last match is the last
 * added. */
NvDsMeta *gst_buffer_get_nvds_meta(GstBuffer *buffer)
{
    gpointer state = NULL;
    GstMeta *gm;
    NvDsMeta *last = NULL;
    while ((gm = gst_buffer_iterate_meta_filtered(buffer, &state, nvds_meta_api_get_type())))
        last = (NvDsMeta *)gm;
    return last;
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

/* A1 invokes release with NvDsUserMeta *. Payload-style Gst freefunc takes
 * the payload; stash it in uContext. */
static void payload_release_from_user(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsMetaReleaseFunc inner = (NvDsMetaReleaseFunc)user_data;
    if (um && inner && um->user_meta_data)
        inner(um->user_meta_data, NULL);
    if (um)
        um->user_meta_data = NULL;
}

static gpointer copy_wrapped_gst_buffer(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user_data;
    if (!um || !um->user_meta_data)
        return NULL;
    return gst_buffer_ref((GstBuffer *)um->user_meta_data);
}

static void release_wrapped_gst_buffer(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user_data;
    if (um && um->user_meta_data) {
        gst_buffer_unref((GstBuffer *)um->user_meta_data);
        um->user_meta_data = NULL;
    }
}

static guint copy_gst_metas_to_frame(GstBuffer *src, NvDsBatchMeta *batch,
                                     NvDsUserMetaList **list_head,
                                     void (*add)(void *, NvDsUserMeta *), void *owner)
{
    (void)add;
    (void)owner;
    guint n = 0;
    gpointer state = NULL;
    GstMeta *gm;
    GstBuffer *plain_wrap = NULL;
    GQuark copy_q = g_quark_from_static_string("gst-copy");

    while ((gm = gst_buffer_iterate_meta(src, &state)) != NULL) {
        if (gm->info == nvds_meta_get_info()) {
            NvDsMeta *m = (NvDsMeta *)gm;
            if (m->meta_type == NVDS_BATCH_GST_META)
                continue;
            NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
            um->base_meta.meta_type = (NvDsMetaType)m->meta_type;
            um->user_meta_data = m->meta_data;
            if (m->gst_to_nvds_meta_transform_func) {
                /* Apache: transform/release take NvDsUserMeta * */
                um->user_meta_data = m->gst_to_nvds_meta_transform_func(um, m->user_data);
                um->base_meta.copy_func = m->gst_to_nvds_meta_transform_func;
                um->base_meta.release_func = m->gst_to_nvds_meta_release_func;
                um->base_meta.uContext = m->user_data;
            }
            else if (m->copyfunc) {
                um->user_meta_data = m->copyfunc(m->meta_data, m->user_data);
                um->base_meta.copy_func = NULL;
                um->base_meta.release_func = payload_release_from_user;
                um->base_meta.uContext = (gpointer)m->freefunc;
            }
            else {
                um->base_meta.copy_func = NULL;
                um->base_meta.release_func = NULL;
            }
            *list_head = g_list_append(*list_head, um);
            n++;
            continue;
        }

        /* Plain GstMeta → one wrapper buffer (demux looks for
         * NVDS_BUFFER_GST_AS_FRAME_USER_META whose payload is a GstBuffer). */
        if (!gm->info || !gm->info->transform_func)
            continue;
        if (!plain_wrap)
            plain_wrap = gst_buffer_new();
        GstMetaTransformCopy copy_data = {FALSE, 0, (gsize)-1};
        gm->info->transform_func(plain_wrap, gm, src, copy_q, &copy_data);
    }

    if (plain_wrap) {
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
        um->base_meta.meta_type = (NvDsMetaType)NVDS_BUFFER_GST_AS_FRAME_USER_META;
        um->user_meta_data = plain_wrap;
        um->base_meta.copy_func = copy_wrapped_gst_buffer;
        um->base_meta.release_func = release_wrapped_gst_buffer;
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
