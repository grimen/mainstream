/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvarguscamerasrc:
 * ANY caps transform on inner NVMM tag, factory/make/bin_add/link failures,
 * libcamerasrc camera-index prop, no-videoconvert direct link, timeout clock
 * missing / schedule failure / invalid-time & stale-gen callbacks, device edge
 * values, noop repeat, invalid property IDs, and plugin module registration.
 */
#include "gstnvarguscamerasrc.h"

#include <dlfcn.h>
#include <gst/base/gstbasesrc.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* Minimal fake camera source exposing "camera-index" so apply_src_props covers line 313. */
typedef struct {
    GstBaseSrc parent;
    gint camera_index;
} FakeLibCamSrc;
typedef struct {
    GstBaseSrcClass parent_class;
} FakeLibCamSrcClass;

G_DEFINE_TYPE(FakeLibCamSrc, fake_libcam_src, GST_TYPE_BASE_SRC)

static GstStaticPadTemplate fake_cam_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void fake_libcam_set_prop(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    FakeLibCamSrc *self = (FakeLibCamSrc *)o;
    if (id == 1)
        self->camera_index = g_value_get_int(v);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}
static void fake_libcam_get_prop(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    FakeLibCamSrc *self = (FakeLibCamSrc *)o;
    if (id == 1)
        g_value_set_int(v, self->camera_index);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}
static GstFlowReturn fake_libcam_create(GstBaseSrc *bsrc, guint64 offset, guint size,
                                        GstBuffer **buf)
{
    (void)bsrc;
    (void)offset;
    *buf = gst_buffer_new_allocate(NULL, size > 0 ? size : 16, NULL);
    return GST_FLOW_OK;
}
static void fake_libcam_src_class_init(FakeLibCamSrcClass *k)
{
    GObjectClass *oc = G_OBJECT_CLASS(k);
    oc->set_property = fake_libcam_set_prop;
    oc->get_property = fake_libcam_get_prop;
    g_object_class_install_property(
        oc, 1, g_param_spec_int("camera-index", "ci", "ci", 0, 16, 0, G_PARAM_READWRITE));
    gst_element_class_add_static_pad_template(GST_ELEMENT_CLASS(k), &fake_cam_tmpl);
    GST_BASE_SRC_CLASS(k)->create = fake_libcam_create;
}
static void fake_libcam_src_init(FakeLibCamSrc *self)
{
    self->camera_index = 0;
    gst_base_src_set_live(GST_BASE_SRC(self), TRUE);
}

static int g_hide_v4l2 = 0;
static int g_fake_libcam = 0;
static int g_hide_vc = 0;
static int g_fail_make_libcam = 0;
static int g_fail_bin_add_at = 0; /* 1-based countdown */
static int g_fail_link_many = 0;
static int g_fail_link = 0;
static int g_null_clock = 0;
static int g_fail_wait_async = 0;
static int g_capture_wait_async = 0;
static GstClockCallback g_saved_cb = NULL;
static gpointer g_saved_ud = NULL;
static GstClockID g_saved_id = NULL;

GstElementFactory *__real_gst_element_factory_find(const gchar *name);
GstElementFactory *__wrap_gst_element_factory_find(const gchar *name)
{
    if (g_hide_v4l2 && name && strcmp(name, "v4l2src") == 0)
        return NULL;
    if (name && strcmp(name, "libcamerasrc") == 0)
        return g_fake_libcam ? __real_gst_element_factory_find("fakesrc") : NULL;
    if (g_hide_vc && name && strcmp(name, "videoconvert") == 0)
        return NULL;
    return __real_gst_element_factory_find(name);
}

GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    if (factoryname && strcmp(factoryname, "libcamerasrc") == 0) {
        if (g_fail_make_libcam)
            return NULL;
        return g_object_new(fake_libcam_src_get_type(), "name", name, NULL);
    }
    return __real_gst_element_factory_make(factoryname, name);
}

gboolean __real_gst_bin_add(GstBin *bin, GstElement *element);
gboolean __wrap_gst_bin_add(GstBin *bin, GstElement *element)
{
    if (g_fail_bin_add_at > 0 && --g_fail_bin_add_at == 0)
        return FALSE;
    return __real_gst_bin_add(bin, element);
}

