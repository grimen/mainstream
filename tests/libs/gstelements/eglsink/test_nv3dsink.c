/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nv3dsink (issue #270), written BEFORE implementation
 * from:
 *
 *   - GitHub #270 / PARITY §5: factory `nv3dsink` is an alias of the
 *     existing `nveglglessink` bin (apps pick by name). Same klass/rank.
 *   - Packet gate: gst_element_factory_make("nv3dsink"); factory + caps.
 *     Live PLAYING is test_nv3dsink_live.c (SKIP without display, ^SKIP).
 *   - Public DS split: nveglglessink (dGPU) vs nv3dsink (Jetson); this
 *     packet keeps one GType so unmodified apps that factory_make
 *     "nv3dsink" negotiate the host fallback. Sink pad ALWAYS; video/x-raw
 *     NV12 must intersect (same template as nveglglessink). Rank PRIMARY.
 *
 * Out of scope: MapEglImage (#214), includes/, surface/.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnveglglessink.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_sink(const char *factory)
{
    GstElement *e = gst_element_factory_make(factory, NULL);
    CHECK(e != NULL, factory);
    return e;
}

static void test_factory_same_gtype_rank_klass(void)
{
    GstElement *egl = make_sink("nveglglessink");
    GstElement *nv3d = make_sink("nv3dsink");
    GstElementFactory *fe;
    GstElementFactory *f3;
    const gchar *ke;
    const gchar *k3;
    const gchar *name;
    guint rank_e;
    guint rank_3;

    if (!egl || !nv3d) {
        if (egl)
            gst_object_unref(egl);
        if (nv3d)
            gst_object_unref(nv3d);
        return;
    }

    CHECK(G_OBJECT_TYPE(egl) == G_OBJECT_TYPE(nv3d), "nv3dsink GType == nveglglessink");
    CHECK(GST_IS_BIN(nv3d), "nv3dsink is a GstBin");
    CHECK(GST_OBJECT_FLAG_IS_SET(nv3d, GST_ELEMENT_FLAG_SINK), "GST_ELEMENT_FLAG_SINK");

    fe = gst_element_factory_find("nveglglessink");
    f3 = gst_element_factory_find("nv3dsink");
    CHECK(fe != NULL && f3 != NULL, "both factories registered");
    if (fe && f3) {
        CHECK(gst_element_factory_get_element_type(fe) == gst_element_factory_get_element_type(f3),
              "factory element types match");
        rank_e = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(fe));
        rank_3 = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f3));
        CHECK(rank_e == rank_3, "same rank as nveglglessink");
        CHECK(rank_3 == GST_RANK_PRIMARY, "rank PRIMARY");
        ke = gst_element_factory_get_metadata(fe, GST_ELEMENT_METADATA_KLASS);
        k3 = gst_element_factory_get_metadata(f3, GST_ELEMENT_METADATA_KLASS);
        CHECK(ke && k3 && strcmp(ke, k3) == 0, "same klass metadata");
        CHECK(k3 && strstr(k3, "Sink") != NULL, "klass Sink");
        name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f3));
        CHECK(name && strcmp(name, "nv3dsink") == 0, "factory_find name nv3dsink");
    }
    if (fe)
        gst_object_unref(fe);
    if (f3)
        gst_object_unref(f3);

    gst_object_unref(egl);
    gst_object_unref(nv3d);
}

static void test_sink_caps(void)
{
    GstElement *egl = make_sink("nveglglessink");
    GstElement *nv3d = make_sink("nv3dsink");
    GstElementClass *klass;
    GstPadTemplate *tmpl;
    GstPad *pe;
    GstPad *p3;
    GstCaps *ce;
    GstCaps *c3;
    GstCaps *nv12;

    if (!egl || !nv3d) {
        if (egl)
            gst_object_unref(egl);
        if (nv3d)
            gst_object_unref(nv3d);
        return;
    }

    klass = GST_ELEMENT_GET_CLASS(nv3d);
    tmpl = gst_element_class_get_pad_template(klass, "sink");
    CHECK(tmpl != NULL, "pad template sink");
    if (tmpl) {
        CHECK(GST_PAD_TEMPLATE_DIRECTION(tmpl) == GST_PAD_SINK, "sink is SINK");
        CHECK(GST_PAD_TEMPLATE_PRESENCE(tmpl) == GST_PAD_ALWAYS, "sink ALWAYS");
    }
    CHECK(gst_element_class_get_pad_template(klass, "src") == NULL, "no src pad (sink factory)");

    pe = gst_element_get_static_pad(egl, "sink");
    p3 = gst_element_get_static_pad(nv3d, "sink");
    CHECK(pe != NULL && p3 != NULL, "static sink pads");
    if (!pe || !p3) {
        if (pe)
            gst_object_unref(pe);
        if (p3)
            gst_object_unref(p3);
        gst_object_unref(egl);
        gst_object_unref(nv3d);
        return;
    }

    ce = gst_pad_get_pad_template_caps(pe);
    c3 = gst_pad_get_pad_template_caps(p3);
    CHECK(ce != NULL && c3 != NULL, "sink template caps");
    if (ce && c3)
        CHECK(gst_caps_is_equal(ce, c3), "nv3dsink sink caps == nveglglessink");

    nv12 = gst_caps_from_string("video/x-raw,format=NV12,width=320,height=240,framerate=30/1");
    CHECK(nv12 != NULL, "video/x-raw NV12 caps");
    if (c3 && nv12)
        CHECK(gst_caps_can_intersect(c3, nv12), "nv3dsink accepts video/x-raw NV12");
    if (nv12)
        gst_caps_unref(nv12);
    if (ce)
        gst_caps_unref(ce);
    if (c3)
        gst_caps_unref(c3);
    gst_object_unref(pe);
    gst_object_unref(p3);
    gst_object_unref(egl);
    gst_object_unref(nv3d);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_eglglessink_register(NULL), "register nveglglessink/nv3dsink");
    test_factory_same_gtype_rank_klass();
    test_sink_caps();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nv3dsink: all checks passed\n");
    return 0;
}
