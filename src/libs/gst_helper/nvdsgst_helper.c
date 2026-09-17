// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// libnvdsgst_helper part 1 (packet A10): known-surface symbols from call-site
// evidence (docs/research/contracts/README.md §A1 hidden-API list).
// Part 2 (linker-oracle driven): latency shared-memory family — lands when CI
// oracle enumerates the full consumer surface.
#include <gst/gst.h>
#include <glib.h>
#include <string.h>
#include "gstnvdsbufferpool.h"

/* ---- GstNvDsBufferPool: minimal v0 — real GstBufferPool subclass ----------
 * Pool options advertise the NvDs meta option; allocation v0 chains to the
 * default pool (surface-backed allocation arrives with B1). */
G_DEFINE_TYPE(GstNvDsBufferPool, gst_nvds_buffer_pool,
              GST_TYPE_BUFFER_POOL) /* private struct arrives with B1 surface-backed alloc */

static const gchar **gst_nvds_buffer_pool_get_options(GstBufferPool *pool)
{
    (void)pool;
    static const gchar *options[] = {GST_BUFFER_POOL_OPTION_NVDS_META, NULL};
    return options;
}

static void gst_nvds_buffer_pool_class_init(GstNvDsBufferPoolClass *klass)
{
    GstBufferPoolClass *p = GST_BUFFER_POOL_CLASS(klass);
    p->get_options = gst_nvds_buffer_pool_get_options;
}

static void gst_nvds_buffer_pool_init(GstNvDsBufferPool *pool)
{
    (void)pool;
}

GstBufferPool *gst_nvds_buffer_pool_new(void)
{
    GstNvDsBufferPool *pool = g_object_new(GST_TYPE_NVDS_BUFFER_POOL, NULL);
    return GST_BUFFER_POOL_CAST(pool);
}

/* ---- hidden cross-component symbols (call-site derived signatures) ------- */

gint64 nvds_get_current_utc_time(void) /* ms since epoch, call sites compare/insert */
{
    return g_get_real_time() / 1000; /* us -> ms */
}

static gboolean nvds_bus_handler(GstBus *bus, GstMessage *msg, gpointer data)
{
    (void)bus;
    GMainLoop *loop = (GMainLoop *)data;
    switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_ERROR:
        case GST_MESSAGE_EOS:
            if (loop)
                g_main_loop_quit(loop);
            return TRUE;
        default:
            return TRUE;
    }
}

guint nvds_bin_bus_handler(GstElement *bin, GMainLoop *loop) /* returns watch id */
{
    GstBus *bus = gst_element_get_bus(bin);
    if (!bus)
        return 0;
    guint id = gst_bus_add_watch(bus, nvds_bus_handler, loop);
    gst_object_unref(bus);
    return id;
}

/* configure_source_for_ntp_sync — nvdsgstutils.h's single declared function.
 * Sets NTP-sync properties on RTS(PS)P sources when present; absent properties
 * are not an error (source may be a file/other). */
void configure_source_for_ntp_sync(GstElement *src_elem)
{
    static const struct {
        const char *name;
        int value;
    } props[] = {
        {"ntp-sync", TRUE},
        {"disable-ptp", FALSE},
        {"buffer-mode", 1 /* slave */},
    };
    if (!src_elem)
        return;
    for (unsigned i = 0; i < G_N_ELEMENTS(props); i++) {
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(src_elem), props[i].name))
            g_object_set(src_elem, props[i].name, props[i].value, NULL);
    }
}
