/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvimage (gstnvimage.c,
 * gstnvjpeg.c, gstnvstill.c, plugin.c):
 * plugin module registration, factory-pick fallbacks (VA/jpeg/av/png/NULL),
 * drop_child unparented & state-change warning, ghost_link error paths,
 * nvjpegdec/nvjpegenc/nvimagedec/nvimageenc all properties (including while
 * built + invalid property IDs), build/re-build/teardown/state-change failures,
 * GstNvJpegNvmm ANY caps transform, nvimagedec empty-caps & raw buffer-sniffer
 * (PNG & JPEG + build fail), and nvimageenc peer-caps PNG inference.
 */
#include "gstnvimage.h"
#include "gstnvimage_priv.h"

#include <dlfcn.h>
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

static const char *g_hide_factories[6] = {NULL};
static const char *g_fake_factory = NULL;
static const char *g_fail_make_name = NULL;
static int g_fail_ghost_link = 0;
static int g_fail_set_state_at = 0;
static int g_fail_get_state_at = 0;
static int g_null_parse_caps = 0;

static gboolean name_in_hidden(const char *name)
{
    for (int i = 0; i < 6; i++) {
        if (g_hide_factories[i] && strcmp(g_hide_factories[i], name) == 0)
            return TRUE;
    }
    return FALSE;
}

static void clear_hidden(void)
{
    memset(g_hide_factories, 0, sizeof g_hide_factories);
    g_fake_factory = NULL;
}

GstElementFactory *__real_gst_element_factory_find(const gchar *name);
GstElementFactory *__wrap_gst_element_factory_find(const gchar *name)
{
    if (name && g_fake_factory && strcmp(name, g_fake_factory) == 0)
        return __real_gst_element_factory_find("identity");
    if (name && name_in_hidden(name))
        return NULL;
    return __real_gst_element_factory_find(name);
}

GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    if (g_fail_make_name && factoryname && strcmp(factoryname, g_fail_make_name) == 0) {
        g_fail_make_name = NULL;
        return NULL;
    }
    return __real_gst_element_factory_make(factoryname, name);
}

gboolean __real_gst_nv_image_ghost_link(GstBin *bin, GstPad *gsink, GstPad *gsrc,
                                        GstElement **elems, guint n);
gboolean __wrap_gst_nv_image_ghost_link(GstBin *bin, GstPad *gsink, GstPad *gsrc,
                                        GstElement **elems, guint n)
{
    if (g_fail_ghost_link) {
        g_fail_ghost_link = 0;
        return FALSE;
    }
    return __real_gst_nv_image_ghost_link(bin, gsink, gsrc, elems, n);
}

GstStateChangeReturn __real_gst_element_set_state(GstElement *element, GstState state);
GstStateChangeReturn __wrap_gst_element_set_state(GstElement *element, GstState state)
{
    if (g_fail_set_state_at > 0 && --g_fail_set_state_at == 0)
        return GST_STATE_CHANGE_FAILURE;
    return __real_gst_element_set_state(element, state);
}

GstStateChangeReturn __real_gst_element_get_state(GstElement *element, GstState *state,
                                                  GstState *pending, GstClockTime timeout);
GstStateChangeReturn __wrap_gst_element_get_state(GstElement *element, GstState *state,
                                                  GstState *pending, GstClockTime timeout)
{
    if (g_fail_get_state_at > 0 && --g_fail_get_state_at == 0)
        return GST_STATE_CHANGE_FAILURE;
    return __real_gst_element_get_state(element, state, pending, timeout);
}

void __real_gst_event_parse_caps(GstEvent *event, GstCaps **caps);
void __wrap_gst_event_parse_caps(GstEvent *event, GstCaps **caps)
{
    if (g_null_parse_caps) {
        g_null_parse_caps = 0;
        if (caps)
            *caps = NULL;
        return;
    }
    __real_gst_event_parse_caps(event, caps);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0) {
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!dl)
            exit(2);
        const void *(*get_desc)(void) =
            (const void *(*)(void))dlsym(dl, "gst_plugin_nvimage_get_desc");
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvimage_register");
        int rc = (get_desc && get_desc() && reg) ? 0 : 3;
        if (rc == 0)
            reg();
        dlclose(dl);
        exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "plugin .so register child ok");
}

