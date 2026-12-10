/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsucx.
 *
 * Derived from the public DS 9.1 Gst-NvDsUcx table
 * (https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsucx.html)
 * BEFORE implementation: factory nvdsucx plus DS names nvdsucxserversink /
 * nvdsucxclientsink / nvdsucxserversrc / nvdsucxclientsrc. Property names
 * addr, port, buf-type, gpu-id, raw-buf-size, nvbuf-memory-type, num-nvbuf,
 * nvbuf-batch-size, num-conns. Live UCX roundtrip is test_nvdsucx_live.c.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvdsucx.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_sink_props[] = {
    "addr",         "port",
    "buf-type",     "gpu-id",
    "raw-buf-size", "nvbuf-memory-type",
    "num-nvbuf",    "nvbuf-batch-size",
    "num-conns",
};

static const char *k_src_props[] = {
    "addr",         "port",
    "buf-type",     "gpu-id",
    "raw-buf-size", "nvbuf-memory-type",
    "num-nvbuf",    "nvbuf-batch-size",
};

static GstElement *make_named(const char *name)
{
    GstElement *e = gst_element_factory_make(name, NULL);
    CHECK(e != NULL, name);
    return e;
}

static void test_factories(void)
{
    static const char *names[] = {"nvdsucx", "nvdsucxserversink", "nvdsucxclientsink",
                                  "nvdsucxserversrc", "nvdsucxclientsrc"};
    GstElementFactory *f;
    size_t i;
    for (i = 0; i < G_N_ELEMENTS(names); i++) {
        GstElement *e = make_named(names[i]);
        if (!e)
            continue;
        f = gst_element_get_factory(e);
        CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              names[i]);
        if (strstr(names[i], "sink") || g_strcmp0(names[i], "nvdsucx") == 0)
            CHECK(GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SINK) ||
                      gst_element_get_static_pad(e, "sink") != NULL,
                  "sink pad");
        if (strstr(names[i], "src")) {
            GstPad *p = gst_element_get_static_pad(e, "src");
            CHECK(p != NULL, "src pad");
            if (p)
                gst_object_unref(p);
        }
        {
            GstPad *p = gst_element_get_static_pad(e, "sink");
            if (p)
                gst_object_unref(p);
        }
        gst_object_unref(e);
    }
}

static void check_props(GstElement *e, const char **names, size_t n)
{
    size_t i;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    for (i = 0; i < n; i++)
        CHECK(g_object_class_find_property(klass, names[i]) != NULL, names[i]);
}

static void test_ds_property_names(void)
{
    GstElement *ucx = make_named("nvdsucx");
    GstElement *ss = make_named("nvdsucxserversink");
    GstElement *cs = make_named("nvdsucxclientsink");
    GstElement *sr = make_named("nvdsucxserversrc");
    GstElement *cr = make_named("nvdsucxclientsrc");
    if (ucx) {
        check_props(ucx, k_sink_props, G_N_ELEMENTS(k_sink_props));
        gst_object_unref(ucx);
    }
    if (ss) {
        check_props(ss, k_sink_props, G_N_ELEMENTS(k_sink_props));
        gst_object_unref(ss);
    }
    if (cs) {
        check_props(cs, k_sink_props, G_N_ELEMENTS(k_sink_props) - 1); /* no num-conns */
        gst_object_unref(cs);
    }
    if (sr) {
        check_props(sr, k_src_props, G_N_ELEMENTS(k_src_props));
        gst_object_unref(sr);
    }
    if (cr) {
        check_props(cr, k_src_props, G_N_ELEMENTS(k_src_props));
        gst_object_unref(cr);
    }
}

