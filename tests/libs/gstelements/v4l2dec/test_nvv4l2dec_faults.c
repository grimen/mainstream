/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & edge-case tests for nvv4l2decoder.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "gstnvv4l2dec.h"
#include "nvbuf_fdmap.h"

/* ---- Tiny custom decoder elements to exercise backend property mapping ---- */

typedef struct {
    GstElement parent;
    gboolean low_latency;
    gboolean low_latency_mode;
    gboolean discard_corrupted;
    gboolean output_corrupt;
    gint skip_frame;
    gchar *device_path;
} FakeDec;

typedef struct {
    GstElementClass parent_class;
} FakeDecClass;

static GstStaticPadTemplate fake_sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static GstStaticPadTemplate fake_src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

G_DEFINE_TYPE(FakeDec, fake_dec, GST_TYPE_ELEMENT);

static void fake_dec_set_prop(GObject *obj, guint id, const GValue *val, GParamSpec *pspec)
{
    FakeDec *self = (FakeDec *)obj;
    (void)pspec;
    if (id == 1)
        self->low_latency = g_value_get_boolean(val);
    else if (id == 2)
        self->discard_corrupted = g_value_get_boolean(val);
    else if (id == 3)
        self->output_corrupt = g_value_get_boolean(val);
    else if (id == 4)
        self->skip_frame = g_value_get_int(val);
    else if (id == 5) {
        g_free(self->device_path);
        self->device_path = g_value_dup_string(val);
    }
}

static void fake_dec_get_prop(GObject *obj, guint id, GValue *val, GParamSpec *pspec)
{
    FakeDec *self = (FakeDec *)obj;
    (void)pspec;
    if (id == 1)
        g_value_set_boolean(val, self->low_latency);
    else if (id == 2)
        g_value_set_boolean(val, self->discard_corrupted);
    else if (id == 3)
        g_value_set_boolean(val, self->output_corrupt);
    else if (id == 4)
        g_value_set_int(val, self->skip_frame);
    else if (id == 5)
        g_value_set_string(val, self->device_path ? self->device_path : "/dev/dri/renderD128");
}

static void fake_dec_finalize(GObject *obj)
{
    g_free(((FakeDec *)obj)->device_path);
    G_OBJECT_CLASS(fake_dec_parent_class)->finalize(obj);
}

static void fake_dec_class_init(FakeDecClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    GstElementClass *ec = GST_ELEMENT_CLASS(klass);
    oc->set_property = fake_dec_set_prop;
    oc->get_property = fake_dec_get_prop;
    oc->finalize = fake_dec_finalize;
    gst_element_class_add_static_pad_template(ec, &fake_sink_tmpl);
    gst_element_class_add_static_pad_template(ec, &fake_src_tmpl);
    g_object_class_install_property(
        oc, 1, g_param_spec_boolean("low-latency", "ll", "ll", FALSE, G_PARAM_READWRITE));
    g_object_class_install_property(
        oc, 2,
        g_param_spec_boolean("discard-corrupted-frames", "dc", "dc", FALSE, G_PARAM_READWRITE));
    g_object_class_install_property(
        oc, 3, g_param_spec_boolean("output-corrupt", "oc", "oc", TRUE, G_PARAM_READWRITE));
    g_object_class_install_property(
        oc, 4, g_param_spec_int("skip-frame", "sf", "sf", 0, 64, 0, G_PARAM_READWRITE));
    g_object_class_install_property(
        oc, 5, g_param_spec_string("device-path", "dp", "dp", NULL, G_PARAM_READWRITE));
}

static void fake_dec_init(FakeDec *self)
{
    gst_element_add_pad(GST_ELEMENT(self),
                        gst_pad_new_from_static_template(&fake_sink_tmpl, "sink"));
    gst_element_add_pad(GST_ELEMENT(self), gst_pad_new_from_static_template(&fake_src_tmpl, "src"));
}

typedef struct {
    GstElement parent;
    gboolean low_latency_mode;
} FakeDecLLMode;
typedef struct {
    GstElementClass parent_class;
} FakeDecLLModeClass;

G_DEFINE_TYPE(FakeDecLLMode, fake_dec_ll_mode, GST_TYPE_ELEMENT);

static void fake_dec_llm_set_prop(GObject *obj, guint id, const GValue *val, GParamSpec *pspec)
{
    FakeDecLLMode *self = (FakeDecLLMode *)obj;
    (void)pspec;
    if (id == 1)
        self->low_latency_mode = g_value_get_boolean(val);
}

static void fake_dec_llm_get_prop(GObject *obj, guint id, GValue *val, GParamSpec *pspec)
{
    FakeDecLLMode *self = (FakeDecLLMode *)obj;
    (void)pspec;
    if (id == 1)
        g_value_set_boolean(val, self->low_latency_mode);
}

static void fake_dec_ll_mode_class_init(FakeDecLLModeClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    GstElementClass *ec = GST_ELEMENT_CLASS(klass);
    oc->set_property = fake_dec_llm_set_prop;
    oc->get_property = fake_dec_llm_get_prop;
    gst_element_class_add_static_pad_template(ec, &fake_sink_tmpl);
    gst_element_class_add_static_pad_template(ec, &fake_src_tmpl);
    g_object_class_install_property(
        oc, 1, g_param_spec_boolean("low-latency-mode", "llm", "llm", FALSE, G_PARAM_READWRITE));
}

