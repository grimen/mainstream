/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* A10 contract: gstnvdsbufferpool.h + nvdsgstutils.h + bus/NTP call sites. */
#include "gstnvdsbufferpool.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

extern gint64 nvds_get_current_utc_time(void);
extern guint nvds_bin_bus_handler(GstElement *, GMainLoop *);
extern void configure_source_for_ntp_sync(GstElement *);

static int fails = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (m));                          \
            fails++;                                                                               \
        }                                                                                          \
    } while (0)

typedef struct {
    GObject parent;
    gboolean ntp_sync;
} FakeSrc;
typedef struct {
    GObjectClass parent;
} FakeSrcClass;
static GType fake_src_get_type(void);
static void fake_src_set(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    (void)id;
    if (!strcmp(p->name, "ntp-sync"))
        ((FakeSrc *)o)->ntp_sync = g_value_get_boolean(v);
}
static void fake_src_get(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    (void)id;
    if (!strcmp(p->name, "ntp-sync"))
        g_value_set_boolean(v, ((FakeSrc *)o)->ntp_sync);
}
static void fake_src_init(FakeSrc *s)
{
    s->ntp_sync = FALSE;
}
static void fake_src_class_init(FakeSrcClass *k)
{
    G_OBJECT_CLASS(k)->set_property = fake_src_set;
    G_OBJECT_CLASS(k)->get_property = fake_src_get;
    g_object_class_install_property(
        G_OBJECT_CLASS(k), 1,
        g_param_spec_boolean("ntp-sync", "ntp", "n", FALSE, G_PARAM_READWRITE));
}
G_DEFINE_TYPE(FakeSrc, fake_src, G_TYPE_OBJECT)

/* GstBin with a source-setup signal (uridecodebin contract). */
typedef struct {
    GstBin parent;
} FakeUri;
typedef struct {
    GstBinClass parent;
} FakeUriClass;
static GType fake_uri_get_type(void);
static void fake_uri_class_init(FakeUriClass *k)
{
    g_signal_new("source-setup", G_TYPE_FROM_CLASS(k), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                 G_TYPE_NONE, 1, GST_TYPE_ELEMENT);
}
static void fake_uri_init(FakeUri *b)
{
    (void)b;
}
G_DEFINE_TYPE(FakeUri, fake_uri, GST_TYPE_BIN)