static void poke_invalid_prop(GstElement *el)
{
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_uint("bogus", "bogus", "bogus", 0, 10, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_UINT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);
}

static void test_helpers(void)
{
    CHECK(!gst_nv_image_have_factory(NULL), "have_factory(NULL)");
    CHECK(!gst_nv_image_have_prop(NULL, "x"), "have_prop(NULL)");
    CHECK(gst_nv_image_is_jpeg_media("image/jpeg") && gst_nv_image_is_jpeg_media("video/x-mjpeg") &&
              !gst_nv_image_is_jpeg_media("image/png"),
          "is_jpeg_media");

    /* Factory pick fallbacks (37-39, 45, 48-50, 57, 64). */
    g_fake_factory = "vajpegenc";
    CHECK(g_strcmp0(gst_nv_image_pick_jpeg_encoder(TRUE), "vajpegenc") == 0, "pick vajpegenc (45)");
    clear_hidden();

    g_hide_factories[0] = "vajpegdec";
    g_hide_factories[1] = "jpegdec";
    g_fake_factory = "avdec_mjpeg";
    CHECK(g_strcmp0(gst_nv_image_pick_jpeg_decoder(TRUE), "avdec_mjpeg") == 0,
          "pick avdec_mjpeg (37-38)");
    g_fake_factory = NULL;
    g_hide_factories[2] = "avdec_mjpeg";
    CHECK(gst_nv_image_pick_jpeg_decoder(TRUE) == NULL, "pick jpeg decoder NULL (39)");
    clear_hidden();

    g_hide_factories[0] = "vajpegenc";
    g_hide_factories[1] = "jpegenc";
    g_fake_factory = "avenc_mjpeg";
    CHECK(g_strcmp0(gst_nv_image_pick_jpeg_encoder(TRUE), "avenc_mjpeg") == 0,
          "pick avenc_mjpeg (48-49)");
    g_fake_factory = NULL;
    g_hide_factories[2] = "avenc_mjpeg";
    CHECK(gst_nv_image_pick_jpeg_encoder(TRUE) == NULL, "pick jpeg encoder NULL (50)");
    clear_hidden();

    g_hide_factories[0] = "pngdec";
    g_hide_factories[1] = "pngenc";
    CHECK(gst_nv_image_pick_png_decoder() == NULL, "pick png dec NULL (57)");
    CHECK(gst_nv_image_pick_png_encoder() == NULL, "pick png enc NULL (64)");
    clear_hidden();

    /* drop_child: unparented child (99-100) + set_state failure warning (94). */
    GstElement *bin = gst_bin_new("testbin");
    GstElement *orphan = __real_gst_element_factory_make("identity", "orphan");
    g_fail_set_state_at = 1;
    gst_nv_image_drop_child(GST_BIN(bin), &orphan);
    CHECK(orphan == NULL, "drop_child unparented & state-fail warning (94, 99-100)");

    /* ghost_link error paths (113, 116, 118, 122, 133). */
    GstPad *gsink = gst_ghost_pad_new_no_target("sink", GST_PAD_SINK);
    GstPad *gsrc = gst_ghost_pad_new_no_target("src", GST_PAD_SRC);
    gst_element_add_pad(bin, gsink);
    gst_element_add_pad(bin, gsrc);

    CHECK(!gst_nv_image_ghost_link(NULL, NULL, NULL, NULL, 0), "ghost_link NULL (113)");
    GstElement *arr[2] = {NULL, NULL};
    CHECK(!gst_nv_image_ghost_link(GST_BIN(bin), gsink, gsrc, arr, 1),
          "ghost_link NULL elem (116)");

    GstElement *dup = __real_gst_element_factory_make("identity", "dup");
    gst_bin_add(GST_BIN(bin), dup);
    arr[0] = dup; /* already in bin -> gst_bin_add returns FALSE (118) */
    CHECK(!gst_nv_image_ghost_link(GST_BIN(bin), gsink, gsrc, arr, 1),
          "ghost_link gst_bin_add fail (118)");
    gst_bin_remove(GST_BIN(bin), dup);

    GstElement *cf1 = __real_gst_element_factory_make("capsfilter", "cf1");
    GstElement *cf2 = __real_gst_element_factory_make("capsfilter", "cf2");
    GstCaps *c_vid = gst_caps_from_string("video/x-raw");
    GstCaps *c_aud = gst_caps_from_string("audio/x-raw");
    g_object_set(cf1, "caps", c_vid, NULL);
    g_object_set(cf2, "caps", c_aud, NULL);
    gst_caps_unref(c_vid);
    gst_caps_unref(c_aud);
    arr[0] = cf1;
    arr[1] = cf2;
    CHECK(!gst_nv_image_ghost_link(GST_BIN(bin), gsink, gsrc, arr, 2),
          "ghost_link incompatible link fail (122)");
    gst_bin_remove(GST_BIN(bin), cf1);
    gst_bin_remove(GST_BIN(bin), cf2);

    GstElement *fsrc = __real_gst_element_factory_make("fakesrc", "nosink");
    arr[0] = fsrc; /* fakesrc has no "sink" pad -> ok == FALSE (133) */
    CHECK(!gst_nv_image_ghost_link(GST_BIN(bin), gsink, gsrc, arr, 1),
          "ghost_link missing sink pad (133)");
    gst_object_unref(bin);
}

