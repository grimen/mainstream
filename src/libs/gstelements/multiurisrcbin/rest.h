/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_MULTI_URI_REST_H
#define GST_NV_MULTI_URI_REST_H

#include <glib.h>

G_BEGIN_DECLS

typedef struct GstNvMultiUriRest GstNvMultiUriRest;

typedef gboolean (*GstNvMultiUriRestAddFunc)(gpointer user, const gchar *uri,
                                             const gchar *sensor_id, const gchar *sensor_name);
typedef gboolean (*GstNvMultiUriRestRemoveFunc)(gpointer user, const gchar *uri,
                                                const gchar *sensor_id);

GstNvMultiUriRest *gst_nv_multi_uri_rest_start(const gchar *ip, guint port, gpointer user,
                                               GstNvMultiUriRestAddFunc add_cb,
                                               GstNvMultiUriRestRemoveFunc remove_cb);
void gst_nv_multi_uri_rest_stop(GstNvMultiUriRest *rest);
guint gst_nv_multi_uri_rest_bound_port(const GstNvMultiUriRest *rest);

G_END_DECLS

#endif