static void fake_dec_ll_mode_init(FakeDecLLMode *self)
{
    gst_element_add_pad(GST_ELEMENT(self),
                        gst_pad_new_from_static_template(&fake_sink_tmpl, "sink"));
    gst_element_add_pad(GST_ELEMENT(self), gst_pad_new_from_static_template(&fake_src_tmpl, "src"));
}

/* ---- Linker --wrap fault-injection hooks ---- */

static const char *g_hide_factory[8] = {NULL};
static const char *g_alias_factory_from = NULL;
static const char *g_alias_factory_to = NULL;
static const char *g_fail_make_factory = NULL;
static const char *g_fake_make_factory = NULL;
static int g_fake_make_kind = 0; /* 1=FakeDec, 2=FakeDecLLMode */
static int g_fail_can_sink_count = 0;
static int g_force_can_sink_pass = 0;
static int g_fail_bin_add_at = 0;
static int g_fail_link_at = 0;
static int g_fail_ghost_target_at = 0;
static int g_fail_sync_state_at = 0;
static int g_fail_video_info_set_format = 0;
static int g_zero_video_info_from_caps = 0;
static int g_null_event_parse_caps = 0;
static GType g_fail_g_object_new_type = 0;

static int g_fdmap_import_rc = -1;
static int g_fdmap_destroy_calls = 0;
static NvBufSurface g_fake_surf;

typedef struct {
    GstPad *pad;
    GstPadProbeType mask;
    GstPadProbeCallback cb;
    gpointer user;
} CapturedProbe;

static CapturedProbe g_probes[16];
static int g_probe_count = 0;

static void reset_hooks(void)
{
    memset(g_hide_factory, 0, sizeof(g_hide_factory));
    g_alias_factory_from = NULL;
    g_alias_factory_to = NULL;
    g_fail_make_factory = NULL;
    g_fake_make_factory = NULL;
    g_fake_make_kind = 0;
    g_fail_can_sink_count = 0;
    g_force_can_sink_pass = 0;
    g_fail_bin_add_at = 0;
    g_fail_link_at = 0;
    g_fail_ghost_target_at = 0;
    g_fail_sync_state_at = 0;
    g_fail_video_info_set_format = 0;
    g_zero_video_info_from_caps = 0;
    g_null_event_parse_caps = 0;
    g_fail_g_object_new_type = 0;
    g_fdmap_import_rc = -1;
    g_fdmap_destroy_calls = 0;
    g_probe_count = 0;
}

extern GstElementFactory *__real_gst_element_factory_find(const gchar *name);
GstElementFactory *__wrap_gst_element_factory_find(const gchar *name)
{
    for (int i = 0; i < 8; i++) {
        if (g_hide_factory[i] && name && strcmp(name, g_hide_factory[i]) == 0)
            return NULL;
    }
    if (g_alias_factory_from && name && strcmp(name, g_alias_factory_from) == 0)
        return __real_gst_element_factory_find("h264parse");
    return __real_gst_element_factory_find(name);
}

extern GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    if (g_fail_make_factory && factoryname && strcmp(factoryname, g_fail_make_factory) == 0)
        return NULL;
    if (g_fake_make_factory && factoryname && strcmp(factoryname, g_fake_make_factory) == 0) {
        if (g_fake_make_kind == 1)
            return GST_ELEMENT(g_object_new(fake_dec_get_type(), NULL));
        if (g_fake_make_kind == 2)
            return GST_ELEMENT(g_object_new(fake_dec_ll_mode_get_type(), NULL));
    }
    if (g_alias_factory_from && factoryname && strcmp(factoryname, g_alias_factory_from) == 0)
        return __real_gst_element_factory_make(g_alias_factory_to, name);
    return __real_gst_element_factory_make(factoryname, name);
}

extern gboolean __real_gst_element_factory_can_sink_any_caps(GstElementFactory *factory,
                                                             const GstCaps *caps);
gboolean __wrap_gst_element_factory_can_sink_any_caps(GstElementFactory *factory,
                                                      const GstCaps *caps)
{
    if (g_fail_can_sink_count > 0) {
        g_fail_can_sink_count--;
        return FALSE;
    }
    if (g_force_can_sink_pass > 0) {
        g_force_can_sink_pass--;
        return TRUE;
    }
    return __real_gst_element_factory_can_sink_any_caps(factory, caps);
}

extern gboolean __real_gst_bin_add(GstBin *bin, GstElement *element);
gboolean __wrap_gst_bin_add(GstBin *bin, GstElement *element)
{
    if (g_fail_bin_add_at > 0 && --g_fail_bin_add_at == 0)
        return FALSE;
    return __real_gst_bin_add(bin, element);
}

extern gboolean __real_gst_element_link(GstElement *src, GstElement *dest);
gboolean __wrap_gst_element_link(GstElement *src, GstElement *dest)
{
    if (g_fail_link_at > 0 && --g_fail_link_at == 0)
        return FALSE;
    return __real_gst_element_link(src, dest);
}

extern gboolean __real_gst_ghost_pad_set_target(GstGhostPad *gpad, GstPad *newtarget);
gboolean __wrap_gst_ghost_pad_set_target(GstGhostPad *gpad, GstPad *newtarget)
{
    if (newtarget && g_fail_ghost_target_at > 0 && --g_fail_ghost_target_at == 0)
        return FALSE;
    return __real_gst_ghost_pad_set_target(gpad, newtarget);
}

