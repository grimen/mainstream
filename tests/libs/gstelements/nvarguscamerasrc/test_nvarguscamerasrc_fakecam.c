/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvarguscamerasrc with an injected fake camera (issue #365).
 *
 * CPU CI has no /dev/video*. This test registers a live GstPushSrc under the
 * factory name "v4l2src" (the backend the wrap is documented to use), so the
 * real bin graph runs end to end without a device.
 *
 * Contract sources (written BEFORE the #365 implementation):
 *   - public gst-inspect dump of nvarguscamerasrc: src template is
 *     video/x-raw(memory:NVMM), format NV12; `timeout` = "timeout to capture
 *     in seconds (Either specify timeout or num-buffers, not both)", 0 = off;
 *     GstBaseSrc num-buffers = "Number of buffers to output before sending
 *     EOS (-1 = unlimited)".
 *   - Apache call sites: deepstream_source_bin.c create_camera_source_bin()
 *     (NV_DS_SOURCE_CAMERA_CSI) and deepstream_ipc_test_app.c build
 *     `nvarguscamerasrc sensor-id=N ! capsfilter
 *     caps="video/x-raw(memory:NVMM), format=NV12, width, height, framerate"`
 *     and require gst_element_link to succeed.
 *   - packet #198: sensor-id N maps to v4l2src device=/dev/videoN.
 */
#include <stdio.h>
#include <string.h>

#include <gst/base/gstpushsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvarguscamerasrc.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---------------------------------------------------------------- fake cam */

#define FAKE_W 320
#define FAKE_H 240
#define FAKE_FPS 30

typedef struct {
    GstPushSrc parent;
    gchar *device;
    GstVideoInfo info;
    guint64 n;
} FakeCam;

typedef struct {
    GstPushSrcClass parent_class;
} FakeCamClass;

enum { FAKE_PROP_0, FAKE_PROP_DEVICE };

/* Formats the fake camera offers; set before registration. */
static const gchar *g_fake_formats = "{ NV12, YUY2 }";
static gchar *g_last_device;

GType fake_cam_get_type(void);
G_DEFINE_TYPE(FakeCam, fake_cam, GST_TYPE_PUSH_SRC)

static void fake_cam_set_property(GObject *o, guint id, const GValue *v, GParamSpec *ps)
{
    FakeCam *self = (FakeCam *)o;
    if (id == FAKE_PROP_DEVICE) {
        g_free(self->device);
        self->device = g_value_dup_string(v);
        g_free(g_last_device);
        g_last_device = g_strdup(self->device);
    }
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, ps);
}

static void fake_cam_get_property(GObject *o, guint id, GValue *v, GParamSpec *ps)
{
    FakeCam *self = (FakeCam *)o;
    if (id == FAKE_PROP_DEVICE)
        g_value_set_string(v, self->device);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, ps);
}

static void fake_cam_finalize(GObject *o)
{
    g_free(((FakeCam *)o)->device);
    G_OBJECT_CLASS(fake_cam_parent_class)->finalize(o);
}

