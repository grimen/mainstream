/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvreplaysrc (issue #260; factory renamed in #342).
 *
 * Derived BEFORE implementation from:
 *   - GitHub #260 / PARITY §4: loop a file URI (filesrc / nvurisrcbin wrap).
 *     Properties `uri` and `file-loop`. Do not rewrite nvurisrcbin except
 *     factory_make. Out: includes/.
 *   - #342: DS 9.1 `nvreplay` is the MOT-label replay transform
 *     (src/gst-plugins/gst-nvreplay, test_nvreplay.c). The #260 loop source
 *     keeps working under the mainstream-only factory `nvreplaysrc`, same
 *     plugin, same rank.
 *   - Packet brief: GstBin source; inner is nvurisrcbin else filesrc.
 *
 * CPU CI: property / caps / rank only — no decoder, no PLAYING.
 * Live loop is test_nvreplaysrc_live.c (SKIP without decoder).
 */
#include <stdio.h>
#include <string.h>

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

#include "gstnvreplay.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_ds_props[] = {"uri", "file-loop"};

static GstElement *make_src(void)
{
    GstElement *e = gst_element_factory_make("nvreplaysrc", NULL);
    CHECK(e != NULL, "nvreplaysrc factory");
    return e;
}

static gboolean caps_has(const GstCaps *caps, const char *needle)
{
    gchar *s;
    gboolean ok;

    if (!caps)
        return FALSE;
    s = gst_caps_to_string(caps);
    ok = s && strstr(s, needle) != NULL;
    g_free(s);
    return ok;
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static GstElement *direct_child_by_factory(GstElement *bin, const char *name)
{
    GstIterator *it;
    GValue v = G_VALUE_INIT;
    GstElement *found = NULL;

    if (!GST_IS_BIN(bin))
        return NULL;
    it = gst_bin_iterate_elements(GST_BIN(bin));
    while (gst_iterator_next(it, &v) == GST_ITERATOR_OK) {
        GstElement *e = g_value_get_object(&v);
        GstElementFactory *f = gst_element_get_factory(e);
        const gchar *fn = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
        if (fn && strcmp(fn, name) == 0) {
            found = gst_object_ref(e);
            g_value_unset(&v);
            break;
        }
        g_value_unset(&v);
    }
    gst_iterator_free(it);
    return found;
}

static void test_factory_gtype_rank(void)
{
    GstElement *e = make_src();
    GstElementFactory *f;
    GstElementClass *klass;
    const gchar *klass_str;
    guint rank;

    if (!e)
        return;
    CHECK(GST_IS_BIN(e), "nvreplaysrc is a GstBin");
    CHECK(GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SOURCE), "GST_ELEMENT_FLAG_SOURCE");
    CHECK(!GST_IS_BASE_TRANSFORM(e), "nvreplaysrc is a source, not GstBaseTransform");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "nvreplaysrc") == 0, "factory name nvreplaysrc");
        rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
        CHECK(rank == GST_RANK_PRIMARY, "rank PRIMARY (as shipped in #260)");
    }
    klass = GST_ELEMENT_GET_CLASS(e);
    klass_str = gst_element_class_get_metadata(klass, GST_ELEMENT_METADATA_KLASS);
    CHECK(klass_str && strstr(klass_str, "Source") != NULL, "klass Source");
    CHECK(gst_element_class_get_pad_template(klass, "sink") == NULL,
          "no sink pad (source factory, not MOT-label transform)");
    gst_object_unref(e);
}

static void test_ds_property_names(void)
{
    GstElement *e = make_src();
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
    GstElement *e = make_src();
    gchar *uri = (gchar *)"x";
    gboolean loop = TRUE;

    if (!e)
        return;
    g_object_get(e, "uri", &uri, "file-loop", &loop, NULL);
    CHECK(uri == NULL, "uri default NULL");
    CHECK(loop == FALSE, "file-loop default FALSE (same as nvurisrcbin)");
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_src();
    gchar *uri = NULL;
    gboolean loop = FALSE;

    if (!e)
        return;
    g_object_set(e, "uri", "file:///tmp/a.mp4", "file-loop", TRUE, NULL);
    g_object_get(e, "uri", &uri, "file-loop", &loop, NULL);
    CHECK(uri && strcmp(uri, "file:///tmp/a.mp4") == 0, "uri file:// roundtrip");
    CHECK(loop == TRUE, "file-loop set TRUE");
    g_free(uri);
    g_object_set(e, "uri", "file:///tmp/b.h264", "file-loop", FALSE, NULL);
    g_object_get(e, "uri", &uri, "file-loop", &loop, NULL);
    CHECK(uri && strcmp(uri, "file:///tmp/b.h264") == 0, "uri second file:// roundtrip");
    CHECK(loop == FALSE, "file-loop set FALSE");
    g_free(uri);
    gst_object_unref(e);
}

