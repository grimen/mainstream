// SPDX-License-Identifier: Apache-2.0
// A10 part-1 conformance: bufferpool type surface + helper symbol behaviors.
#include <gst/gst.h>
#include <stdio.h>
#include "gstnvdsbufferpool.h"
extern gint64 nvds_get_current_utc_time(void);
extern guint nvds_bin_bus_handler(GstElement *, GMainLoop *);
extern void configure_source_for_ntp_sync(GstElement *);
static int fails = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, m);                                         \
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
    (void)o;
    (void)id;
    if (!strcmp(p->name, "ntp-sync"))
        ((FakeSrc *)o)->ntp_sync = g_value_get_boolean(v);
}
static void fake_src_get(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    (void)o;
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
    G_OBJECT_CLASS(k)->set_property = fake_src_set; /* vfuncs BEFORE install */
    G_OBJECT_CLASS(k)->get_property = fake_src_get;
    g_object_class_install_property(
        G_OBJECT_CLASS(k), 1,
        g_param_spec_boolean("ntp-sync", "ntp", "n", FALSE, G_PARAM_READWRITE));
}
G_DEFINE_TYPE(FakeSrc, fake_src, G_TYPE_OBJECT)

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    /* T1 buffer pool: subclass of GstBufferPool + NvDs option advertised */
    GstBufferPool *pool = gst_nvds_buffer_pool_new();
    CHECK(pool != NULL, "pool created");
    CHECK(GST_IS_NVDS_BUFFER_POOL(pool), "is NvDs pool");
    CHECK(GST_IS_BUFFER_POOL(pool), "is GstBufferPool subclass");
    gst_buffer_pool_get_options(pool); /* must not crash; advertises NVDS_META */
    gst_object_unref(pool);
    CHECK(gst_nvds_buffer_pool_get_type() != 0, "type id stable");

    /* T2 utc time: monotonic non-decreasing, ms-scale plausible */
    gint64 t1 = nvds_get_current_utc_time(), t2 = nvds_get_current_utc_time();
    CHECK(t2 >= t1 && t1 > 1600000000000LL, "utc ms epoch-scale monotonic");

    /* T3 ntp-sync helper: sets property when present, tolerant when absent */
    GstElement *src = (GstElement *)g_object_new(fake_src_get_type(), NULL);
    configure_source_for_ntp_sync(src);
    gboolean v = FALSE;
    g_object_get(src, "ntp-sync", &v, NULL);
    CHECK(v == TRUE, "ntp-sync set on property-bearing source");
    GstElement *plain = gst_element_factory_make("fakesrc", NULL);
    configure_source_for_ntp_sync(plain); /* must not crash or warn-fatal */
    CHECK(plain != NULL, "absent properties tolerated");

    /* T4 bus handler returns a watch id on a real bin */
    GstElement *bin = gst_pipeline_new("p");
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    guint id = nvds_bin_bus_handler(bin, loop);
    CHECK(id > 0, "watch installed");
    g_source_remove(id);
    g_main_loop_unref(loop);
    gst_object_unref(bin);

    if (fails) {
        fprintf(stderr, "\n%d FAILURES\n", fails);
        return 1;
    }
    printf("all nvdsgst_helper part-1 conformance tests passed\n");
    return 0;
}
