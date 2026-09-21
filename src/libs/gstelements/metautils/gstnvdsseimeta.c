/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* GstVideoSEIMeta — contract includes/gstnvdsseimeta.h (frozen). */
#include "gstnvdsseimeta.h"

#include <string.h>

GType gst_video_sei_meta_api_get_type(void)
{
    static GType type = 0;
    static const gchar *tags[] = {NULL};
    if (!type) {
        type = g_type_from_name("GstVideoSEIMetaAPI");
        if (!type)
            type = gst_meta_api_type_register("GstVideoSEIMetaAPI", tags);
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

const GstMetaInfo *gst_video_sei_meta_get_info(void)
{
    static const GstMetaInfo *info = NULL;
    if (!info) {
        info = gst_meta_get_info("GstVideoSEIMeta");
        if (!info)
            info = gst_meta_register(gst_video_sei_meta_api_get_type(), "GstVideoSEIMeta",
                                     sizeof(GstVideoSEIMeta), sei_init, sei_free, sei_transform);
    }
    return info;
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
