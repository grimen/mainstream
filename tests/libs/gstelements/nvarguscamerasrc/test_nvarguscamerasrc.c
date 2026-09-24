/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvarguscamerasrc (issue #198).
 *
 * Derived BEFORE implementation from:
 *   - packet #198: factory nvarguscamerasrc, rank PRIMARY, GstBin/GstElement
 *     wrap of v4l2src; accept DS names (sensor-id, bufapi-version, silent, …);
 *     map sensor-id / device → v4l2src device=/dev/videoN; other ISP keys no-op;
 *     caps NV12/I420/UYVY as v4l2src allows; factory+properties without a camera.
 *   - public gst-inspect dump of nvarguscamerasrc (NVIDIA forum, 2019-08-21):
 *     rank primary (256), klass Video/Capture, pad src ALWAYS, NV12, and the
 *     GObject table (silent, timeout, wbmode, saturation, sensor-id, ranges,
 *     tnr/ee/ae, aelock, awblock, maxperf, GstBaseSrc num-buffers/do-timestamp/
 *     blocksize) with published defaults.
 *   - later public DS/Jetson usage: sensor-mode, bufapi-version.
 *   - #365: public Jetson usage `nvarguscamerasrc sensor-id=<n>
 *     sensor-mode=<m> aeregion="x1 y1 x2 y2 1.0"` (AE ROI + weight, string).
 *
 * CPU CI / this box may have no /dev/video* — do not PLAYING here.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvarguscamerasrc.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* DS + published gst-inspect names the YAML parser will try to set. */
static const char *k_ds_props[] = {
    "sensor-id",      "sensor-mode",
    "bufapi-version", "silent",
    "timeout",        "wbmode",
    "saturation",     "exposuretimerange",
    "gainrange",      "ispdigitalgainrange",
    "tnr-strength",   "tnr-mode",
    "ee-mode",        "ee-strength",
    "aeantibanding",  "exposurecompensation",
    "aelock",         "awblock",
    "maxperf",        "num-buffers",
    "do-timestamp",   "blocksize",
    "device",         "aeregion",
};

static GstElement *make_src(void)
{
    GstElement *e = gst_element_factory_make("nvarguscamerasrc", NULL);
    CHECK(e != NULL, "nvarguscamerasrc factory");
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

static GstElement *child_by_factory(GstElement *bin, const char *name)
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

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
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
    CHECK(GST_IS_BIN(e), "nvarguscamerasrc is a GstBin");
    CHECK(GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SOURCE), "GST_ELEMENT_FLAG_SOURCE");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "nvarguscamerasrc") == 0, "factory name nvarguscamerasrc");
        rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
        CHECK(rank == GST_RANK_PRIMARY, "rank PRIMARY");
    }
    klass = GST_ELEMENT_GET_CLASS(e);
    klass_str = gst_element_class_get_metadata(klass, GST_ELEMENT_METADATA_KLASS);
    CHECK(klass_str && strstr(klass_str, "Video/Capture") != NULL, "klass Video/Capture");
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
    gint sensor_id = -1, sensor_mode = 0, num_buffers = 0, wbmode = -1, tnr_mode = -1;
    gint ee_mode = -1, aeab = -1;
    guint timeout = 99, blocksize = 0;
    gboolean silent = FALSE, bufapi = TRUE, do_ts = FALSE, aelock = TRUE, awblock = TRUE;
    gboolean maxperf = TRUE;
    gfloat sat = -1, tnr_s = 0, ee_s = 0, expc = 99;
    gchar *exp = (gchar *)"x", *gain = (gchar *)"x", *isp = (gchar *)"x", *dev = NULL;

    if (!e)
        return;
    g_object_get(e, "sensor-id", &sensor_id, "sensor-mode", &sensor_mode, "bufapi-version", &bufapi,
                 "silent", &silent, "timeout", &timeout, "wbmode", &wbmode, "saturation", &sat,
                 "exposuretimerange", &exp, "gainrange", &gain, "ispdigitalgainrange", &isp,
                 "tnr-strength", &tnr_s, "tnr-mode", &tnr_mode, "ee-mode", &ee_mode, "ee-strength",
                 &ee_s, "aeantibanding", &aeab, "exposurecompensation", &expc, "aelock", &aelock,
                 "awblock", &awblock, "maxperf", &maxperf, "num-buffers", &num_buffers,
                 "do-timestamp", &do_ts, "blocksize", &blocksize, "device", &dev, NULL);

    CHECK(sensor_id == 0, "sensor-id default 0");
    CHECK(sensor_mode == -1, "sensor-mode default -1");
    CHECK(bufapi == FALSE, "bufapi-version default FALSE");
    CHECK(silent == TRUE, "silent default TRUE");
    CHECK(timeout == 0, "timeout default 0");
    CHECK(wbmode == 1, "wbmode default 1 (auto)");
    CHECK(sat == 1.0f, "saturation default 1");
    CHECK(exp == NULL, "exposuretimerange default NULL");
    CHECK(gain == NULL, "gainrange default NULL");
    CHECK(isp == NULL, "ispdigitalgainrange default NULL");
    CHECK(tnr_s == -1.0f, "tnr-strength default -1");
    CHECK(tnr_mode == 1, "tnr-mode default 1 (fast)");
    CHECK(ee_mode == 1, "ee-mode default 1 (fast)");
    CHECK(ee_s == -1.0f, "ee-strength default -1");
    CHECK(aeab == 1, "aeantibanding default 1 (auto)");
    CHECK(expc == 0.0f, "exposurecompensation default 0");
    CHECK(aelock == FALSE, "aelock default FALSE");
    CHECK(awblock == FALSE, "awblock default FALSE");
    CHECK(maxperf == FALSE, "maxperf default FALSE");
    CHECK(num_buffers == -1, "num-buffers default -1");
    CHECK(do_ts == TRUE, "do-timestamp default TRUE");
    CHECK(blocksize == 4096, "blocksize default 4096");
    CHECK(dev && strcmp(dev, "/dev/video0") == 0, "device default /dev/video0 (sensor-id 0)");

    g_free(exp);
    g_free(gain);
    g_free(isp);
    g_free(dev);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_src();
    gint sensor_id = 0, sensor_mode = 0, num_buffers = 0, wbmode = 0;
    guint timeout = 0, blocksize = 0;
    gboolean silent = TRUE, bufapi = FALSE, do_ts = TRUE, aelock = FALSE, maxperf = FALSE;
    gfloat sat = 0, expc = 0;
    gchar *exp = NULL, *dev = NULL;

    if (!e)
        return;
    g_object_set(e, "sensor-id", 3, "sensor-mode", 1, "bufapi-version", TRUE, "silent", FALSE,
                 "timeout", 10, "wbmode", 5, "saturation", 1.5, "exposuretimerange",
                 "34000 358733000", "aelock", TRUE, "maxperf", TRUE, "num-buffers", 12,
                 "do-timestamp", FALSE, "blocksize", 8192, "exposurecompensation", -0.5, NULL);

    g_object_get(e, "sensor-id", &sensor_id, "sensor-mode", &sensor_mode, "bufapi-version", &bufapi,
                 "silent", &silent, "timeout", &timeout, "wbmode", &wbmode, "saturation", &sat,
                 "exposuretimerange", &exp, "aelock", &aelock, "maxperf", &maxperf, "num-buffers",
                 &num_buffers, "do-timestamp", &do_ts, "blocksize", &blocksize,
                 "exposurecompensation", &expc, "device", &dev, NULL);

    CHECK(sensor_id == 3, "sensor-id roundtrip 3");
    CHECK(sensor_mode == 1, "sensor-mode roundtrip");
    CHECK(bufapi == TRUE, "bufapi-version roundtrip");
    CHECK(silent == FALSE, "silent roundtrip");
    CHECK(timeout == 10, "timeout roundtrip");
    CHECK(wbmode == 5, "wbmode roundtrip");
    CHECK(sat == 1.5f, "saturation roundtrip");
    CHECK(exp && strcmp(exp, "34000 358733000") == 0, "exposuretimerange roundtrip");
    CHECK(aelock == TRUE, "aelock roundtrip");
    CHECK(maxperf == TRUE, "maxperf roundtrip");
    CHECK(num_buffers == 12, "num-buffers roundtrip");
    CHECK(do_ts == FALSE, "do-timestamp roundtrip");
    CHECK(blocksize == 8192, "blocksize roundtrip");
    CHECK(expc == -0.5f, "exposurecompensation roundtrip");
    CHECK(dev && strcmp(dev, "/dev/video3") == 0, "sensor-id 3 maps to /dev/video3");

    g_free(exp);
    g_free(dev);
    gst_object_unref(e);
}

static void test_device_maps_sensor_id(void)
{
    GstElement *e = make_src();
    gint sensor_id = -1;
    gchar *dev = NULL;

    if (!e)
        return;
    g_object_set(e, "device", "/dev/video7", NULL);
    g_object_get(e, "device", &dev, "sensor-id", &sensor_id, NULL);
    CHECK(dev && strcmp(dev, "/dev/video7") == 0, "device roundtrip /dev/video7");
    CHECK(sensor_id == 7, "device /dev/video7 maps sensor-id 7");
    g_free(dev);

    g_object_set(e, "device", "/dev/v4l/by-id/cam0", NULL);
    sensor_id = -1;
    dev = NULL;
    g_object_get(e, "device", &dev, "sensor-id", &sensor_id, NULL);
    CHECK(dev && strcmp(dev, "/dev/v4l/by-id/cam0") == 0, "non-numeric device stored");
    CHECK(sensor_id == 7, "non-numeric device keeps last sensor-id");
    g_free(dev);
    gst_object_unref(e);
}

static void test_inner_v4l2src_device(void)
{
    GstElement *e = make_src();
    GstElement *inner;
    gchar *dev = NULL;

    if (!e)
        return;
    if (!have_factory("v4l2src")) {
        printf("note: no v4l2src factory; inner device map not checked\n");
        gst_object_unref(e);
        return;
    }
    g_object_set(e, "sensor-id", 4, NULL);
    inner = child_by_factory(e, "v4l2src");
    CHECK(inner != NULL, "inner v4l2src child");
    if (inner) {
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(inner), "device")) {
            g_object_get(inner, "device", &dev, NULL);
            CHECK(dev && strcmp(dev, "/dev/video4") == 0, "inner v4l2src device=/dev/video4");
            g_free(dev);
        }
        gst_object_unref(inner);
    }
    gst_object_unref(e);
}

static void test_aeregion(void)
{
    GstElement *e = make_src();
    GParamSpec *ps;
    gchar *roi = (gchar *)"x";

    if (!e)
        return;
    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "aeregion");
    CHECK(ps != NULL, "aeregion property");
    if (!ps) {
        gst_object_unref(e);
        return;
    }
    CHECK(G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_STRING, "aeregion is a string");
    CHECK((ps->flags & G_PARAM_READWRITE) == G_PARAM_READWRITE, "aeregion readable+writable");
    g_object_get(e, "aeregion", &roi, NULL);
    CHECK(roi == NULL, "aeregion default NULL");
    g_free(roi);
    g_object_set(e, "aeregion", "0 0 256 256 1.0", NULL);
    roi = NULL;
    g_object_get(e, "aeregion", &roi, NULL);
    CHECK(roi && strcmp(roi, "0 0 256 256 1.0") == 0, "aeregion roundtrip");
    g_free(roi);
    gst_object_unref(e);
}

static void test_pad_templates(void)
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
        CHECK(caps_has(caps, "NV12"), "src caps NV12");
        CHECK(caps_has(caps, "I420"), "src caps I420");
        CHECK(caps_has(caps, "UYVY"), "src caps UYVY");
        if (caps)
            gst_caps_unref(caps);
    }
    pad = gst_element_get_static_pad(e, "src");
    CHECK(pad != NULL, "static src pad");
    if (pad)
        gst_object_unref(pad);
    gst_object_unref(e);
}

static void test_noop_isp_without_camera(void)
{
    GstElement *e = make_src();

    if (!e)
        return;
    /* Setting Argus-only ISP keys must not crash without a camera or libargus. */
    g_object_set(e, "wbmode", 0, "tnr-mode", 0, "ee-mode", 0, "aeantibanding", 0, "tnr-strength",
                 0.5, "ee-strength", 0.25, "gainrange", "1 16", "ispdigitalgainrange", "1 8",
                 "awblock", TRUE, NULL);
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_argus_camera_src_register(NULL), "register nvarguscamerasrc");
    test_factory_gtype_rank();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_device_maps_sensor_id();
    test_inner_v4l2src_device();
    test_aeregion();
    test_pad_templates();
    test_noop_isp_without_camera();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvarguscamerasrc contract ok\n");
    return 0;
}
