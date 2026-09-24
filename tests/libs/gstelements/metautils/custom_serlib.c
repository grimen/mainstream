/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Test-only custom (de)serialization library for nvdsmetainsert
 * serialize-lib / nvdsmetaextract deserialize-lib. DS 9.1 contract (Apache
 * gstnvdsmetainsert.cpp / gstnvdsmetaextract.cpp): the element dlopen()s the
 * library and calls `void serialize_data(GstBuffer *)` /
 * `void deserialize_data(GstBuffer *)` once per buffer.
 *
 * serialize_data tags the buffer with a custom meta "MsTestSerMeta" holding a
 * running sequence number; deserialize_data copies that number into a second
 * custom meta "MsTestDeserMeta", so the test can see both ran on every buffer.
 */
#include <gst/gst.h>

static const GstMetaInfo *info_for(const gchar *name)
{
    const GstMetaInfo *info = gst_meta_get_info(name);
    if (!info) {
        static const gchar *tags[] = {NULL};
        info = gst_meta_register_custom(name, tags, NULL, NULL, NULL);
    }
    return info;
}

void serialize_data(GstBuffer *buf);
void deserialize_data(GstBuffer *buf);

void serialize_data(GstBuffer *buf)
{
    static gint seq;
    GstCustomMeta *m;
    info_for("MsTestSerMeta");
    m = gst_buffer_add_custom_meta(buf, "MsTestSerMeta");
    if (m)
        gst_structure_set(gst_custom_meta_get_structure(m), "seq", G_TYPE_INT,
                          g_atomic_int_add(&seq, 1), NULL);
}

void deserialize_data(GstBuffer *buf)
{
    GstCustomMeta *in = gst_buffer_get_custom_meta(buf, "MsTestSerMeta");
    GstCustomMeta *out;
    gint seq = -1;
    if (!in)
        return;
    gst_structure_get_int(gst_custom_meta_get_structure(in), "seq", &seq);
    info_for("MsTestDeserMeta");
    out = gst_buffer_add_custom_meta(buf, "MsTestDeserMeta");
    if (out)
        gst_structure_set(gst_custom_meta_get_structure(out), "seq", G_TYPE_INT, seq, NULL);
}