gboolean __real_gst_element_link_many(GstElement *e1, GstElement *e2, ...);
gboolean __wrap_gst_element_link_many(GstElement *e1, GstElement *e2, GstElement *e3, void *end)
{
    if (g_fail_link_many) {
        g_fail_link_many = 0;
        return FALSE;
    }
    return __real_gst_element_link_many(e1, e2, e3, end);
}

gboolean __real_gst_element_link(GstElement *src, GstElement *dest);
gboolean __wrap_gst_element_link(GstElement *src, GstElement *dest)
{
    if (g_fail_link) {
        g_fail_link = 0;
        return FALSE;
    }
    return __real_gst_element_link(src, dest);
}

GstClock *__real_gst_element_get_clock(GstElement *element);
GstClock *__wrap_gst_element_get_clock(GstElement *element)
{
    if (g_null_clock) {
        g_null_clock = 0;
        return NULL;
    }
    return __real_gst_element_get_clock(element);
}

GstClockReturn __real_gst_clock_id_wait_async(GstClockID id, GstClockCallback func,
                                              gpointer user_data, GDestroyNotify destroy_data);
GstClockReturn __wrap_gst_clock_id_wait_async(GstClockID id, GstClockCallback func,
                                              gpointer user_data, GDestroyNotify destroy_data)
{
    if (g_fail_wait_async) {
        g_fail_wait_async = 0;
        if (destroy_data)
            destroy_data(user_data);
        return GST_CLOCK_ERROR;
    }
    if (g_capture_wait_async) {
        g_saved_id = id;
        g_saved_cb = func;
        g_saved_ud = user_data;
    }
    return __real_gst_clock_id_wait_async(id, func, user_data, destroy_data);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for plugin register");
    if (pid == 0) {
        int rc = 1;
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (dl) {
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvarguscamerasrc_register");
            if (reg) {
                reg();
                rc = 0;
            }
            dlclose(dl);
        }
        _exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "gst_plugin_nvarguscamerasrc_register succeeded in child");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nv_argus_camera_src_register(NULL), "register nvarguscamerasrc");

    /* Case 1: neither v4l2src nor libcamerasrc exists -> make_inner_src fails in init() leaving
     * self->src == NULL, so property setters hit apply_src_props(!s) (308), repeat sensor-mode
     * (297), device="/dev/video999" (503), device="" (524-525), invalid prop IDs (624-626,
     * 708-710), and NULL->READY hits 284, 350, 353, 472-474. */
    g_hide_v4l2 = 1;
    g_fake_libcam = 0;
    GstElement *el = gst_element_factory_make("nvarguscamerasrc", "argus-props");
    CHECK(el != NULL, "create nvarguscamerasrc");
    g_object_set(el, "sensor-mode", 1, NULL);
    g_object_set(el, "sensor-mode", 2, NULL);
    g_object_set(el, "device", "/dev/video999", NULL);
    g_object_set(el, "device", "", NULL);
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_int("bogus", "bogus", "bogus", 0, 1, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_INT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    CHECK(gst_element_set_state(el, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "no camera factory fails NULL->READY");
    gst_object_unref(el);

    /* Case 2: libcamerasrc factory exists, make returns NULL -> 351, 325, 356. */
    g_fake_libcam = 1;
    g_fail_make_libcam = 1;
    el = gst_element_factory_make("nvarguscamerasrc", "argus-nullmake");
    CHECK(gst_element_set_state(el, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "make(libcamerasrc)==NULL fails");
    g_fail_make_libcam = 0;
    gst_object_unref(el);

    /* Case 3: gst_bin_add fails on 1st child (src) during init() -> 327-328. */
    g_fail_bin_add_at = 1;
    el = gst_element_factory_make("nvarguscamerasrc", "argus-add1");
    g_fail_bin_add_at = 1;
    CHECK(gst_element_set_state(el, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "bin_add fail on src fails");
    g_fail_bin_add_at = 0;
    gst_object_unref(el);

    /* Case 4: gst_bin_add fails on tag (2nd child with videoconvert hidden) during init() -> 366.
     */
    g_hide_vc = 1;
    g_fail_bin_add_at = 2;
    el = gst_element_factory_make("nvarguscamerasrc", "argus-addtag");
    CHECK(gst_element_set_state(el, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "bin_add fail on tag fails");
    g_fail_bin_add_at = 0;
    g_hide_vc = 0;
    gst_object_unref(el);

    /* Case 5: videoconvert present, gst_element_link_many fails during init() -> 369. */
    g_fail_link_many = 1;
    el = gst_element_factory_make("nvarguscamerasrc", "argus-linkmany");
    CHECK(gst_element_set_state(el, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "link_many fail fails");
    g_fail_link_many = 0;
    gst_object_unref(el);

    /* Case 6: videoconvert hidden, gst_element_link fails during init() -> 371-372. */
    g_hide_vc = 1;
    g_fail_link = 1;
    el = gst_element_factory_make("nvarguscamerasrc", "argus-link1");
    CHECK(gst_element_set_state(el, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "direct link fail fails");
    g_fail_link = 0;
    gst_object_unref(el);

    /* Case 7: videoconvert hidden, direct link succeeds -> hits camera-index (313),
     * ANY caps transform on inner NVMM tag (180), and all timeout edge branches
     * (448-449 no clock, 460 schedule fail, 405 invalid clock time, 391 stale timeout_fire). */
    GstElement *pipe = gst_pipeline_new("argus-pipe");
    el = gst_element_factory_make("nvarguscamerasrc", "argus-ok");
    GstElement *sink = gst_element_factory_make("fakesink", "fs");
    g_object_set(el, "timeout", 5u, NULL);
    gst_bin_add_many(GST_BIN(pipe), el, sink, NULL);
    CHECK(gst_element_link(el, sink), "link nvarguscamerasrc -> fakesink");

    CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "pipe READY");
    GstElement *tag = gst_bin_get_by_name(GST_BIN(el), "nvargus_inner_nvmm");
    CHECK(tag != NULL, "found inner NVMM tag");
    if (tag) {
        GstCaps *any = gst_caps_new_any();
        GstCaps *res = GST_BASE_TRANSFORM_GET_CLASS(tag)->transform_caps(GST_BASE_TRANSFORM(tag),
                                                                         GST_PAD_SINK, any, NULL);
        CHECK(res && gst_caps_is_any(res), "NVMM tag transform_caps(ANY) -> ANY");
        if (res)
            gst_caps_unref(res);
        gst_caps_unref(any);
        gst_object_unref(tag);
    }

    /* 7a: PAUSED -> PLAYING with NULL clock -> hits 448-449. */
    g_null_clock = 1;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "PLAYING with null clock");
    CHECK(gst_element_set_state(pipe, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE, "-> PAUSED");

    /* 7b: PAUSED -> PLAYING with wait_async failing -> hits 460. */
    g_fail_wait_async = 1;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "PLAYING with wait_async fail");
    CHECK(gst_element_set_state(pipe, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE, "-> PAUSED");

    /* 7c: PAUSED -> PLAYING capturing timeout_cb, invoke with invalid time (405) and invoke
     * twice so the second async timeout_fire sees timeout_fired==TRUE -> hits 391! */
    g_capture_wait_async = 1;
    g_saved_cb = NULL;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "PLAYING capturing timeout_cb");
    g_capture_wait_async = 0;
    if (g_saved_cb) {
        GstClock *clk = gst_element_get_clock(pipe);
        CHECK(g_saved_cb(clk, GST_CLOCK_TIME_NONE, g_saved_id, g_saved_ud) == TRUE,
              "timeout_cb(NONE) returns TRUE");
        /* Fire twice with valid time so second timeout_fire hits if (!src) return (391). */
        g_saved_cb(clk, 1, g_saved_id, g_saved_ud);
        g_saved_cb(clk, 2, g_saved_id, g_saved_ud);
        if (clk)
            gst_object_unref(clk);
        g_usleep(50000);
    }

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    g_hide_vc = 0;
    g_hide_v4l2 = 0;
    g_fake_libcam = 0;

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvarguscamerasrc faults ok\n");
    return 0;
}
