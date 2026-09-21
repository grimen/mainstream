/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdynamicsrcbin (issue #258).
 *
 * Derived from the public DS 9.1 Gst-nvdsdynamicsrcbin table
 *   DS_plugin_gst-nvdsdynamicsrcbin.html
 * GREEN Apache gstnvdsdynamicsrcbin.c (signal names/arity, pad "src"
 * ALWAYS / ANY, rank PRIMARY, current-file / current-id / gpu-id) and
 * the packet gate (factory nvdynamicsrcbin; programmatic add/remove)
 * BEFORE implementation. CPU: factory / properties / signals only —
 * PLAYING lives in test_nvdynamicsrcbin_live.c (SKIP ^SKIP).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvdynamicsrcbin.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_ds_props[] = {
    "current-file", "current-id", "gpu-id", "async-handling", "message-forward",
};

static GstElement *make_bin(void)
{
    GstElement *e = gst_element_factory_make("nvdynamicsrcbin", NULL);
    CHECK(e != NULL, "nvdynamicsrcbin factory");
    return e;
}

static void test_factory_gtype_rank(void)
{
    GstElement *e = make_bin();
    GstElement *alias;
    GstElementFactory *f;
    guint rank;

    if (!e)
        return;
    CHECK(GST_IS_BIN(e), "nvdynamicsrcbin is a GstBin");
    CHECK(GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SOURCE), "GST_ELEMENT_FLAG_SOURCE");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "nvdynamicsrcbin") == 0, "factory name nvdynamicsrcbin");
        rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
        CHECK(rank == GST_RANK_PRIMARY, "rank PRIMARY (ELEMENTS.md / NVIDIA)");
    }
    gst_object_unref(e);

    alias = gst_element_factory_make("nvdsdynamicsrcbin", NULL);
    CHECK(alias != NULL, "nvdsdynamicsrcbin NVIDIA factory alias");
    if (alias) {
        CHECK(GST_IS_BIN(alias), "nvdsdynamicsrcbin is a GstBin");
        gst_object_unref(alias);
    }
}