static void test_nvjpeg_faults(void)
{
    /* nvjpegdec: all properties, yuy2output (107), build errors (242, 251, 282, 295, 297),
     * double READY_TO_PAUSED (239), set idct-method while built (321), GstNvJpegNvmm ANY caps
     * transform (176), and invalid property IDs (344-345, 384-385). */
    GstElement *dec = __real_gst_element_factory_make("nvjpegdec", "jd");
    CHECK(dec != NULL, "create nvjpegdec");
    g_object_set(dec, "Enableperf", TRUE, "gpu-id", 0u, "idct-method", 2, "mjpegdecode", FALSE,
                 "needs-buffer-pool", FALSE, "nv12output", FALSE, "out-mem-type", 2, "rgbaoutput",
                 FALSE, "yuy2output", TRUE, "hw-decode", FALSE, NULL);
    poke_invalid_prop(dec);

    /* 1) No backend -> build fails (242, 295, 297). */
    g_hide_factories[0] = "vajpegdec";
    g_hide_factories[1] = "jpegdec";
    g_hide_factories[2] = "avdec_mjpeg";
    CHECK(__real_gst_element_set_state(dec, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvjpegdec no backend (242, 295, 297)");
    clear_hidden();

    /* 2) codec factory_make fail (251). */
    g_fail_make_name = "jpegdec";
    CHECK(__real_gst_element_set_state(dec, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvjpegdec codec make fail (251)");
    __real_gst_element_set_state(dec, GST_STATE_NULL);

    /* 3) ghost_link fail (282). */
    g_fail_ghost_link = 1;
    CHECK(__real_gst_element_set_state(dec, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvjpegdec ghost_link fail (282)");
    __real_gst_element_set_state(dec, GST_STATE_NULL);

    /* 4) Happy build with yuy2output (107) + out-mem-type=2 (creates GstNvJpegNvmm). */
    CHECK(__real_gst_element_set_state(dec, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
          "nvjpegdec build ok");
    /* Direct READY_TO_PAUSED again hits `if (self->built) return TRUE;` (239)! */
    GstElementClass *ec = GST_ELEMENT_GET_CLASS(dec);
    (void)ec->change_state(dec, GST_STATE_CHANGE_READY_TO_PAUSED);
    /* Set idct-method while built (321). */
    g_object_set(dec, "idct-method", 0, NULL);
    /* Find GstNvJpegNvmm child and call transform_caps with ANY caps (176)! */
    GstIterator *it = gst_bin_iterate_elements(GST_BIN(dec));
    GValue item = G_VALUE_INIT;
    while (gst_iterator_next(it, &item) == GST_ITERATOR_OK) {
        GstElement *ch = GST_ELEMENT(g_value_get_object(&item));
        if (g_strcmp0(G_OBJECT_TYPE_NAME(ch), "GstNvJpegNvmm") == 0) {
            GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(ch);
            GstCaps *any = gst_caps_new_any();
            GstCaps *tc = btc->transform_caps(GST_BASE_TRANSFORM(ch), GST_PAD_SINK, any, NULL);
            CHECK(tc != NULL && gst_caps_is_any(tc), "GstNvJpegNvmm ANY caps (176)");
            if (tc)
                gst_caps_unref(tc);
            gst_caps_unref(any);
        }
        g_value_reset(&item);
    }
    g_value_unset(&item);
    gst_iterator_free(it);
    __real_gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* nvjpegenc: all properties (set + get + invalid), build errors (532, 535, 541, 549, 553,
     * 566, 568), double READY_TO_PAUSED (529), and set quality/Idct-method while built (586, 594).
     */
    GstElement *enc = __real_gst_element_factory_make("nvjpegenc", "je");
    CHECK(enc != NULL, "create nvjpegenc");
    g_object_set(enc, "quality", 80u, "Enableperf", TRUE, "Idct-method", 2, "OutputGray", TRUE,
                 "gpu-id", 0u, "hw-encode", FALSE, NULL);
    guint q = 0, gid = 0;
    gboolean ep = FALSE, og = FALSE, hwe = FALSE;
    gint idct = 0;
    g_object_get(enc, "quality", &q, "Enableperf", &ep, "Idct-method", &idct, "OutputGray", &og,
                 "gpu-id", &gid, "hw-encode", &hwe, NULL);
    CHECK(q == 80u && ep && idct == 2 && og && gid == 0u && !hwe, "nvjpegenc props");
    poke_invalid_prop(enc);

    g_hide_factories[0] = "vajpegenc";
    g_hide_factories[1] = "jpegenc";
    g_hide_factories[2] = "avenc_mjpeg";
    CHECK(__real_gst_element_set_state(enc, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvjpegenc no backend (532, 566, 568)");
    clear_hidden();

    const char *make_fails[3] = {"videoconvert", "capsfilter", "jpegenc"};
    for (int i = 0; i < 3; i++) {
        g_fail_make_name = make_fails[i];
        CHECK(__real_gst_element_set_state(enc, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
              "nvjpegenc make fail (535/541/549)");
        __real_gst_element_set_state(enc, GST_STATE_NULL);
    }

    g_fail_ghost_link = 1;
    CHECK(__real_gst_element_set_state(enc, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvjpegenc ghost_link fail (553)");
    __real_gst_element_set_state(enc, GST_STATE_NULL);

    CHECK(__real_gst_element_set_state(enc, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
          "nvjpegenc build ok");
    ec = GST_ELEMENT_GET_CLASS(enc);
    (void)ec->change_state(enc, GST_STATE_CHANGE_READY_TO_PAUSED); /* built==TRUE (529) */
    g_object_set(enc, "quality", 75u, "Idct-method", 0, NULL);     /* while built (586, 594) */
    __real_gst_element_set_state(enc, GST_STATE_NULL);
    gst_object_unref(enc);
}

static void test_nvstill_faults(void)
{
    /* nvimagedec: all props + invalid (272-282, 297-301), empty caps (198), build errors
     * (148, 156, 177, 222, 224), VA vpp branch (160-162 via fake vajpegdec), buffer sniffer
     * PNG & JPEG & build fail (205-209, 230-239), double same-kind build (134), and teardown
     * stop_child failures (90, 94, 98, 111, 136, 254). */
    GstElement *dec = __real_gst_element_factory_make("nvimagedec", "id");
    CHECK(dec != NULL, "create nvimagedec");
    g_object_set(dec, "gpu-id", 0u, "needs-pool", FALSE, "hw-decode", FALSE, NULL);
    guint gid = 1;
    gboolean np = TRUE, hwd = TRUE;
    g_object_get(dec, "gpu-id", &gid, "needs-pool", &np, "hw-decode", &hwd, NULL);
    CHECK(gid == 0u && !np && !hwd, "nvimagedec props");
    poke_invalid_prop(dec);

    GstPad *sink = gst_element_get_static_pad(dec, "sink");
    gst_element_set_state(dec, GST_STATE_PAUSED);

    /* 1) NULL parsed caps -> kind_from_caps returns JPEG (198), build fails when no decoder
     *    (148, 222, 224). */
    g_hide_factories[0] = "vajpegdec";
    g_hide_factories[1] = "jpegdec";
    g_hide_factories[2] = "avdec_mjpeg";
    g_null_parse_caps = 1;
    (void)gst_pad_send_event(sink, gst_event_new_caps(gst_caps_from_string("image/jpeg")));
    clear_hidden();

    /* 2) codec make fail (156) and ghost_link fail (177). */
    g_fail_make_name = "jpegdec";
    (void)gst_pad_send_event(sink, gst_event_new_caps(gst_caps_from_string("image/jpeg")));
    __real_gst_element_set_state(dec, GST_STATE_NULL);
    __real_gst_element_set_state(dec, GST_STATE_PAUSED);

    g_fail_ghost_link = 1;
    (void)gst_pad_send_event(sink, gst_event_new_caps(gst_caps_from_string("image/jpeg")));
    __real_gst_element_set_state(dec, GST_STATE_NULL);
    __real_gst_element_set_state(dec, GST_STATE_PAUSED);

    /* 3) Buffer sniffer before built (205-209, 230-239): PNG fail, PNG ok, JPEG ok! */
    static const guint8 png_sig[8] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
    static const guint8 jpg_sig[4] = {0xff, 0xd8, 0xff, 0xe0};

    g_hide_factories[0] = "pngdec";
    GstBuffer *bp = gst_buffer_new_allocate(NULL, sizeof png_sig, NULL);
    gst_buffer_fill(bp, 0, png_sig, sizeof png_sig);
    (void)gst_pad_chain(sink, bp); /* hits kind_from_bytes PNG + build fail (237-239)! */
    clear_hidden();

    /* Fresh nvimagedec for JPEG buffer sniffer -> builds JPEG! */
    bp = gst_buffer_new_allocate(NULL, sizeof jpg_sig, NULL);
    gst_buffer_fill(bp, 0, jpg_sig, sizeof jpg_sig);
    (void)gst_pad_chain(sink, bp); /* hits kind_from_bytes JPEG (209) + build ok! */

    /* Same-kind caps again hits `if (self->built && self->kind == kind) return TRUE;` (134). */
    (void)gst_pad_send_event(sink, gst_event_new_caps(gst_caps_from_string("image/jpeg")));

    /* Switch to PNG while stop_child fails on set_state (90, 111, 136) and get_state (94, 98). */
    g_fail_set_state_at = 1;
    (void)gst_pad_send_event(sink, gst_event_new_caps(gst_caps_from_string("image/png")));
    g_fail_get_state_at = 1;
    (void)gst_pad_send_event(sink, gst_event_new_caps(gst_caps_from_string("image/png")));

    /* READY_TO_NULL teardown with stop_child fail triggers warning (254). */
    __real_gst_element_set_state(dec, GST_STATE_READY);
    g_fail_set_state_at = 2; /* 1=outer set_state, 2=first child stop_child */
    __real_gst_element_set_state(dec, GST_STATE_NULL);
    g_fail_set_state_at = 0;

    /* Clean up dec, then test fresh nvimagedec with hw-decode=TRUE to hit VA vpp branch
     * (160-162)! */
    __real_gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(dec);

    GstElement *dec_va = __real_gst_element_factory_make("nvimagedec", "id-va");
    CHECK(dec_va != NULL, "create nvimagedec VA");
    g_object_set(dec_va, "hw-decode", TRUE, NULL);
    GstPad *sink_va = gst_element_get_static_pad(dec_va, "sink");
    __real_gst_element_set_state(dec_va, GST_STATE_PAUSED);
    if (!__real_gst_element_factory_find("vajpegdec"))
        g_fake_factory = "vajpegdec";
    (void)gst_pad_send_event(sink_va, gst_event_new_caps(gst_caps_from_string("image/jpeg")));
    clear_hidden();
    __real_gst_element_set_state(dec_va, GST_STATE_NULL);
    gst_object_unref(sink_va);
    gst_object_unref(dec_va);

    /* nvimageenc: all properties (512-531, 540-556), peer-caps PNG inference (415-417),
     * double build same kind (456) & switch kind (458), build errors (465, 473, 478, 496, 498). */
    GstElement *enc = __real_gst_element_factory_make("nvimageenc", "ie");
    CHECK(enc != NULL, "create nvimageenc");
    g_object_set(enc, "gpu-id", 0u, "quality", 85u, "encoded-size", 1024u * 1024u, "hw-encode",
                 FALSE, "codec", "jpeg", NULL);
    guint esz = 0, q = 0;
    gboolean hwe = TRUE;
    gchar *cname = NULL;
    g_object_get(enc, "gpu-id", &gid, "quality", &q, "encoded-size", &esz, "hw-encode", &hwe,
                 "codec", &cname, NULL);
    CHECK(gid == 0u && q == 85u && esz == 1024u * 1024u && !hwe && g_strcmp0(cname, "jpeg") == 0,
          "nvimageenc props");
    g_free(cname);
    poke_invalid_prop(enc);

    /* No backend (465, 496, 498), codec make fail (473), ghost_link fail (478). */
    g_hide_factories[0] = "vajpegenc";
    g_hide_factories[1] = "jpegenc";
    g_hide_factories[2] = "avenc_mjpeg";
    CHECK(__real_gst_element_set_state(enc, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvimageenc no backend (465, 496, 498)");
    clear_hidden();

    g_fail_make_name = "jpegenc";
    CHECK(__real_gst_element_set_state(enc, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvimageenc codec make fail (473)");
    __real_gst_element_set_state(enc, GST_STATE_NULL);

    g_fail_ghost_link = 1;
    CHECK(__real_gst_element_set_state(enc, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "nvimageenc ghost_link fail (478)");
    __real_gst_element_set_state(enc, GST_STATE_NULL);

    /* Peer caps PNG inference (415-417) + double build same kind (456) + switch kind (458) +
     * set quality while built (518)! */
    GstElement *pipe = gst_pipeline_new("p-enc");
    GstElement *cf = __real_gst_element_factory_make("capsfilter", "pngcf");
    GstElement *sink_el = __real_gst_element_factory_make("fakesink", "fs");
    GstCaps *c_png = gst_caps_from_string("image/png");
    g_object_set(cf, "caps", c_png, NULL);
    gst_caps_unref(c_png);
    gst_bin_add_many(GST_BIN(pipe), enc, cf, sink_el, NULL);
    CHECK(gst_element_link_many(enc, cf, sink_el, NULL), "link enc->pngcf->fakesink");
    CHECK(__real_gst_element_set_state(pipe, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
          "nvimageenc peer caps PNG inference (415-417)");
    GstElementClass *ec = GST_ELEMENT_GET_CLASS(enc);
    (void)ec->change_state(enc, GST_STATE_CHANGE_READY_TO_PAUSED); /* built && same kind (456) */
    g_object_set(enc, "quality", 70u, NULL);                       /* while built (518) */
    /* Unlink cf so peer query no longer forces PNG, then rebuild as JPEG -> hits 458! */
    gst_element_unlink(enc, cf);
    (void)ec->change_state(enc, GST_STATE_CHANGE_READY_TO_PAUSED); /* built && diff kind (458) */
    __real_gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nv_image_register(NULL), "register nvimage");

    test_helpers();
    test_nvjpeg_faults();
    test_nvstill_faults();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvimage faults ok\n");
    return 0;
}