static void test_property_defaults_and_roundtrip(void)
{
    GstElement *e = make_named("nvdsucx");
    gchar *addr = (gchar *)"x";
    guint port = 0, gpu = 99, raw = 0, nnv = 0, batch = 0, nconn = 0;
    gint buf_type = -1, mem = -1;
    if (!e)
        return;
    g_object_get(e, "addr", &addr, "port", &port, "buf-type", &buf_type, "gpu-id", &gpu,
                 "raw-buf-size", &raw, "nvbuf-memory-type", &mem, "num-nvbuf", &nnv,
                 "nvbuf-batch-size", &batch, "num-conns", &nconn, NULL);
    CHECK(addr && strcmp(addr, "127.0.0.1") == 0, "addr default 127.0.0.1");
    CHECK(port == 7174, "port default 7174");
    CHECK(buf_type == 0, "buf-type default 0 (video)");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(raw == 8192, "raw-buf-size default 8192");
    CHECK(mem == 3, "nvbuf-memory-type default 3 (unified)");
    CHECK(nnv == 4, "num-nvbuf default 4");
    CHECK(batch == 1, "nvbuf-batch-size default 1");
    CHECK(nconn == 1, "num-conns default 1");
    g_free(addr);
    g_object_set(e, "addr", "192.168.100.1", "port", 4000, "buf-type", 4, "gpu-id", 1u,
                 "raw-buf-size", 1024u, "nvbuf-memory-type", 2, "num-nvbuf", 8u, "nvbuf-batch-size",
                 4u, "num-conns", 2u, NULL);
    addr = NULL;
    port = 0;
    buf_type = 0;
    gpu = 0;
    raw = 0;
    mem = 0;
    nnv = 0;
    batch = 0;
    nconn = 0;
    g_object_get(e, "addr", &addr, "port", &port, "buf-type", &buf_type, "gpu-id", &gpu,
                 "raw-buf-size", &raw, "nvbuf-memory-type", &mem, "num-nvbuf", &nnv,
                 "nvbuf-batch-size", &batch, "num-conns", &nconn, NULL);
    CHECK(addr && strcmp(addr, "192.168.100.1") == 0, "addr set");
    CHECK(port == 4000, "port set");
    CHECK(buf_type == 4, "buf-type text");
    CHECK(gpu == 1, "gpu-id set");
    CHECK(raw == 1024, "raw-buf-size set");
    CHECK(mem == 2, "nvbuf-memory-type set");
    CHECK(nnv == 8, "num-nvbuf set");
    CHECK(batch == 4, "nvbuf-batch-size set");
    CHECK(nconn == 2, "num-conns set");
    g_free(addr);
    gst_object_unref(e);
}

/* Every factory reports the DS defaults and keeps what is set, sources too. */
static void test_every_factory_defaults_and_roundtrip(void)
{
    static const char *names[] = {"nvdsucxserversink", "nvdsucxclientsink", "nvdsucxserversrc",
                                  "nvdsucxclientsrc"};
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        GstElement *e = make_named(names[i]);
        gchar *addr = NULL;
        guint port = 0, gpu = 99, raw = 0, nnv = 0, batch = 0;
        gint buf_type = -1, mem = -1;
        if (!e)
            continue;
        g_object_get(e, "addr", &addr, "port", &port, "buf-type", &buf_type, "gpu-id", &gpu,
                     "raw-buf-size", &raw, "nvbuf-memory-type", &mem, "num-nvbuf", &nnv,
                     "nvbuf-batch-size", &batch, NULL);
        CHECK(addr && strcmp(addr, "127.0.0.1") == 0 && port == 7174 && buf_type == 0 && gpu == 0 &&
                  raw == 8192 && mem == 3 && nnv == 4 && batch == 1,
              names[i]);
        g_free(addr);
        g_object_set(e, "addr", "10.0.0.2", "port", 9000u, "buf-type", 1, "gpu-id", 2u,
                     "raw-buf-size", 512u, "nvbuf-memory-type", 1, "num-nvbuf", 2u,
                     "nvbuf-batch-size", 3u, NULL);
        g_object_get(e, "addr", &addr, "port", &port, "buf-type", &buf_type, "gpu-id", &gpu,
                     "raw-buf-size", &raw, "nvbuf-memory-type", &mem, "num-nvbuf", &nnv,
                     "nvbuf-batch-size", &batch, NULL);
        CHECK(addr && strcmp(addr, "10.0.0.2") == 0 && port == 9000 && buf_type == 1 && gpu == 2 &&
                  raw == 512 && mem == 1 && nnv == 2 && batch == 3,
              names[i]);
        g_free(addr);
        gst_object_unref(e);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsucx_register(NULL), "register nvdsucx");
    test_factories();
    test_ds_property_names();
    test_property_defaults_and_roundtrip();
    test_every_factory_defaults_and_roundtrip();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsucx: all checks passed\n");
    return 0;
}