static GstCaps *fake_cam_get_caps(GstBaseSrc *src, GstCaps *filter)
{
    gchar *s = g_strdup_printf("video/x-raw, format=(string)%s, width=(int)[ 1, MAX ], "
                               "height=(int)[ 1, MAX ], framerate=(fraction)[ 0/1, MAX ]",
                               g_fake_formats);
    GstCaps *caps = gst_caps_from_string(s);

    (void)src;
    g_free(s);
    if (filter) {
        GstCaps *tmp = gst_caps_intersect_full(filter, caps, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(caps);
        caps = tmp;
    }
    return caps;
}

static GstCaps *fake_cam_fixate(GstBaseSrc *src, GstCaps *caps)
{
    GstStructure *s;

    (void)src;
    caps = gst_caps_make_writable(caps);
    s = gst_caps_get_structure(caps, 0);
    gst_structure_fixate_field_nearest_int(s, "width", FAKE_W);
    gst_structure_fixate_field_nearest_int(s, "height", FAKE_H);
    gst_structure_fixate_field_nearest_fraction(s, "framerate", FAKE_FPS, 1);
    return gst_caps_fixate(caps);
}

static gboolean fake_cam_set_caps(GstBaseSrc *src, GstCaps *caps)
{
    FakeCam *self = (FakeCam *)src;
    return gst_video_info_from_caps(&self->info, caps);
}

static gboolean fake_cam_start(GstBaseSrc *src)
{
    ((FakeCam *)src)->n = 0;
    return TRUE;
}

static void fake_cam_get_times(GstBaseSrc *src, GstBuffer *buf, GstClockTime *start,
                               GstClockTime *end)
{
    (void)src;
    *start = GST_BUFFER_PTS(buf);
    *end = GST_BUFFER_PTS_IS_VALID(buf) && GST_BUFFER_DURATION_IS_VALID(buf)
               ? GST_BUFFER_PTS(buf) + GST_BUFFER_DURATION(buf)
               : GST_CLOCK_TIME_NONE;
}

static GstFlowReturn fake_cam_create(GstPushSrc *src, GstBuffer **out)
{
    FakeCam *self = (FakeCam *)src;
    GstClockTime dur = gst_util_uint64_scale(GST_SECOND, 1, FAKE_FPS);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&self->info), NULL);

    if (!buf)
        return GST_FLOW_ERROR;
    gst_buffer_memset(buf, 0, 0x80, GST_VIDEO_INFO_SIZE(&self->info));
    GST_BUFFER_PTS(buf) = self->n * dur;
    GST_BUFFER_DURATION(buf) = dur;
    self->n++;
    *out = buf;
    return GST_FLOW_OK;
}

static void fake_cam_class_init(FakeCamClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    GstElementClass *ec = GST_ELEMENT_CLASS(klass);
    GstBaseSrcClass *bc = GST_BASE_SRC_CLASS(klass);
    GstPushSrcClass *pc = GST_PUSH_SRC_CLASS(klass);
    static GstStaticPadTemplate tmpl =
        GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw"));

    oc->set_property = fake_cam_set_property;
    oc->get_property = fake_cam_get_property;
    oc->finalize = fake_cam_finalize;
    g_object_class_install_property(
        oc, FAKE_PROP_DEVICE,
        g_param_spec_string("device", "device", "device", NULL, G_PARAM_READWRITE));
    gst_element_class_set_static_metadata(ec, "fake v4l2src", "Source/Video", "test", "test");
    gst_element_class_add_static_pad_template(ec, &tmpl);
    bc->get_caps = fake_cam_get_caps;
    bc->fixate = fake_cam_fixate;
    bc->set_caps = fake_cam_set_caps;
    bc->start = fake_cam_start;
    bc->get_times = fake_cam_get_times;
    pc->create = fake_cam_create;
}

static void fake_cam_init(FakeCam *self)
{
    gst_base_src_set_live(GST_BASE_SRC(self), TRUE);
    gst_base_src_set_format(GST_BASE_SRC(self), GST_FORMAT_TIME);
}

/* ---------------------------------------------------------------- helpers */

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

typedef struct {
    guint buffers;
    GstClockTime first_pts;
    GstClockTime last_pts;
    gboolean mapped_ok;
} Stats;

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Stats *st = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    GstMapInfo map;

    (void)pad;
    if (!buf)
        return GST_PAD_PROBE_OK;
    if (st->buffers == 0)
        st->first_pts = GST_BUFFER_PTS(buf);
    st->last_pts = GST_BUFFER_PTS(buf);
    st->buffers++;
    if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
        if (map.size < (gsize)FAKE_W * FAKE_H * 3 / 2)
            st->mapped_ok = FALSE;
        gst_buffer_unmap(buf, &map);
    }
    else
        st->mapped_ok = FALSE;
    return GST_PAD_PROBE_OK;
}

typedef struct {
    GstElement *pipe;
    GstElement *cam;
    GstElement *filter;
    GstElement *sink;
    GstPad *sinkpad;
    Stats st;
} Rig;

/* nvarguscamerasrc ! capsfilter caps=<caps> ! fakesink, built like the DS
 * CSI source bin: explicit gst_element_link, not parse-launch. */