extern gboolean __real_gst_element_sync_state_with_parent(GstElement *element);
gboolean __wrap_gst_element_sync_state_with_parent(GstElement *element)
{
    if (g_fail_sync_state_at > 0 && --g_fail_sync_state_at == 0)
        return FALSE;
    return __real_gst_element_sync_state_with_parent(element);
}

extern gboolean __real_gst_video_info_set_format(GstVideoInfo *info, GstVideoFormat format,
                                                 guint width, guint height);
gboolean __wrap_gst_video_info_set_format(GstVideoInfo *info, GstVideoFormat format, guint width,
                                          guint height)
{
    if (g_fail_video_info_set_format > 0) {
        g_fail_video_info_set_format--;
        gst_video_info_init(info);
        return FALSE;
    }
    return __real_gst_video_info_set_format(info, format, width, height);
}

extern gboolean __real_gst_video_info_from_caps(GstVideoInfo *info, const GstCaps *caps);
gboolean __wrap_gst_video_info_from_caps(GstVideoInfo *info, const GstCaps *caps)
{
    if (g_zero_video_info_from_caps > 0) {
        g_zero_video_info_from_caps--;
        gst_video_info_init(info);
        return TRUE;
    }
    return __real_gst_video_info_from_caps(info, caps);
}

extern gpointer __real_g_object_new(GType type, const gchar *first, ...);
gpointer __wrap_g_object_new(GType type, const gchar *first, ...)
{
    if (g_fail_g_object_new_type != 0 && type == g_fail_g_object_new_type) {
        g_fail_g_object_new_type = 0;
        return NULL;
    }
    va_list ap;
    va_start(ap, first);
    gpointer obj = g_object_new_valist(type, first, ap);
    va_end(ap);
    return obj;
}

extern gulong __real_gst_pad_add_probe(GstPad *pad, GstPadProbeType mask, GstPadProbeCallback cb,
                                       gpointer user_data, GDestroyNotify destroy_data);
gulong __wrap_gst_pad_add_probe(GstPad *pad, GstPadProbeType mask, GstPadProbeCallback cb,
                                gpointer user_data, GDestroyNotify destroy_data)
{
    if (g_probe_count < 16) {
        g_probes[g_probe_count].pad = pad;
        g_probes[g_probe_count].mask = mask;
        g_probes[g_probe_count].cb = cb;
        g_probes[g_probe_count].user = user_data;
        g_probe_count++;
    }
    return __real_gst_pad_add_probe(pad, mask, cb, user_data, destroy_data);
}

extern void __real_gst_event_parse_caps(GstEvent *event, GstCaps **caps);
void __wrap_gst_event_parse_caps(GstEvent *event, GstCaps **caps)
{
    if (g_null_event_parse_caps > 0) {
        g_null_event_parse_caps--;
        *caps = NULL;
        return;
    }
    __real_gst_event_parse_caps(event, caps);
}

extern int __real_nvbuf_fdmap_import(int fd, const NvBufSurfaceMapParams *hint,
                                     NvBufSurface **out_surface);
int __wrap_nvbuf_fdmap_import(int fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out_surface)
{
    if (g_fdmap_import_rc == 0) {
        *out_surface = &g_fake_surf;
        return 0;
    }
    if (g_fdmap_import_rc == -2)
        return -1;
    return __real_nvbuf_fdmap_import(fd, hint, out_surface);
}

extern int __real_nvbuf_fdmap_destroy(NvBufSurface *surface);
int __wrap_nvbuf_fdmap_destroy(NvBufSurface *surface)
{
    if (surface == &g_fake_surf) {
        g_fdmap_destroy_calls++;
        return 0;
    }
    return __real_nvbuf_fdmap_destroy(surface);
}

/* ---- Helpers ---- */

static void send_caps_to_dec(GstElement *dec, GstCaps *caps)
{
    GstPad *sink = gst_element_get_static_pad(dec, "sink");
    gst_element_set_state(dec, GST_STATE_PLAYING);
    gst_pad_send_event(sink, gst_event_new_stream_start("s"));
    gst_pad_send_event(sink, gst_event_new_caps(caps));
    gst_object_unref(sink);
}

/* ---- Tests ---- */

