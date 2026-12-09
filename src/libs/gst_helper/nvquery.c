/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gst-nvquery-internal.h"
#include "gst-nvquery.h"

static gboolean custom_query_is(GstQuery *query, const gchar *name)
{
    return query && GST_QUERY_TYPE(query) == GST_QUERY_CUSTOM &&
           gst_structure_has_name(gst_query_get_structure(query), name);
}

GstQuery *gst_nvquery_batch_size_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM, gst_structure_new_empty("nv-batch-size"));
}

gboolean gst_nvquery_is_batch_size(GstQuery *query)
{
    return custom_query_is(query, "nv-batch-size");
}

/* Quarks avoid repeatedly hashing fixed field names on the streaming path. */
static void batch_quarks(GQuark *name, GQuark *field)
{
    static gsize ready;
    static GQuark query_name, field_name;
    if (g_once_init_enter(&ready)) {
        query_name = g_quark_from_static_string("nv-batch-size");
        field_name = g_quark_from_static_string("batch-size");
        g_once_init_leave(&ready, 1);
    }
    *name = query_name;
    *field = field_name;
}

void gst_nvquery_batch_size_set(GstQuery *query, guint batch_size)
{
    if (!query || GST_QUERY_TYPE(query) != GST_QUERY_CUSTOM)
        return;
    GQuark name, field;
    batch_quarks(&name, &field);
    /* Check the name read-only first: another element's custom query may be
     * shared (not writable) or carry no structure, and must be left alone. */
    const GstStructure *current = gst_query_get_structure(query);
    if (!current || gst_structure_get_name_id(current) != name)
        return;
    gst_structure_id_set(gst_query_writable_structure(query), field, G_TYPE_UINT, batch_size, NULL);
}

gboolean gst_nvquery_batch_size_parse(GstQuery *query, guint *batch_size)
{
    if (!batch_size || !query || GST_QUERY_TYPE(query) != GST_QUERY_CUSTOM)
        return FALSE;
    GQuark name, field;
    batch_quarks(&name, &field);
    const GstStructure *s = gst_query_get_structure(query);
    if (!s || gst_structure_get_name_id(s) != name)
        return FALSE;
    const GValue *value = gst_structure_id_get_value(s, field);
    if (!value || !G_VALUE_HOLDS_UINT(value))
        return FALSE;
    *batch_size = g_value_get_uint(value);
    return TRUE;
}

GstQuery *gst_nvquery_ntp_sync_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM, gst_structure_new_empty("nv-ntp-sync"));
}

gboolean gst_nvquery_is_ntp_sync(GstQuery *query)
{
    return custom_query_is(query, "nv-ntp-sync");
}

void gst_nvquery_ntp_sync_set(GstQuery *query, _NtpData *ntp_data)
{
    if (!ntp_data || !gst_nvquery_is_ntp_sync(query))
        return;
    gst_structure_set(gst_query_writable_structure(query), "ntp-time-epoch-ns", G_TYPE_UINT64,
                      ntp_data->ntp_time_epoch_ns, "frame-timestamp", G_TYPE_UINT64,
                      ntp_data->frame_timestamp, "avg-frame-time", G_TYPE_UINT64,
                      ntp_data->avg_frame_time, NULL);
}

gboolean gst_nvquery_ntp_sync_parse(GstQuery *query, _NtpData *ntp_data)
{
    if (!ntp_data || !gst_nvquery_is_ntp_sync(query))
        return FALSE;
    const GstStructure *structure = gst_query_get_structure(query);
    return gst_structure_get_uint64(structure, "ntp-time-epoch-ns", &ntp_data->ntp_time_epoch_ns) &&
           gst_structure_get_uint64(structure, "frame-timestamp", &ntp_data->frame_timestamp) &&
           gst_structure_get_uint64(structure, "avg-frame-time", &ntp_data->avg_frame_time);
}