static void test_pad_template(void)
{
    GstElement *e = make_src();
    GstElementClass *klass;
    GstPadTemplate *src;
    GstPad *pad;
    GstCaps *caps;

    if (!e)
        return;
    klass = GST_ELEMENT_GET_CLASS(e);
    src = gst_element_class_get_pad_template(klass, "src");
    CHECK(src != NULL, "pad template src");
    if (src) {
        CHECK(GST_PAD_TEMPLATE_DIRECTION(src) == GST_PAD_SRC, "src is SRC");
        CHECK(GST_PAD_TEMPLATE_PRESENCE(src) == GST_PAD_ALWAYS, "src ALWAYS");
        caps = gst_pad_template_get_caps(src);
        CHECK(caps_has(caps, "video/x-raw") || caps_has(caps, "ANY") || caps_has(caps, "NV12"),
              "src caps video");
        if (caps)
            gst_caps_unref(caps);
    }
    pad = gst_element_get_static_pad(e, "src");
    CHECK(pad != NULL, "static src pad present");
    if (pad)
        gst_object_unref(pad);
    gst_object_unref(e);
}

static void test_inner_factory(void)
{
    GstElement *e = make_src();
    GstElement *nvuri, *filesrc, *uridecode;

    if (!e)
        return;
    nvuri = direct_child_by_factory(e, "nvurisrcbin");
    filesrc = direct_child_by_factory(e, "filesrc");
    uridecode = direct_child_by_factory(e, "uridecodebin");
    CHECK(nvuri != NULL || filesrc != NULL, "direct inner is nvurisrcbin or filesrc");
    CHECK(uridecode == NULL, "do not factory_make uridecodebin as nvreplaysrc inner");
    if (nvuri && have_factory("nvurisrcbin")) {
        gchar *uri = NULL;
        gboolean loop = TRUE;
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(nvuri), "uri"))
            g_object_get(nvuri, "uri", &uri, NULL);
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(nvuri), "file-loop"))
            g_object_get(nvuri, "file-loop", &loop, NULL);
        CHECK(uri == NULL, "inner nvurisrcbin uri follows default");
        CHECK(loop == FALSE, "inner nvurisrcbin file-loop follows default");
        g_free(uri);
    }
    if (nvuri)
        gst_object_unref(nvuri);
    if (filesrc)
        gst_object_unref(filesrc);
    if (uridecode)
        gst_object_unref(uridecode);
    gst_object_unref(e);
}

static void test_forwards_uri_file_loop(void)
{
    GstElement *e = make_src();
    GstElement *inner;

    if (!e)
        return;
    g_object_set(e, "uri", "file:///tmp/replay.mp4", "file-loop", TRUE, NULL);
    inner = direct_child_by_factory(e, "nvurisrcbin");
    if (!inner)
        inner = direct_child_by_factory(e, "filesrc");
    CHECK(inner != NULL, "inner after set_property");
    if (inner) {
        GstElementFactory *f = gst_element_get_factory(inner);
        const gchar *fn = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
        if (fn && strcmp(fn, "nvurisrcbin") == 0) {
            gchar *uri = NULL;
            gboolean loop = FALSE;
            g_object_get(inner, "uri", &uri, "file-loop", &loop, NULL);
            CHECK(uri && strcmp(uri, "file:///tmp/replay.mp4") == 0, "forward uri to nvurisrcbin");
            CHECK(loop == TRUE, "forward file-loop to nvurisrcbin");
            g_free(uri);
        }
        else if (fn && strcmp(fn, "filesrc") == 0) {
            gchar *loc = NULL;
            if (g_object_class_find_property(G_OBJECT_GET_CLASS(inner), "location")) {
                g_object_get(inner, "location", &loc, NULL);
                CHECK(loc && strcmp(loc, "/tmp/replay.mp4") == 0,
                      "filesrc location from file:// URI");
                g_free(loc);
            }
        }
        gst_object_unref(inner);
    }
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_replay_register(NULL), "register nvreplay plugin features");
    test_factory_gtype_rank();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_pad_template();
    test_inner_factory();
    test_forwards_uri_file_loop();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvreplaysrc contract ok\n");
    return 0;
}