static void test_plugin_module(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = dlopen(V4L2DEC_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            fprintf(stderr, "dlopen failed: %s\n", dlerror());
            exit(1);
        }
        typedef const GstPluginDesc *(*get_desc_fn)(void);
        typedef void (*reg_fn)(void);
        get_desc_fn gd = (get_desc_fn)dlsym(h, "gst_plugin_nvv4l2dec_get_desc");
        reg_fn rf = (reg_fn)dlsym(h, "gst_plugin_nvv4l2dec_register");
        if (!gd || !rf || !gd())
            exit(2);
        rf();
        dlclose(h);
        exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void test_nvmm_tag_and_surface_bridge(void)
{
    reset_hooks();
    /* Force types to be instantiated via a decoder build */
    GstElement *dec = gst_element_factory_make("nvv4l2decoder", NULL);
    assert(dec);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    GstCaps *unk = gst_caps_from_string("video/x-unknown-dummy");
    send_caps_to_dec(dec, unk);
    gst_caps_unref(unk);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* NvV4l2NvmmTag transform_caps with ANY */
    GType tag_type = g_type_from_name("GstNvV4l2NvmmTag");
    assert(tag_type != 0);
    GstBaseTransform *tag = GST_BASE_TRANSFORM(g_object_new(tag_type, NULL));
    GstBaseTransformClass *tc = GST_BASE_TRANSFORM_GET_CLASS(tag);
    GstCaps *any = gst_caps_new_any();
    GstCaps *res = tc->transform_caps(tag, GST_PAD_SINK, any, NULL);
    assert(gst_caps_is_any(res));
    gst_caps_unref(res);
    gst_object_unref(tag);

    /* Instantiate SurfaceBridge by building with VA alias and va-memory=FALSE */
    reset_hooks();
    g_alias_factory_from = "vah264dec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 2;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, "va-memory", FALSE, NULL);
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    GstCaps *h264 = gst_caps_from_string(
        "video/x-h264, stream-format=byte-stream, alignment=au, width=64, height=64");
    send_caps_to_dec(dec, h264);
    gst_caps_unref(h264);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);
    reset_hooks();

    GType bridge_type = g_type_from_name("GstNvV4l2SurfaceBridge");
    assert(bridge_type != 0);
    GstBaseTransform *bridge = GST_BASE_TRANSFORM(g_object_new(bridge_type, NULL));
    GstBaseTransformClass *bc = GST_BASE_TRANSFORM_GET_CLASS(bridge);

    res = bc->transform_caps(bridge, GST_PAD_SINK, any, NULL);
    assert(gst_caps_is_any(res));
    gst_caps_unref(res);

    /* caps_requests with empty caps -> FALSE */
    GstCaps *empty = gst_caps_new_empty();
    res = bc->transform_caps(bridge, GST_PAD_SRC, empty, NULL);
    assert(gst_caps_is_empty(res));
    gst_caps_unref(res);
    gst_caps_unref(empty);

    /* SINK with VAMemory + DMABuf features */
    GstCaps *va_dma = gst_caps_from_string("video/x-raw(memory:VAMemory), format=NV12; "
                                           "video/x-raw(memory:DMABuf), format=NV12");
    res = bc->transform_caps(bridge, GST_PAD_SINK, va_dma, NULL);
    assert(gst_caps_get_size(res) >= 3);
    gst_caps_unref(res);

    /* SRC with DMABuf only + filter */
    GstCaps *dma_only = gst_caps_from_string("video/x-raw(memory:DMABuf), format=NV12");
    res = bc->transform_caps(bridge, GST_PAD_SRC, dma_only, dma_only);
    assert(gst_caps_get_size(res) >= 1);
    gst_caps_unref(res);
    gst_caps_unref(dma_only);
    gst_caps_unref(va_dma);
    gst_caps_unref(any);
    gst_object_unref(bridge);
}

static void test_dummy_dec_edges(void)
{
    reset_hooks();
    GType dummy_type = g_type_from_name("GstNvV4l2DummyDec");
    assert(dummy_type != 0);
    GstElement *dummy = GST_ELEMENT(g_object_new(dummy_type, NULL));
    GstPad *sink = gst_element_get_static_pad(dummy, "sink");
    GstPad *src = gst_element_get_static_pad(dummy, "src");

    gst_element_set_state(dummy, GST_STATE_PLAYING);

    /* Push buffer BEFORE any CAPS event -> hits width<=0 fallback, !has_current_caps,
     * and dummy_raw_caps fps_n<=0 fallback! */
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
    (void)GST_PAD_CHAINFUNC(sink)(sink, GST_OBJECT(dummy), buf);

    /* Send CAPS with width=0, height=0, framerate=0/1 -> hits dummy_info_from_caps clamps */
    GstCaps *zero_caps =
        gst_caps_new_simple("video/x-h264", "width", G_TYPE_INT, 0, "height", G_TYPE_INT, 0,
                            "framerate", GST_TYPE_FRACTION, 0, 1, NULL);
    (void)GST_PAD_EVENTFUNC(sink)(sink, GST_OBJECT(dummy), gst_event_new_caps(zero_caps));

    /* Fail gst_video_info_set_format once -> dummy_raw_caps sees w<=0, h<=0, fps<=0 */
    g_fail_video_info_set_format = 1;
    (void)GST_PAD_EVENTFUNC(sink)(sink, GST_OBJECT(dummy), gst_event_new_caps(zero_caps));
    gst_caps_unref(zero_caps);

    gst_element_set_state(dummy, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(dummy);
    reset_hooks();
}

static void test_properties_and_invalid(void)
{
    reset_hooks();
    GstElement *dec = gst_element_factory_make("nvv4l2decoder", NULL);
    assert(dec);

    /* Set & get every property */
    g_object_set(dec, "capture-io-mode", 2, "capture-buffer-dynamic-allocation", 3,
                 "cudadec-memtype", 1, "disable-dpb", TRUE, "drop-frame-interval", 2,
                 "extract-sei-type5-data", TRUE, "enable-error-check", TRUE,
                 "enable-frame-type-reporting", TRUE, "enable-full-frame", TRUE,
                 "enable-max-performance", TRUE, "gpu-id", 1, "low-latency-mode", TRUE, "mjpeg",
                 TRUE, "num-extra-surfaces", 4, "output-io-mode", 5, "sei-uuid", "0123456789abcdef",
                 "skip-frames", 2, "hw-decode", FALSE, "va-memory", TRUE, NULL);

    gint i1 = 0, i2 = 0, i3 = 0, i4 = 0, i5 = 0, i6 = 0, i7 = 0, i8 = 0;
    gboolean b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0, b7 = 0, b8 = 0, b9 = 0, b10 = 0;
    gchar *s1 = NULL;
    g_object_get(dec, "capture-io-mode", &i1, "capture-buffer-dynamic-allocation", &i2,
                 "cudadec-memtype", &i3, "disable-dpb", &b1, "drop-frame-interval", &i4,
                 "extract-sei-type5-data", &b2, "enable-error-check", &b3,
                 "enable-frame-type-reporting", &b4, "enable-full-frame", &b5,
                 "enable-max-performance", &b6, "gpu-id", &i5, "low-latency-mode", &b7, "mjpeg",
                 &b8, "num-extra-surfaces", &i6, "output-io-mode", &i7, "sei-uuid", &s1,
                 "skip-frames", &i8, "hw-decode", &b9, "va-memory", &b10, NULL);
    assert(i1 == 2 && i2 == 3 && i3 == 1 && b1 && i4 == 2 && b2 && b3 && b4 && b5 && b6);
    assert(i5 == 1 && b7 && b8 && i6 == 4 && i7 == 5 && strcmp(s1, "0123456789abcdef") == 0);
    assert(i8 == 2 && !b9 && b10);
    g_free(s1);

    /* Build dummy backend, then change live props to hit apply_decoder_props(!dec || dummy) */
    GstCaps *unk = gst_caps_from_string("video/x-unknown-dummy");
    send_caps_to_dec(dec, unk);
    g_object_set(dec, "enable-error-check", FALSE, "low-latency-mode", FALSE, "skip-frames", 1,
                 NULL);

    /* Send second CAPS event to hit build_inner(self->built) fast path */
    GstPad *sink = gst_element_get_static_pad(dec, "sink");
    gst_pad_send_event(sink, gst_event_new_caps(unk));
    /* Send FLUSH_STOP to hit frame_count reset */
    gst_pad_send_event(sink, gst_event_new_flush_start());
    gst_pad_send_event(sink, gst_event_new_flush_stop(TRUE));
    gst_object_unref(sink);
    gst_caps_unref(unk);

    /* Invalid property ID on set_property and get_property */
    GObjectClass *oc = G_OBJECT_GET_CLASS(dec);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_INT);
    GParamSpec *ps = g_param_spec_int("bad", "bad", "bad", 0, 10, 0, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(dec), 9999, &v, ps);
    oc->get_property(G_OBJECT(dec), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);

    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);
}

