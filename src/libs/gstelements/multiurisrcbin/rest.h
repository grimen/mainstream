/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Internal seam between nvmultiurisrcbin and its REST backend.
 *
 * Backend (exactly one is compiled in):
 *   rest_nvds.cpp  nvds_rest_server (includes/nvds_rest_server.h) with the
 *                  DS 9.1 callback set — used whenever jsoncpp is available
 *   rest.c         minimal POSIX fallback: POST /api/v1/stream/add|remove
 *
 * The element owns the request semantics (gst_nv_multi_uri_src_bin_rest_*);
 * the backends only translate HTTP/JSON to these calls.
 */
#ifndef GST_NV_MULTI_URI_REST_H
#define GST_NV_MULTI_URI_REST_H

#include <gst/gst.h>

G_BEGIN_DECLS

typedef struct GstNvMultiUriRest GstNvMultiUriRest;

/* ---- backend ---- */

/* port is the DS "port" string; the caller never passes "0". */
GstNvMultiUriRest *gst_nv_multi_uri_rest_start(const gchar *ip, const gchar *port, GstElement *bin);
void gst_nv_multi_uri_rest_stop(GstNvMultiUriRest *rest);
guint gst_nv_multi_uri_rest_bound_port(const GstNvMultiUriRest *rest);

/* ---- element side (gstnvmultiurisrcbin.c) ---- */

typedef struct {
    guint source_id;
    gchar *sensor_id;
    gchar *sensor_name;
    gchar *uri;
} GstNvMultiUriSourceInfo;

/* POST /api/v1/stream/add|remove. Returns an HTTP status (200/400/500) and
 * the DS stream_log in *log (static string). */
guint gst_nv_multi_uri_src_bin_rest_stream(GstElement *bin, const gchar *change,
                                           const gchar *camera_url, const gchar *camera_id,
                                           const gchar *camera_name, const gchar **log);

/* Active sources (not being removed); free with g_list_free_full(l,
 * gst_nv_multi_uri_source_info_free). */
GList *gst_nv_multi_uri_src_bin_rest_sources(GstElement *bin);
void gst_nv_multi_uri_source_info_free(gpointer info);

/* Current state of the bin without blocking on a pending ASYNC change. */
GstState gst_nv_multi_uri_src_bin_rest_state(GstElement *bin);

/* app/quit: s_force_eos_handle (mux drop-pipeline-eos=FALSE, then post
 * "force-pipeline-eos" when quit). */
void gst_nv_multi_uri_src_bin_rest_force_eos(GstElement *bin, gboolean quit);

/* Set `prop` (gst_util_set_object_arg string form) on the inner nvstreammux.
 * FALSE if the mux does not exist. */
gboolean gst_nv_multi_uri_src_bin_rest_set_mux_prop(GstElement *bin, const gchar *prop,
                                                    const gchar *value);

/* Set `prop` on every element made by `factory` inside the nvurisrcbin of
 * source `stream_id` (decimal source id), and `uribin_prop` on that
 * nvurisrcbin itself when non-NULL. FALSE if there is no such source. */
gboolean gst_nv_multi_uri_src_bin_rest_set_source_prop(GstElement *bin, const gchar *stream_id,
                                                       const gchar *factory, const gchar *prop,
                                                       const gchar *uribin_prop,
                                                       const gchar *value);

G_END_DECLS

#endif
