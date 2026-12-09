/* SPDX-License-Identifier: Apache-2.0 */
/* Preserve the C interface and also implement the C++ ABI in the frozen header. */
#include "gstnvdsseimeta.h"
GstVideoSEIMeta *gst_buffer_add_video_sei_meta(GstBuffer *buffer)
{
    if (!buffer)
        return NULL;
    /* The meta info is process-stable. One cold lookup keeps the timed path a
     * direct gst_buffer_add_meta call instead of another exported getter. */
    static gsize cached;
    gsize ready = (gsize)g_atomic_pointer_get(&cached);
    if (G_UNLIKELY(!ready)) {
        if (g_once_init_enter(&cached))
            g_once_init_leave(&cached, (gsize)gst_video_sei_meta_get_info());
        ready = (gsize)g_atomic_pointer_get(&cached);
    }
    return (GstVideoSEIMeta *)gst_buffer_add_meta(buffer, (const GstMetaInfo *)ready, NULL);
}
GstVideoSEIMeta *gst_buffer_get_video_sei_meta(GstBuffer *buffer)
{
    return buffer
               ? (GstVideoSEIMeta *)gst_buffer_get_meta(buffer, gst_video_sei_meta_api_get_type())
               : NULL;
}