static void test_decoder_selection_and_va_paths(void)
{
    /* 1. NULL caps via wrapped gst_event_parse_caps -> media == NULL (614, 673) */
    reset_hooks();
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    GstElement *dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_null_event_parse_caps = 1;
    GstCaps *dummy_c = gst_caps_from_string("video/x-h264");
    send_caps_to_dec(dec, dummy_c);
    gst_caps_unref(dummy_c);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 2. SW selection: h265 (present & absent), av1 (present & absent),
     * jpeg (jpegdec, avdec_mjpeg, none), openh264 (direct, parsed, no h264parse) */
    const char *codecs[] = {"video/x-h265, stream-format=byte-stream, alignment=au", "video/x-av1",
                            "image/jpeg", "video/x-mjpeg"};
    for (int i = 0; i < 4; i++) {
        /* Present (aliased to identity if missing on host) */
        reset_hooks();
        dec = gst_element_factory_make("nvv4l2decoder", NULL);
        g_object_set(dec, "hw-decode", FALSE, NULL);
        GstCaps *c = gst_caps_from_string(codecs[i]);
        send_caps_to_dec(dec, c);
        gst_element_set_state(dec, GST_STATE_NULL);
        gst_object_unref(dec);

        /* Hidden -> NULL fallback to dummy */
        reset_hooks();
        g_hide_factory[0] = "avdec_h265";
        g_hide_factory[1] = "avdec_av1";
        g_hide_factory[2] = "jpegdec";
        g_hide_factory[3] = "avdec_mjpeg";
        dec = gst_element_factory_make("nvv4l2decoder", NULL);
        g_object_set(dec, "hw-decode", FALSE, NULL);
        send_caps_to_dec(dec, c);
        gst_element_set_state(dec, GST_STATE_NULL);
        gst_object_unref(dec);
        gst_caps_unref(c);
    }

    /* jpeg with jpegdec hidden, avdec_mjpeg present (alias to identity if absent) */
    reset_hooks();
    g_hide_factory[0] = "jpegdec";
    if (!__real_gst_element_factory_find("avdec_mjpeg")) {
        g_alias_factory_from = "avdec_mjpeg";
        g_alias_factory_to = "identity";
    }
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    GstCaps *jpeg = gst_caps_from_string("image/jpeg");
    send_caps_to_dec(dec, jpeg);
    gst_caps_unref(jpeg);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* Ensure avdec_h265 and avdec_av1 TRUE branches hit even if host lacks them */
    const char *sw_f[] = {"avdec_h265", "avdec_av1"};
    const char *sw_c[] = {"video/x-h265", "video/x-av1"};
    for (int i = 0; i < 2; i++) {
        reset_hooks();
        g_alias_factory_from = sw_f[i];
        g_alias_factory_to = "identity";
        dec = gst_element_factory_make("nvv4l2decoder", NULL);
        g_object_set(dec, "hw-decode", FALSE, NULL);
        GstCaps *c = gst_caps_from_string(sw_c[i]);
        send_caps_to_dec(dec, c);
        gst_caps_unref(c);
        gst_element_set_state(dec, GST_STATE_NULL);
        gst_object_unref(dec);
    }

    /* openh264 paths: avdec_h264 hidden, stream-format=avc */
    GstCaps *h264_avc = gst_caps_from_string("video/x-h264, stream-format=avc, alignment=au");

    /* 2a: openh264 accepts directly (line 657 & 690) */
    reset_hooks();
    g_hide_factory[0] = "avdec_h264";
    g_alias_factory_from = "openh264dec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 2;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, h264_avc);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 2b: openh264 rejects avc, h264parse hidden -> line 659 */
    reset_hooks();
    g_hide_factory[0] = "avdec_h264";
    g_hide_factory[1] = "h264parse";
    g_alias_factory_from = "openh264dec";
    g_alias_factory_to = "identity";
    g_fail_can_sink_count = 2;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, h264_avc);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 2c: openh264 rejects avc, h264parse present, parsed accepted -> line 660-668 & 889,
     * and fail h264parse make -> line 892 */
    reset_hooks();
    g_hide_factory[0] = "avdec_h264";
    g_alias_factory_from = "openh264dec";
    g_alias_factory_to = "identity";
    g_fail_can_sink_count = 1;
    g_force_can_sink_pass = 1;
    g_fail_make_factory = "h264parse";
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, h264_avc);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);
    gst_caps_unref(h264_avc);

    /* 3. VA paths: h265 parsed (lines 573-574), av1 missing dims (lines 869-870),
     * va_factory_uses_device make failure (line 600), va+va_memory capsfilter fail (912-913) */
    reset_hooks();
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    g_alias_factory_from = "vah265dec";
    g_alias_factory_to = "identity";
    g_fail_can_sink_count = 1;
    g_force_can_sink_pass = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, "va-memory", TRUE, NULL);
    g_fail_make_factory = "capsfilter";
    GstCaps *h265_nal = gst_caps_from_string("video/x-h265, alignment=nal");
    send_caps_to_dec(dec, h265_nal);
    gst_caps_unref(h265_nal);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* VA av1 parsed caps + without dimensions + with dims/wrong alignment (574-576, 585, 867-868)
     * plus av1parse hidden (579) */
    reset_hooks();
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    g_alias_factory_from = "vaav1dec";
    g_alias_factory_to = "identity";
    g_fail_can_sink_count = 1;
    g_force_can_sink_pass = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, "va-memory", FALSE, NULL);
    GstCaps *av1_align = gst_caps_from_string(
        "video/x-av1, width=64, height=64, alignment=frame, stream-format=raw");
    send_caps_to_dec(dec, av1_align);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* VA h265 with dims + non-au alignment -> hits line 864 */
    reset_hooks();
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    g_alias_factory_from = "vah265dec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, NULL);
    GstCaps *h265_w_nal = gst_caps_from_string("video/x-h265, width=64, height=64, alignment=nal");
    send_caps_to_dec(dec, h265_w_nal);
    gst_caps_unref(h265_w_nal);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    reset_hooks();
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    g_alias_factory_from = "vaav1dec";
    g_alias_factory_to = "identity";
    g_hide_factory[0] = "av1parse";
    g_fail_can_sink_count = 2;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, NULL);
    send_caps_to_dec(dec, av1_align);
    gst_caps_unref(av1_align);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* VA h264 missing dims + parser make failure (862, 890) */
    reset_hooks();
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    g_alias_factory_from = "vah264dec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 1;
    g_fail_make_factory = "h264parse";
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, NULL);
    GstCaps *h264_nodim = gst_caps_from_string("video/x-h264");
    send_caps_to_dec(dec, h264_nodim);
    gst_caps_unref(h264_nodim);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* VA h265 missing dims (864) + decoder make failure (876) */
    reset_hooks();
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    g_alias_factory_from = "vah265dec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 1;
    g_fail_make_factory = "vah265dec";
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, NULL);
    GstCaps *h265_nodim = gst_caps_from_string("video/x-h265");
    send_caps_to_dec(dec, h265_nodim);
    gst_caps_unref(h265_nodim);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* VA jpeg missing dims (627-629, 871) */
    reset_hooks();
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    g_alias_factory_from = "vajpegdec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, NULL);
    GstCaps *jpeg_nodim = gst_caps_from_string("image/jpeg");
    send_caps_to_dec(dec, jpeg_nodim);
    gst_caps_unref(jpeg_nodim);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* va_factory_uses_device: make returns NULL (598) AND make returns FakeDec with device-path
     * (599-605) */
    reset_hooks();
    g_setenv("MAINSTREAM_VA_RENDER_DEVICE", "128", TRUE);
    g_hide_factory[0] = "varenderD128h264dec";
    g_alias_factory_from = "vah264dec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 1;
    g_fail_make_factory = "vah264dec";
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, NULL);
    GstCaps *h264 = gst_caps_from_string(
        "video/x-h264, stream-format=byte-stream, alignment=au, width=64, height=64");
    send_caps_to_dec(dec, h264);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    reset_hooks();
    g_setenv("MAINSTREAM_VA_RENDER_DEVICE", "128", TRUE);
    g_hide_factory[0] = "varenderD128h264dec";
    g_alias_factory_from = "vah264dec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 1;
    g_fake_make_factory = "vah264dec";
    g_fake_make_kind = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, NULL);
    send_caps_to_dec(dec, h264);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");

    /* apply_decoder_props: FakeDec (low-latency) and FakeDecLLMode (low-latency-mode) */
    for (int kind = 1; kind <= 2; kind++) {
        reset_hooks();
        g_alias_factory_from = "avdec_h265";
        g_alias_factory_to = "identity";
        g_fake_make_factory = "avdec_h265";
        g_fake_make_kind = kind;
        dec = gst_element_factory_make("nvv4l2decoder", NULL);
        g_object_set(dec, "hw-decode", FALSE, "low-latency-mode", TRUE, "enable-error-check", TRUE,
                     "skip-frames", 1, NULL);
        GstCaps *h265 = gst_caps_from_string("video/x-h265");
        send_caps_to_dec(dec, h265);
        gst_caps_unref(h265);
        gst_element_set_state(dec, GST_STATE_NULL);
        gst_object_unref(dec);
    }

    gst_caps_unref(h264);
    reset_hooks();
}

