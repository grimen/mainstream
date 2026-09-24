/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvdsgst_helper (packet A10).
 * Pool type is in this archive because abi/gst_helper.sym froze
 * gst_nvds_buffer_pool_{new,get_type} here (#32).
 *
 * Latency shared-memory family is NOT here: it lives in
 * src/utils/nvds_rest_server/nvds_rest_metrics.* (see HIDDEN-API.md).
 * The per-buffer latency meta API (nvds_latency_meta.h) is in
 * nvds_latency_meta.c.
 */
#include "gstnvdsbufferpool.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsgstutils.h"

#include <gst/gst.h>
#include <string.h>

typedef struct _GstNvDsBufferPoolPrivate {
    guint memtype;
    guint gpu_id;
    guint batch_size;
    gint width;
    gint height;
    int attach_meta;
} GstNvDsBufferPoolPrivate;

G_DEFINE_TYPE(GstNvDsBufferPool, gst_nvds_buffer_pool, GST_TYPE_BUFFER_POOL)

static const gchar **gst_nvds_buffer_pool_get_options(GstBufferPool *pool)
{
    (void)pool;
    static const gchar *options[] = {GST_BUFFER_POOL_OPTION_NVDS_META, NULL};
    return options;
}

static gboolean gst_nvds_buffer_pool_set_config(GstBufferPool *pool, GstStructure *config)
{
    GstNvDsBufferPool *nvpool = GST_NVDS_BUFFER_POOL(pool);
    GstCaps *caps = NULL;
    guint size = 0, minb = 0, maxb = 0;
    gst_buffer_pool_config_get_params(config, &caps, &size, &minb, &maxb);
    guint memtype = NVBUF_MEM_SYSTEM, gpu_id = 0, batch = 1;
    gst_structure_get_uint(config, "memtype", &memtype);
    gst_structure_get_uint(config, "gpu-id", &gpu_id);
    gst_structure_get_uint(config, "batch-size", &batch);
    gint w = 0, h = 0;
    if (caps && gst_caps_is_fixed(caps)) {
        GstStructure *s = gst_caps_get_structure(caps, 0);
        gst_structure_get_int(s, "width", &w);
        gst_structure_get_int(s, "height", &h);
    }
    nvpool->priv->memtype = memtype;
    nvpool->priv->gpu_id = gpu_id;
    nvpool->priv->batch_size = batch ? batch : 1;
    nvpool->priv->width = w;
    nvpool->priv->height = h;
    nvpool->priv->attach_meta =
        gst_buffer_pool_config_has_option(config, GST_BUFFER_POOL_OPTION_NVDS_META);
    if (size < sizeof(NvBufSurface))
        gst_buffer_pool_config_set_params(config, caps, (guint)sizeof(NvBufSurface), minb, maxb);
    return GST_BUFFER_POOL_CLASS(gst_nvds_buffer_pool_parent_class)->set_config(pool, config);
}

static void free_surf(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static GstFlowReturn gst_nvds_buffer_pool_alloc(GstBufferPool *pool, GstBuffer **buffer,
                                                GstBufferPoolAcquireParams *params)
{
    (void)params;
    GstNvDsBufferPool *nvpool = GST_NVDS_BUFFER_POOL(pool);
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof p);
    p.gpuId = nvpool->priv->gpu_id;
    p.width = nvpool->priv->width > 0 ? (uint32_t)nvpool->priv->width : 2;
    p.height = nvpool->priv->height > 0 ? (uint32_t)nvpool->priv->height : 2;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = (NvBufSurfaceMemType)nvpool->priv->memtype;
    NvBufSurface *surf = NULL;
    uint32_t batch = nvpool->priv->batch_size ? nvpool->priv->batch_size : 1;
    if (NvBufSurfaceCreate(&surf, batch, &p) != 0) {
        p.memType = NVBUF_MEM_SYSTEM;
        if (NvBufSurfaceCreate(&surf, batch, &p) != 0)
            return GST_FLOW_ERROR;
    }
    GstBuffer *buf = gst_buffer_new_wrapped_full(0, surf, sizeof(NvBufSurface), 0,
                                                 sizeof(NvBufSurface), surf, free_surf);
    if (!buf) {
        NvBufSurfaceDestroy(surf);
        return GST_FLOW_ERROR;
    }
    if (nvpool->priv->attach_meta) {
        NvDsBatchMeta *b = nvds_create_batch_meta(batch);
        if (b)
            gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func,
                                     nvds_batch_meta_release_func);
    }
    *buffer = buf;
    return GST_FLOW_OK;
}

static void gst_nvds_buffer_pool_finalize(GObject *obj)
{
    GstNvDsBufferPool *p = GST_NVDS_BUFFER_POOL(obj);
    g_free(p->priv);
    p->priv = NULL;
    G_OBJECT_CLASS(gst_nvds_buffer_pool_parent_class)->finalize(obj);
}

static void gst_nvds_buffer_pool_class_init(GstNvDsBufferPoolClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstBufferPoolClass *p = GST_BUFFER_POOL_CLASS(klass);
    gobject_class->finalize = gst_nvds_buffer_pool_finalize;
    p->get_options = gst_nvds_buffer_pool_get_options;
    p->set_config = gst_nvds_buffer_pool_set_config;
    p->alloc_buffer = gst_nvds_buffer_pool_alloc;
}

static void gst_nvds_buffer_pool_init(GstNvDsBufferPool *pool)
{
    pool->priv = g_new0(GstNvDsBufferPoolPrivate, 1);
    pool->priv->memtype = NVBUF_MEM_SYSTEM;
    pool->priv->batch_size = 1;
}

GstBufferPool *gst_nvds_buffer_pool_new(void)
{
    GstNvDsBufferPool *pool = g_object_new(GST_TYPE_NVDS_BUFFER_POOL, NULL);
    return pool ? GST_BUFFER_POOL_CAST(pool) : NULL;
}

gint64 nvds_get_current_utc_time(void)
{
    return g_get_real_time() / 1000;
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

guint nvds_bin_bus_handler(GstElement *bin, GMainLoop *loop)
{
    if (!bin || !loop)
        return 0;
    GstBus *bus = gst_element_get_bus(bin);
    if (!bus)
        return 0;
    guint id = gst_bus_add_watch(bus, nvds_bus_handler, loop);
    gst_object_unref(bus);
    return id;
}

static void on_source_setup(GstElement *bin, GstElement *src, gpointer user)
{
    (void)bin;
    (void)user;
    configure_source_for_ntp_sync(src);
}

void configure_source_for_ntp_sync(GstElement *src_elem)
{
    if (!src_elem)
        return;
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(src_elem), "ntp-sync"))
        g_object_set(src_elem, "ntp-sync", TRUE, NULL);
    if (g_signal_lookup("source-setup", G_OBJECT_TYPE(src_elem)) &&
        !g_object_get_data(G_OBJECT(src_elem), "nvds-ntp-setup")) {
        g_signal_connect(src_elem, "source-setup", G_CALLBACK(on_source_setup), NULL);
        g_object_set_data(G_OBJECT(src_elem), "nvds-ntp-setup", GINT_TO_POINTER(1));
    }
}
