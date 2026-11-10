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

void gst_nvquery_batch_size_set(GstQuery *query, guint batch_size)
{
    if (!gst_nvquery_is_batch_size(query))
        return;
    gst_structure_set(gst_query_writable_structure(query), "batch-size", G_TYPE_UINT, batch_size,
                      NULL);
}

gboolean gst_nvquery_batch_size_parse(GstQuery *query, guint *batch_size)
{
    return batch_size && gst_nvquery_is_batch_size(query) &&
           gst_structure_get_uint(gst_query_get_structure(query), "batch-size", batch_size);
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