static void test_add_and_link_and_retry_faults(void)
{
    GstCaps *h265 = gst_caps_from_string("video/x-h265");

    /* 1. add_and_link: fail gst_bin_add (803-805) -> SW+convert fails, retry without convert
     * succeeds (976-978)! */
    reset_hooks();
    g_alias_factory_from = "avdec_h265";
    g_alias_factory_to = "identity";
    g_fail_bin_add_at = 1;
    GstElement *dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, h265);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 2. add_and_link: fail gst_element_link (810-812) */
    reset_hooks();
    g_alias_factory_from = "avdec_h265";
    g_alias_factory_to = "identity";
    g_fail_link_at = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, h265);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 3. add_and_link: fail gst_ghost_pad_set_target (816-817) */
    reset_hooks();
    g_alias_factory_from = "avdec_h265";
    g_alias_factory_to = "identity";
    g_fail_ghost_target_at = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, h265);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 4. add_and_link: fail gst_element_sync_state_with_parent (821-823) */
    reset_hooks();
    g_alias_factory_from = "avdec_h265";
    g_alias_factory_to = "identity";
    g_fail_sync_state_at = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, h265);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 5. Both SW+convert and SW-only fail -> line 979 -> dummy; also fail nvmm_tag g_object_new
     * (line 918) */
    reset_hooks();
    g_alias_factory_from = "avdec_h265";
    g_alias_factory_to = "identity";
    g_fail_g_object_new_type = g_type_from_name("GstNvV4l2NvmmTag");
    /* Make second attempt fail via gst_element_link too so it falls back to dummy */
    g_fail_link_at = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, h265);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 6. SurfaceBridge g_object_new returns NULL (line 924) */
    reset_hooks();
    g_unsetenv("MAINSTREAM_VA_RENDER_DEVICE");
    g_alias_factory_from = "vah265dec";
    g_alias_factory_to = "identity";
    g_force_can_sink_pass = 1;
    g_fail_g_object_new_type = g_type_from_name("GstNvV4l2SurfaceBridge");
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", TRUE, "va-memory", FALSE, NULL);
    send_caps_to_dec(dec, h265);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 7. build_dummy: g_object_new(DummyDec) returns NULL (line 833) -> sink_event_probe ERROR
     * (1065-1066) */
    reset_hooks();
    g_fail_g_object_new_type = g_type_from_name("GstNvV4l2DummyDec");
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    GstCaps *unk = gst_caps_from_string("video/x-unknown-dummy");
    send_caps_to_dec(dec, unk);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    /* 8. build_dummy: add_and_link fails (line 837) -> drop_child non-parented (765-766) */
    reset_hooks();
    g_fail_bin_add_at = 1;
    dec = gst_element_factory_make("nvv4l2decoder", NULL);
    g_object_set(dec, "hw-decode", FALSE, NULL);
    send_caps_to_dec(dec, unk);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);

    gst_caps_unref(unk);
    gst_caps_unref(h265);
    reset_hooks();
}