static gboolean g_timed_out;
static gboolean timeout_fail(gpointer loop)
{
    g_timed_out = TRUE;
    g_main_loop_quit((GMainLoop *)loop);
    return G_SOURCE_REMOVE;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    GstBufferPool *pool = gst_nvds_buffer_pool_new();
    CHECK(pool != NULL, "pool created");
    CHECK(GST_IS_NVDS_BUFFER_POOL(pool), "is NvDs pool");
    CHECK(GST_IS_BUFFER_POOL(pool), "is GstBufferPool subclass");
    const gchar *const *opts = gst_buffer_pool_get_options(pool);
    CHECK(opts != NULL, "options vector");
    int found = 0, nopt = 0;
    if (opts) {
        for (; opts[nopt]; nopt++)
            if (!strcmp(opts[nopt], GST_BUFFER_POOL_OPTION_NVDS_META))
                found = 1;
    }
    CHECK(found, "options contain GST_BUFFER_POOL_OPTION_NVDS_META");
    CHECK(opts && opts[nopt] == NULL, "options NULL-terminated");
    CHECK(gst_nvds_buffer_pool_get_type() != 0, "type id stable");

    GstStructure *config = gst_buffer_pool_get_config(pool);
    GstCaps *caps = gst_caps_from_string("video/x-raw,width=16,height=8,format=RGBA");
    gst_buffer_pool_config_set_params(config, caps, (guint)sizeof(NvBufSurface), 1, 1);
    gst_buffer_pool_config_add_option(config, GST_BUFFER_POOL_OPTION_NVDS_META);
    gst_structure_set(config, "memtype", G_TYPE_UINT, (guint)NVBUF_MEM_SYSTEM, "gpu-id",
                      G_TYPE_UINT, 0, "batch-size", G_TYPE_UINT, 1, NULL);
    CHECK(gst_buffer_pool_set_config(pool, config), "set_config");
    gst_caps_unref(caps);
    CHECK(gst_buffer_pool_set_active(pool, TRUE), "set_active");
    GstBuffer *buf = NULL;
    CHECK(gst_buffer_pool_acquire_buffer(pool, &buf, NULL) == GST_FLOW_OK && buf, "acquire");
    GstMapInfo map;
    CHECK(gst_buffer_map(buf, &map, GST_MAP_READ), "map");
    CHECK(map.size >= sizeof(NvBufSurface), "descriptor size");
    NvBufSurface *surf = (NvBufSurface *)map.data;
    CHECK(surf && surf->batchSize >= 1, "NvBufSurface in buffer");
    CHECK(surf->memType == NVBUF_MEM_SYSTEM, "SYSTEM memType");
    gst_buffer_unmap(buf, &map);
    CHECK(gst_buffer_get_nvds_batch_meta(buf) != NULL, "NVDS meta attached");
    gst_buffer_unref(buf);
    gst_buffer_pool_set_active(pool, FALSE);
    gst_object_unref(pool);

    gint64 t1 = nvds_get_current_utc_time(), t2 = nvds_get_current_utc_time();
    CHECK(t2 >= t1 && t1 > 1600000000000LL, "utc ms epoch-scale monotonic");

    GstElement *src = (GstElement *)g_object_new(fake_src_get_type(), NULL);
    configure_source_for_ntp_sync(src);
    gboolean v = FALSE;
    g_object_get(src, "ntp-sync", &v, NULL);
    CHECK(v == TRUE, "ntp-sync set on property-bearing source");
    gst_object_unref(src);

    GstElement *plain = gst_element_factory_make("fakesrc", NULL);
    configure_source_for_ntp_sync(plain);
    CHECK(plain != NULL, "absent properties tolerated");
    gst_object_unref(plain);

    /* uridecodebin-shaped: source-setup configures the inner rtspsrc-like elem. */
    GstElement *uri = (GstElement *)g_object_new(fake_uri_get_type(), NULL);
    configure_source_for_ntp_sync(uri);
    GstElement *inner = (GstElement *)g_object_new(fake_src_get_type(), NULL);
    g_signal_emit_by_name(uri, "source-setup", inner);
    v = FALSE;
    g_object_get(inner, "ntp-sync", &v, NULL);
    CHECK(v == TRUE, "source-setup configured inner ntp-sync");
    gst_object_unref(inner);
    gst_object_unref(uri);

    GstElement *real_uri = gst_element_factory_make("uridecodebin", NULL);
    if (real_uri) {
        configure_source_for_ntp_sync(real_uri);
        CHECK(g_signal_handler_find(real_uri, G_SIGNAL_MATCH_ID,
                                    g_signal_lookup("source-setup", G_OBJECT_TYPE(real_uri)), 0,
                                    NULL, NULL, NULL) != 0,
              "uridecodebin source-setup connected");
        gst_object_unref(real_uri);
    }

    GstElement *bin = gst_pipeline_new("p");
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    CHECK(nvds_bin_bus_handler(NULL, loop) == 0, "NULL bin");
    guint id = nvds_bin_bus_handler(bin, loop);
    CHECK(id > 0, "watch installed");
    g_timed_out = FALSE;
    guint to = g_timeout_add(2000, timeout_fail, loop);
    gst_element_set_state(bin, GST_STATE_PLAYING);
    gst_element_post_message(bin, gst_message_new_eos(GST_OBJECT(bin)));
    g_main_loop_run(loop);
    g_source_remove(to);
    CHECK(!g_timed_out, "EOS quit the loop");
    g_source_remove(id);
    gst_element_set_state(bin, GST_STATE_NULL);
    g_main_loop_unref(loop);
    gst_object_unref(bin);

    if (fails) {
        fprintf(stderr, "\n%d FAILURES\n", fails);
        return 1;
    }
    printf("all nvdsgst_helper conformance tests passed\n");
    return 0;
}
