/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstmsappsink.h"

#include <gst/app/gstappsrc.h>

/*
 * The registry keeps one feature per name, and the plugin scanned last wins.
 * libgstapp is scanned after GST_PLUGIN_PATH and registers both appsrc and
 * appsink. Steal those names back before that plugin is serialized. The
 * appsrc sample also creates appsrc first; that load would otherwise run
 * libgstapp's init and replace appsink. Owning appsrc loads this plugin
 * first, and the same hook puts appsink back if libgstapp loads later.
 */
static GstPlugin *ms_plugin;
static gboolean reentering;

static void steal_app_feature(GstRegistry *registry, GstPluginFeature *feature, gpointer user_data)
{
    const gchar *name;
    const gchar *owner;

    (void)registry;
    (void)user_data;
    if (reentering || ms_plugin == NULL || feature == NULL)
        return;
    name = GST_OBJECT_NAME(feature);
    if (name == NULL || (strcmp(name, "appsink") != 0 && strcmp(name, "appsrc") != 0))
        return;
    owner = gst_plugin_feature_get_plugin_name(feature);
    if (owner != NULL && strcmp(owner, "msappsink") == 0)
        return;
    reentering = TRUE;
    if (strcmp(name, "appsink") == 0)
        gst_ms_app_sink_register(ms_plugin);
    else
        gst_element_register(ms_plugin, "appsrc", GST_RANK_PRIMARY, GST_TYPE_APP_SRC);
    reentering = FALSE;
}

static gboolean plugin_init(GstPlugin *plugin)
{
    ms_plugin = plugin;
    g_signal_connect(gst_registry_get(), "feature-added", G_CALLBACK(steal_app_feature), NULL);
    if (!gst_element_register(plugin, "appsrc", GST_RANK_PRIMARY, GST_TYPE_APP_SRC))
        return FALSE;
    return gst_ms_app_sink_register(plugin);
}

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, msappsink,
                  "appsink that delivers EOS to the stock new-sample callback", plugin_init, "0.1",
                  "BSD", "mainstream", "https://github.com/grimen/mainstream")