static gboolean rig_build(Rig *r, const char *caps_str)
{
    GstCaps *caps;
    gboolean linked;

    memset(r, 0, sizeof(*r));
    r->st.mapped_ok = TRUE;
    r->st.first_pts = r->st.last_pts = GST_CLOCK_TIME_NONE;
    r->pipe = gst_pipeline_new("p");
    r->cam = gst_element_factory_make("nvarguscamerasrc", "src_elem");
    r->filter = gst_element_factory_make("capsfilter", "src_cap_filter");
    r->sink = gst_element_factory_make("fakesink", "sink");
    CHECK(r->cam && r->filter && r->sink, "create nvarguscamerasrc/capsfilter/fakesink");
    if (!r->cam || !r->filter || !r->sink)
        return FALSE;
    caps = gst_caps_from_string(caps_str);
    g_object_set(r->filter, "caps", caps, NULL);
    gst_caps_unref(caps);
    g_object_set(r->sink, "sync", FALSE, NULL);
    gst_bin_add_many(GST_BIN(r->pipe), r->cam, r->filter, r->sink, NULL);
    linked = gst_element_link_many(r->cam, r->filter, r->sink, NULL);
    r->sinkpad = gst_element_get_static_pad(r->sink, "sink");
    gst_pad_add_probe(r->sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &r->st, NULL);
    return linked;
}

static void rig_free(Rig *r)
{
    if (r->pipe) {
        gst_element_set_state(r->pipe, GST_STATE_NULL);
        gst_object_unref(r->pipe);
    }
    if (r->sinkpad)
        gst_object_unref(r->sinkpad);
    memset(r, 0, sizeof(*r));
}

/* Run to EOS/ERROR or until `wait` elapses. Returns the message type seen
 * (GST_MESSAGE_UNKNOWN on timeout). */
