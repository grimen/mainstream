/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* GstVideoSEIMeta — contract includes/gstnvdsseimeta.h (frozen). */
#include "gstnvdsseimeta.h"

#include <string.h>

GType gst_video_sei_meta_api_get_type(void)
{
    static gsize type;
    static const gchar *tags[] = {NULL};
    gsize value = (gsize)g_atomic_pointer_get(&type);
    if (G_LIKELY(value))
        return value;
    if (g_once_init_enter(&type)) {
        GType registered;
        registered = g_type_from_name("GstVideoSEIMetaAPI");
        if (!registered)
            registered = gst_meta_api_type_register("GstVideoSEIMetaAPI", tags);
        /* Another copy of this code can register the name between the lookup
         * and the registration above. */
        if (!registered)
            registered = g_type_from_name("GstVideoSEIMetaAPI");
        /* g_once_init_leave() rejects 0 and would leave every later caller
         * blocked in g_once_init_enter(). */
        if (!registered)
            g_error("GstVideoSEIMetaAPI: GstMeta API type registration failed");
        g_once_init_leave(&type, registered);
    }
    return type;
}

static gboolean sei_init(GstMeta *meta, gpointer params, GstBuffer *buffer)
{
    GstVideoSEIMeta *m = (GstVideoSEIMeta *)meta;
    (void)params;
    (void)buffer;
    m->sei_metadata_type = 0;
    m->sei_metadata_size = 0;
    m->sei_metadata_ptr = NULL;
    return TRUE;
}

static void sei_free(GstMeta *meta, GstBuffer *buffer)
{
    GstVideoSEIMeta *m = (GstVideoSEIMeta *)meta;
    (void)buffer;
    g_free(m->sei_metadata_ptr);
    m->sei_metadata_ptr = NULL;
    m->sei_metadata_size = 0;
}

static gboolean sei_transform(GstBuffer *dest, GstMeta *meta, GstBuffer *src, GQuark type,
                              gpointer data)
{
    GstVideoSEIMeta *m = (GstVideoSEIMeta *)meta;
    GstVideoSEIMeta *d;
    (void)src;
    (void)data;
    if (!GST_META_TRANSFORM_IS_COPY(type))
        return TRUE;
    d = gst_buffer_add_video_sei_meta(dest);
    if (!d)
        return FALSE;
    d->sei_metadata_type = m->sei_metadata_type;
    d->sei_metadata_size = m->sei_metadata_size;
    if (m->sei_metadata_ptr && m->sei_metadata_size > 0) {
        d->sei_metadata_ptr = g_malloc(m->sei_metadata_size);
        memcpy(d->sei_metadata_ptr, m->sei_metadata_ptr, m->sei_metadata_size);
    }
    return TRUE;
}

/* The cached CET entry exceeds 16 bytes; avoid a split instruction-fetch block. */
#if defined(__GNUC__)
__attribute__((aligned(32)))
#endif
const GstMetaInfo *gst_video_sei_meta_get_info(void)
{
    static gsize cached;
    gsize value = (gsize)g_atomic_pointer_get(&cached);
    if (G_LIKELY(value))
        return (const GstMetaInfo *)value;
    if (g_once_init_enter(&cached)) {
        const GstMetaInfo *info = gst_meta_get_info("GstVideoSEIMeta");
        if (!info)
            info = gst_meta_register(gst_video_sei_meta_api_get_type(), "GstVideoSEIMeta",
                                     sizeof(GstVideoSEIMeta), sei_init, sei_free, sei_transform);
        /* Same race and same g_once_init_leave() rule as the API type. */
        if (!info)
            info = gst_meta_get_info("GstVideoSEIMeta");
        if (!info)
            g_error("GstVideoSEIMeta: GstMeta registration failed");
        g_once_init_leave(&cached, (gsize)info);
    }
    return (const GstMetaInfo *)cached;
}

GstVideoSEIMeta *gst_buffer_add_video_sei_meta(GstBuffer *buffer)
{
    if (!buffer)
        return NULL;
    return (GstVideoSEIMeta *)gst_buffer_add_meta(buffer, gst_video_sei_meta_get_info(), NULL);
}

GstVideoSEIMeta *gst_buffer_get_video_sei_meta(GstBuffer *buffer)
{
    if (!buffer)
        return NULL;
    return (GstVideoSEIMeta *)gst_buffer_get_meta(buffer, gst_video_sei_meta_api_get_type());
}