static void test_ds_property_names(void)
{
    GstElement *e = make_bin();
    GObjectClass *klass;
    size_t i;

    if (!e)
        return;
    klass = G_OBJECT_GET_CLASS(e);
    for (i = 0; i < G_N_ELEMENTS(k_ds_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_ds_props[i]);
        CHECK(ps != NULL, k_ds_props[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_bin();
    gchar *file = (gchar *)"x";
    gint id = 99;
    guint gpu = 99;

    if (!e)
        return;
    g_object_get(e, "current-file", &file, "current-id", &id, "gpu-id", &gpu, NULL);
    CHECK(file == NULL, "current-file default NULL (DS 9.1 table)");
    CHECK(id == -1, "current-id default -1 (DS 9.1 table)");
    CHECK(gpu == 0, "gpu-id default 0");
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_bin();
    guint gpu = 0;
    gint id = 0;
    gchar *file = (gchar *)"x";

    if (!e)
        return;
    g_object_set(e, "gpu-id", 2u, NULL);
    g_object_get(e, "gpu-id", &gpu, "current-id", &id, "current-file", &file, NULL);
    CHECK(gpu == 2, "gpu-id set 2");
    CHECK(id == -1, "current-id stays -1 until add-source");
    CHECK(file == NULL, "current-file stays NULL until add-source");
    gst_object_unref(e);
}

static void test_pad_template(void)
{
    GstElement *e = make_bin();
    GstElementClass *klass;
    GstPadTemplate *src;
    GstPad *pad;

    if (!e)
        return;
    klass = GST_ELEMENT_GET_CLASS(e);
    src = gst_element_class_get_pad_template(klass, "src");
    CHECK(src != NULL, "pad template src");
    if (src) {
        CHECK(GST_PAD_TEMPLATE_DIRECTION(src) == GST_PAD_SRC, "src is SRC");
        CHECK(GST_PAD_TEMPLATE_PRESENCE(src) == GST_PAD_ALWAYS, "src ALWAYS");
    }
    pad = gst_element_get_static_pad(e, "src");
    CHECK(pad != NULL, "static pad src present at construct");
    if (pad)
        gst_object_unref(pad);
    gst_object_unref(e);
}

static void test_signals(void)
{
    GstElement *e = make_bin();
    GType t;
    guint add_id, rem_id, term_id;
    GSignalQuery q;

    if (!e)
        return;
    t = G_OBJECT_TYPE(e);
    add_id = g_signal_lookup("add-source", t);
    rem_id = g_signal_lookup("remove-source", t);
    term_id = g_signal_lookup("terminate", t);
    CHECK(add_id != 0, "signal add-source");
    CHECK(rem_id != 0, "signal remove-source");
    CHECK(term_id != 0, "signal terminate");

    if (add_id) {
        g_signal_query(add_id, &q);
        CHECK(q.n_params == 2, "add-source arity 2 (file_path, source_id)");
        CHECK(q.return_type == G_TYPE_NONE, "add-source returns void");
        CHECK(q.n_params >= 2 && q.param_types[0] == G_TYPE_STRING, "add-source param0 string");
        CHECK(q.n_params >= 2 && q.param_types[1] == G_TYPE_INT, "add-source param1 int");
        CHECK((q.signal_flags & G_SIGNAL_ACTION) != 0, "add-source is ACTION");
    }
    if (rem_id) {
        g_signal_query(rem_id, &q);
        CHECK(q.n_params == 1, "remove-source arity 1 (source_id)");
        CHECK(q.return_type == G_TYPE_NONE, "remove-source returns void");
        CHECK(q.n_params >= 1 && q.param_types[0] == G_TYPE_INT, "remove-source param0 int");
        CHECK((q.signal_flags & G_SIGNAL_ACTION) != 0, "remove-source is ACTION");
    }
    if (term_id) {
        g_signal_query(term_id, &q);
        CHECK(q.n_params == 0, "terminate arity 0");
        CHECK(q.return_type == G_TYPE_NONE, "terminate returns void");
        CHECK((q.signal_flags & G_SIGNAL_ACTION) != 0, "terminate is ACTION");
    }
    gst_object_unref(e);
}

static void test_add_remove_queue_no_playing(void)
{
    GstElement *e = make_bin();
    gchar *file = NULL;
    gint id = 99;
    char path[] = "/tmp/nvdynamicsrcbin-contract-XXXXXX";
    int fd;

    if (!e)
        return;

    g_signal_emit_by_name(e, "add-source", "/no/such/nvdynamicsrcbin/missing.mp4", 1);
    g_object_get(e, "current-id", &id, "current-file", &file, NULL);
    CHECK(id == -1, "missing path does not become current-id");
    CHECK(file == NULL, "missing path does not become current-file");
    g_free(file);
    file = NULL;

    fd = mkstemp(path);
    CHECK(fd >= 0, "temp file for add-source");
    if (fd >= 0)
        close(fd);

    g_signal_emit_by_name(e, "add-source", path, 7);
    g_object_get(e, "current-id", &id, "current-file", &file, NULL);
    CHECK(id == 7, "add-source existing path sets current-id");
    CHECK(file && strcmp(file, path) == 0, "add-source existing path sets current-file");
    g_free(file);
    file = NULL;

    g_signal_emit_by_name(e, "add-source", path, 7);
    g_object_get(e, "current-id", &id, NULL);
    CHECK(id == 7, "duplicate source_id is ignored (still 7)");

    g_signal_emit_by_name(e, "add-source", path, 8);
    g_object_get(e, "current-id", &id, NULL);
    CHECK(id == 7, "second source is queued; current-id stays head");

    g_signal_emit_by_name(e, "remove-source", 8);
    g_object_get(e, "current-id", &id, NULL);
    CHECK(id == 7, "remove queued source leaves head");

    g_signal_emit_by_name(e, "remove-source", 7);
    g_object_get(e, "current-id", &id, "current-file", &file, NULL);
    CHECK(id == -1, "remove head clears current-id");
    CHECK(file == NULL, "remove head clears current-file");
    g_free(file);

    g_signal_emit_by_name(e, "add-source", "videotestsrc", 3);
    g_object_get(e, "current-id", &id, "current-file", &file, NULL);
    CHECK(id == 3, "add-source videotestsrc sets current-id");
    CHECK(file && strcmp(file, "videotestsrc") == 0, "add-source videotestsrc sets current-file");
    g_free(file);

    g_signal_emit_by_name(e, "terminate");
    g_signal_emit_by_name(e, "remove-source", 3);

    unlink(path);
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_dynamic_src_bin_register(NULL), "register nvdynamicsrcbin");
    test_factory_gtype_rank();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_pad_template();
    test_signals();
    test_add_remove_queue_no_playing();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdynamicsrcbin contract ok\n");
    return 0;
}