static GstMessageType rig_run(Rig *r, GstClockTime wait, gint64 *elapsed_us)
{
    GstBus *bus = gst_element_get_bus(r->pipe);
    GstMessage *msg;
    GstMessageType t = GST_MESSAGE_UNKNOWN;
    gint64 t0 = g_get_monotonic_time();

    if (gst_element_set_state(r->pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        gst_object_unref(bus);
        return GST_MESSAGE_ERROR;
    }
    msg = gst_bus_timed_pop_filtered(bus, wait, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (elapsed_us)
        *elapsed_us = g_get_monotonic_time() - t0;
    if (msg) {
        t = GST_MESSAGE_TYPE(msg);
        if (t == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gst_message_parse_error(msg, &e, NULL);
            fprintf(stderr, "pipeline error: %s\n", e ? e->message : "?");
            g_clear_error(&e);
        }
        gst_message_unref(msg);
    }
    gst_object_unref(bus);
    return t;
}

static GstCaps *negotiated_caps(Rig *r)
{
    GstPad *pad = gst_element_get_static_pad(r->filter, "src");
    GstCaps *caps = pad ? gst_pad_get_current_caps(pad) : NULL;
    if (pad)
        gst_object_unref(pad);
    return caps;
}

/* ------------------------------------------------------------------ tests */

#define DS_CSI_CAPS                                                                                \
    "video/x-raw(memory:NVMM), format=(string)NV12, width=(int)320, height=(int)240, "             \
    "framerate=(fraction)30/1"

/* Timeout / EOS behaviour does not depend on the memory feature. */
#define HOST_CAPS "video/x-raw, format=(string)NV12"

static void test_fake_is_backend(void)
{
    GstElement *e = gst_element_factory_make("v4l2src", NULL);
    CHECK(e && G_TYPE_CHECK_INSTANCE_TYPE(e, fake_cam_get_type()),
          "precondition: fake camera registered as v4l2src");
    if (e)
        gst_object_unref(e);
}

static void test_template_has_nvmm_nv12(void)
{
    GstElementFactory *f = gst_element_factory_find("nvarguscamerasrc");
    const GList *l;
    gboolean found = FALSE;

    CHECK(f != NULL, "nvarguscamerasrc factory");
    if (!f)
        return;
    for (l = gst_element_factory_get_static_pad_templates(f); l; l = l->next) {
        GstStaticPadTemplate *t = l->data;
        GstCaps *caps;
        GstCaps *want;

        if (t->direction != GST_PAD_SRC)
            continue;
        caps = gst_static_caps_get(&t->static_caps);
        want = gst_caps_from_string("video/x-raw(memory:NVMM), format=(string)NV12");
        found = gst_caps_can_intersect(caps, want);
        gst_caps_unref(want);
        gst_caps_unref(caps);
    }
    CHECK(found, "src template offers video/x-raw(memory:NVMM), format=NV12");
    gst_object_unref(f);
}

/* DS create_camera_source_bin(): link to NVMM NV12 capsfilter, then run. */
static void test_ds_csi_bin_nvmm(void)
{
    Rig r;
    GstMessageType t;
    GstCaps *caps;

    g_fake_formats = "{ NV12, YUY2 }";
    g_free(g_last_device);
    g_last_device = NULL;
    if (!rig_build(&r, DS_CSI_CAPS)) {
        CHECK(FALSE, "gst_element_link(nvarguscamerasrc, capsfilter NVMM NV12) succeeds");
        rig_free(&r);
        return;
    }
    g_object_set(r.cam, "sensor-id", 2, "num-buffers", 5, NULL);
    t = rig_run(&r, 10 * GST_SECOND, NULL);
    CHECK(t == GST_MESSAGE_EOS, "num-buffers=5 ends with EOS");
    CHECK(r.st.buffers == 5, "num-buffers=5 delivers exactly 5 buffers");
    CHECK(r.st.mapped_ok, "NVMM output buffers are mappable NV12 frames");
    CHECK(g_last_device && strcmp(g_last_device, "/dev/video2") == 0,
          "sensor-id 2 drives backend device=/dev/video2");
    caps = negotiated_caps(&r);
    if (caps) {
        GstCaps *want = gst_caps_from_string(DS_CSI_CAPS);
        CHECK(gst_caps_is_equal_fixed(caps, want), "negotiated DS CSI caps (NVMM NV12 320x240@30)");
        gst_caps_unref(want);
        gst_caps_unref(caps);
    }
    else
        CHECK(FALSE, "caps negotiated on capsfilter src");
    rig_free(&r);
}

/* USB webcams usually give YUY2; DS still asks for NVMM NV12. */
static void test_ds_csi_bin_from_yuy2_camera(void)
{
    Rig r;
    GstMessageType t;

    if (!have_factory("videoconvert")) {
        printf("note: no videoconvert; YUY2-only camera case not checked\n");
        return;
    }
    g_fake_formats = "{ YUY2 }";
    if (!rig_build(&r, DS_CSI_CAPS)) {
        CHECK(FALSE, "link NVMM NV12 capsfilter (YUY2 camera)");
        rig_free(&r);
        g_fake_formats = "{ NV12, YUY2 }";
        return;
    }
    g_object_set(r.cam, "num-buffers", 3, NULL);
    t = rig_run(&r, 10 * GST_SECOND, NULL);
    CHECK(t == GST_MESSAGE_EOS, "YUY2 camera: EOS after num-buffers");
    CHECK(r.st.buffers == 3, "YUY2 camera: 3 NVMM NV12 buffers");
    CHECK(r.st.mapped_ok, "YUY2 camera: output buffers hold NV12 frames");
    rig_free(&r);
    g_fake_formats = "{ NV12, YUY2 }";
}

/* Plain host caps keep working (existing non-DS users). */
static void test_host_caps_still_work(void)
{
    Rig r;
    GstMessageType t;
    GstCaps *caps;

    if (!rig_build(&r, HOST_CAPS)) {
        CHECK(FALSE, "link host video/x-raw NV12 capsfilter");
        rig_free(&r);
        return;
    }
    g_object_set(r.cam, "num-buffers", 2, NULL);
    t = rig_run(&r, 10 * GST_SECOND, NULL);
    CHECK(t == GST_MESSAGE_EOS, "host caps: EOS after num-buffers");
    CHECK(r.st.buffers == 2, "host caps: 2 buffers");
    caps = negotiated_caps(&r);
    if (caps) {
        GstCapsFeatures *feat = gst_caps_get_features(caps, 0);
        CHECK(!feat || gst_caps_features_is_equal(feat, GST_CAPS_FEATURES_MEMORY_SYSTEM_MEMORY),
              "host caps negotiate system memory");
        gst_caps_unref(caps);
    }
    rig_free(&r);
}

/* timeout=N: capture for N seconds, then EOS (num-buffers unlimited). */
static void test_timeout_sends_eos(void)
{
    Rig r;
    GstMessageType t;
    gint64 elapsed = 0;
    GstClockTime limit = 1 * GST_SECOND;
    GstClockTime frame = GST_SECOND / FAKE_FPS;

    if (!rig_build(&r, HOST_CAPS)) {
        CHECK(FALSE, "link for timeout test");
        rig_free(&r);
        return;
    }
    g_object_set(r.cam, "timeout", 1u, NULL);
    t = rig_run(&r, 6 * GST_SECOND, &elapsed);
    CHECK(t == GST_MESSAGE_EOS, "timeout=1 ends the stream with EOS");
    CHECK(elapsed < 4 * G_USEC_PER_SEC, "timeout=1 EOS arrives within a few seconds");
    CHECK(r.st.buffers >= 1, "timeout=1 delivers frames before EOS");
    CHECK(r.st.buffers <= (guint)(FAKE_FPS + 4), "timeout=1 stops after about 1 s of frames");
    CHECK(GST_CLOCK_TIME_IS_VALID(r.st.last_pts) && r.st.last_pts <= limit + 2 * frame,
          "no frame after the 1 s capture window");
    rig_free(&r);
}

/* timeout=0 and num-buffers=-1: continuous capture, no EOS. */
static void test_no_timeout_keeps_running(void)
{
    Rig r;
    GstMessageType t;

    if (!rig_build(&r, HOST_CAPS)) {
        CHECK(FALSE, "link for no-timeout test");
        rig_free(&r);
        return;
    }
    t = rig_run(&r, 1500 * GST_MSECOND, NULL);
    CHECK(t == GST_MESSAGE_UNKNOWN, "timeout=0: no EOS/error while capturing");
    CHECK(r.st.buffers >= 10, "timeout=0: frames keep flowing");
    rig_free(&r);
}

/* Re-running after NULL restarts the timeout window. */
static void test_timeout_rearms_after_restart(void)
{
    Rig r;
    GstMessageType t;

    if (!rig_build(&r, HOST_CAPS)) {
        CHECK(FALSE, "link for timeout restart test");
        rig_free(&r);
        return;
    }
    g_object_set(r.cam, "timeout", 1u, NULL);
    t = rig_run(&r, 6 * GST_SECOND, NULL);
    CHECK(t == GST_MESSAGE_EOS, "timeout run 1: EOS");
    gst_element_set_state(r.pipe, GST_STATE_NULL);
    r.st.buffers = 0;
    t = rig_run(&r, 6 * GST_SECOND, NULL);
    CHECK(t == GST_MESSAGE_EOS, "timeout run 2 (after NULL): EOS again");
    CHECK(r.st.buffers >= 1, "timeout run 2 delivers frames");
    rig_free(&r);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    if (!have_factory("capsfilter") || !have_factory("fakesink")) {
        printf("SKIP no coreelements (capsfilter/fakesink)\n");
        return 0;
    }
    /* Replace any installed v4l2src with the fake camera for this process. */
    CHECK(gst_element_register(NULL, "v4l2src", GST_RANK_PRIMARY + 100, fake_cam_get_type()),
          "register fake v4l2src");
    CHECK(gst_nv_argus_camera_src_register(NULL), "register nvarguscamerasrc");

    test_fake_is_backend();
    test_template_has_nvmm_nv12();
    test_ds_csi_bin_nvmm();
    test_ds_csi_bin_from_yuy2_camera();
    test_host_caps_still_work();
    test_timeout_sends_eos();
    test_no_timeout_keeps_running();
    test_timeout_rearms_after_restart();

    g_free(g_last_device);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvarguscamerasrc fake-camera contract ok\n");
    return 0;
}
