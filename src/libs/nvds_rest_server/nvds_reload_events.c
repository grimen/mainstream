/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * REST reload events from the open includes/gst-nvdscustomevent.h (#381):
 * nv-infer-interval-update, nv-tracker-config-update and
 * nv-analytics-reload_config-update. The structure names and fields follow
 * the Apache-2.0 gst-utils/gstnvdscustomhelper/gst-nvdscustomevent.c, so
 * events built by DS applications parse here and the other way round.
 *
 * Only the reload events are provided; the ROI and OSD process-mode events
 * of the same header are not used by any mainstream element yet.
 * GStreamer only: no jsoncpp, no CUDA, no closed-set library.
 */
#include "gst-nvdscustomevent.h"

GstEvent *gst_nvevent_infer_interval_update(gchar *stream_id, guint interval)
{
    GstStructure *str = gst_structure_new_empty("nv-infer-interval-update");

    gst_structure_set(str, "stream_id", G_TYPE_STRING, stream_id, "interval", G_TYPE_UINT, interval,
                      NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_INFER_INTERVAL_UPDATE, str);
}

void gst_nvevent_parse_infer_interval_update(GstEvent *event, gchar **stream_id, guint *interval)
{
    const GstStructure *str;

    if (!event || (guint)GST_EVENT_TYPE(event) != (guint)GST_NVEVENT_INFER_INTERVAL_UPDATE)
        return;
    str = gst_event_get_structure(event);
    if (stream_id)
        gst_structure_get(str, "stream_id", G_TYPE_STRING, stream_id, NULL);
    if (interval)
        gst_structure_get_uint(str, "interval", interval);
}

GstEvent *gst_nvevent_nvtracker_config_update(gchar *stream_id, gchar *configPath)
{
    GstStructure *str = gst_structure_new_empty("nv-tracker-config-update");

    gst_structure_set(str, "stream_id", G_TYPE_STRING, stream_id, "config_path", G_TYPE_STRING,
                      configPath, NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_NVTRACKER_CONFIG_UPDATE, str);
}

void gst_nvevent_parse_nvtracker_config_update(GstEvent *event, gchar **stream_id,
                                               gchar **configStr)
{
    const GstStructure *str;

    if (!event || (guint)GST_EVENT_TYPE(event) != (guint)GST_NVEVENT_NVTRACKER_CONFIG_UPDATE)
        return;
    str = gst_event_get_structure(event);
    if (stream_id)
        gst_structure_get(str, "stream_id", G_TYPE_STRING, stream_id, NULL);
    if (configStr)
        gst_structure_get(str, "config_path", G_TYPE_STRING, configStr, NULL);
}

GstEvent *gst_nvevent_analytics_reload_config_update(gchar *config_file_path)
{
    GstStructure *str = gst_structure_new_empty("nv-analytics-reload_config-update");

    gst_structure_set(str, "config_file_path", G_TYPE_STRING, config_file_path, NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE, str);
}

void gst_nvevent_parse_analytics_reload_config_update(GstEvent *event, gchar **config_file_path)
{
    if (!event ||
        (guint)GST_EVENT_TYPE(event) != (guint)GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE ||
        !config_file_path)
        return;
    gst_structure_get(gst_event_get_structure(event), "config_file_path", G_TYPE_STRING,
                      config_file_path, NULL);
}