static void test_src_query_prefer_va_and_probes(void)
{
    reset_hooks();
    GstElement *dec = gst_element_factory_make("nvv4l2decoder", NULL);
    assert(dec);
    /* Probes 0 and 1 were installed in init: sink_event_probe and drop_src_probe */
    assert(g_probe_count >= 2);
    CapturedProbe sink_ev_probe = g_probes[0];
    CapturedProbe src_drop_probe = g_probes[1];

    /* 1. src_query with non-VA filter -> filter_wants_va_memory returns FALSE (1014-1020) */
    GstPad *src = gst_element_get_static_pad(dec, "src");
    GstCaps *raw_filter = gst_caps_from_string("video/x-raw, format=NV12");
    GstQuery *q1 = gst_query_new_caps(raw_filter);
    assert(gst_pad_query(src, q1));
    gst_query_unref(q1);
    gst_caps_unref(raw_filter);

    /* 2. src_query with VA+DMABuf+raw filter -> filter_wants_va_memory TRUE ->
     * gst_nv_v4l2_dec_prefer_va_caps (984-1006, 1038-1046) */
    GstCaps *va_filter = gst_caps_from_string("video/x-raw, format=NV12; "
                                              "video/x-raw(memory:DMABuf), format=NV12; "
                                              "video/x-raw(memory:VAMemory), format=NV12");
    GstQuery *q2 = gst_query_new_caps(va_filter);
    assert(gst_pad_query(src, q2));
    GstCaps *qres = NULL;
    gst_query_parse_caps_result(q2, &qres);
    assert(qres && gst_caps_get_size(qres) >= 3);
    /* First structure should be VAMemory */
    assert(gst_caps_features_contains(gst_caps_get_features(qres, 0), "memory:VAMemory"));
    gst_query_unref(q2);
    gst_caps_unref(va_filter);

    /* 3. Build a real SW/alias backend to capture skip_encoded_probe (probe #2) */
    g_alias_factory_from = "avdec_h265";
    g_alias_factory_to = "identity";
    g_object_set(dec, "hw-decode", FALSE, NULL);
    GstCaps *h265 = gst_caps_from_string("video/x-h265");
    send_caps_to_dec(dec, h265);
    gst_caps_unref(h265);
    assert(g_probe_count >= 3);
    CapturedProbe skip_probe = g_probes[2];

    /* Invoke probes with NULL/non-buffer edge infos (lines 746, 1055, 1150) */
    GstPadProbeInfo null_info = {0};
    null_info.type = GST_PAD_PROBE_TYPE_BUFFER;
    null_info.data = NULL;
    assert(skip_probe.cb(skip_probe.pad, &null_info, skip_probe.user) == GST_PAD_PROBE_OK);

    null_info.type = GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM;
    null_info.data = NULL;
    assert(sink_ev_probe.cb(sink_ev_probe.pad, &null_info, sink_ev_probe.user) == GST_PAD_PROBE_OK);
    assert(src_drop_probe.cb(src_drop_probe.pad, &null_info, src_drop_probe.user) ==
           GST_PAD_PROBE_OK);

    /* 4. attach_nvbuf_from_dmabuf via drop_src_probe */
    int pfd[2];
    assert(pipe(pfd) == 0);
    GstAllocator *dmabuf_alloc = gst_dmabuf_allocator_new();

    /* 4a: Buffer with GstVideoMeta + DMABuf memory -> nvbuf_fdmap_import OK -> qdata + free */
    g_fdmap_import_rc = 0;
    GstBuffer *b1 = gst_buffer_new();
    gst_buffer_append_memory(b1, gst_dmabuf_allocator_alloc(dmabuf_alloc, dup(pfd[0]), 4096));
    gst_buffer_add_video_meta(b1, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, 64, 64);
    GstPadProbeInfo binfo = {0};
    binfo.type = GST_PAD_PROBE_TYPE_BUFFER;
    binfo.data = b1;
    assert(src_drop_probe.cb(src, &binfo, src_drop_probe.user) == GST_PAD_PROBE_OK);
    /* Second call on same buffer hits qdata already-set fast return */
    assert(src_drop_probe.cb(src, &binfo, src_drop_probe.user) == GST_PAD_PROBE_OK);
    gst_buffer_unref(b1);
    assert(g_fdmap_destroy_calls == 1);

    /* 4b: Buffer WITHOUT GstVideoMeta, pad has NO current caps -> line 1126-1129 */
    GstPad *dummy_pad = gst_pad_new("p", GST_PAD_SRC);
    gst_pad_set_active(dummy_pad, TRUE);
    GstBuffer *b2 = gst_buffer_new();
    gst_buffer_append_memory(b2, gst_dmabuf_allocator_alloc(dmabuf_alloc, dup(pfd[0]), 4096));
    binfo.data = b2;
    assert(src_drop_probe.cb(dummy_pad, &binfo, src_drop_probe.user) == GST_PAD_PROBE_OK);

    /* 4c: Pad has non-video caps -> caps != NULL, gst_video_info_from_caps FALSE (line 1127-1128)
     */
    GstCaps *nonvid = gst_caps_from_string("application/x-test");
    gst_pad_set_caps(dummy_pad, nonvid);
    gst_caps_unref(nonvid);
    assert(src_drop_probe.cb(dummy_pad, &binfo, src_drop_probe.user) == GST_PAD_PROBE_OK);

    /* 4d: Pad has NV12 caps, video_info_from_caps returns zero width -> line 1139-1140 */
    GstCaps *nv12 = gst_caps_from_string("video/x-raw, format=NV12, width=64, height=64");
    gst_pad_set_caps(dummy_pad, nv12);
    g_zero_video_info_from_caps = 1;
    assert(src_drop_probe.cb(dummy_pad, &binfo, src_drop_probe.user) == GST_PAD_PROBE_OK);

    /* 4e: Pad has NV12 caps, normal video_info_from_caps -> lines 1131-1137 + import OK */
    assert(src_drop_probe.cb(dummy_pad, &binfo, src_drop_probe.user) == GST_PAD_PROBE_OK);
    gst_caps_unref(nv12);
    gst_buffer_unref(b2);
    assert(g_fdmap_destroy_calls == 2);

    gst_object_unref(dummy_pad);
    gst_object_unref(dmabuf_alloc);
    close(pfd[0]);
    close(pfd[1]);
    gst_object_unref(src);
    gst_element_set_state(dec, GST_STATE_NULL);
    gst_object_unref(dec);
    reset_hooks();
}

int main(int argc, char **argv)
{
    test_plugin_module();
    gst_init(&argc, &argv);
    assert(gst_nv_v4l2_dec_register(NULL));

    test_nvmm_tag_and_surface_bridge();
    test_dummy_dec_edges();
    test_properties_and_invalid();
    test_decoder_selection_and_va_paths();
    test_add_and_link_and_retry_faults();
    test_src_query_prefer_va_and_probes();

    printf("test_nvv4l2dec_faults: ALL PASS\n");
    return 0;
}
