/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The VA encode path of nvv4l2h26*enc on a host without a VA device. Stand-in
 * GStreamer elements take the gst-plugin-va factory names (vah264enc,
 * vah265lpenc, varenderD129h264enc, vapostproc) and nvvideoconvert's. The
 * stand-in encoder is a GstVideoEncoder that sets the same min-pts as
 * gst-plugin-va's encoders (1000 hours), so the base class moves its output
 * buffers and segment later, and it has the VA b-frames, rate-control and
 * per-frame-type QP properties. Real VA encode is in test_nvv4l2enc_va.
 *
 * Contract:
 *  - A VA factory that cannot be created is not used; encode goes on off VA.
 *  - DS Gst-nvvideo4linux2 encoder output keeps the input timestamps at the
 *    default num-B-Frames=0 (no reordering): output PTS and DTS equal the
 *    input PTS, also after a flushing seek.
 *  - With B frames every coded frame keeps its input running time.
 *  - num-B-Frames reaches the VA encoder's b-frames property.
 *  - control-rate maps to the libva rate-control modes (va/va.h: VA_RC_CBR
 *    0x2, VA_RC_VBR 0x4, VA_RC_CQP 0x10); constantQP sends constqp "I:P:B"
 *    as one QP per frame type; bitrate goes to VA in kbit/s.
 *  - MAINSTREAM_DRM_DEVICE selects the VA factory whose device-path matches;
 *    without a match no VA encoder is used.
 *  - When no full VA encoder exists for the codec, the low-power one is used.
 *  - Encode sessions one after another in a process overlap: the last session
 *    on a device stays open until a later one there has put out its first
 *    coded frame, and is closed then (#1214). This holds after EOS, after a
 *    stop in mid-stream, and when one element is stopped and started again.
 */
#include <stdio.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/gstvideoencoder.h>

#include "gstnvv4l2enc.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* gst-plugin-va encoders: gst_video_encoder_set_min_pts(1000 hours). */
#define VA_MIN_PTS (GST_SECOND * 60 * 60 * 1000)

/* ---- stand-in VA encoder ---- */

typedef struct {
    GstVideoEncoder parent;
    guint b_frames;
    gint rate_control;
    guint bitrate;
    guint qp[3];
    gboolean first;
    gboolean session;
} VaStandin;

typedef struct {
    GstVideoEncoderClass parent_class;
    gboolean h265;
    const char *device_path;
} VaStandinClass;

typedef struct {
    gboolean h265;
    const char *device_path;
} VaStandinParams;

enum { VP_0, VP_B_FRAMES, VP_RATE_CONTROL, VP_BITRATE, VP_QPI, VP_QPP, VP_QPB, VP_DEVICE_PATH };

static void va_standin_set_property(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    VaStandin *s = (VaStandin *)o;
    if (id == VP_B_FRAMES)
        s->b_frames = g_value_get_uint(v);
    else if (id == VP_RATE_CONTROL)
        s->rate_control = g_value_get_int(v);
    else if (id == VP_BITRATE)
        s->bitrate = g_value_get_uint(v);
    else if (id >= VP_QPI && id <= VP_QPB)
        s->qp[id - VP_QPI] = g_value_get_uint(v);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}

static void va_standin_get_property(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    VaStandin *s = (VaStandin *)o;
    if (id == VP_B_FRAMES)
        g_value_set_uint(v, s->b_frames);
    else if (id == VP_RATE_CONTROL)
        g_value_set_int(v, s->rate_control);
    else if (id == VP_BITRATE)
        g_value_set_uint(v, s->bitrate);
    else if (id >= VP_QPI && id <= VP_QPB)
        g_value_set_uint(v, s->qp[id - VP_QPI]);
    else if (id == VP_DEVICE_PATH)
        g_value_set_string(v, ((VaStandinClass *)G_OBJECT_GET_CLASS(o))->device_path);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}

/* Encode sessions, as gst-plugin-va has them: opened by the first caps, closed
 * by stop() (PAUSED to READY). */
static gint g_sessions_open;
static gint g_sessions_begun;
static gint g_lone_first_pictures; /* first pictures coded with no other session open */

static gboolean va_standin_stop(GstVideoEncoder *e)
{
    VaStandin *s = (VaStandin *)e;
    if (s->session)
        g_atomic_int_add(&g_sessions_open, -1);
    s->session = FALSE;
    return TRUE;
}

static gboolean va_standin_start(GstVideoEncoder *e)
{
    ((VaStandin *)e)->first = TRUE;
    gst_video_encoder_set_min_pts(e, VA_MIN_PTS);
    return TRUE;
}

static gboolean va_standin_set_format(GstVideoEncoder *e, GstVideoCodecState *state)
{
    VaStandinClass *k = (VaStandinClass *)G_OBJECT_GET_CLASS(e);
    if (!((VaStandin *)e)->session) {
        ((VaStandin *)e)->session = TRUE;
        g_atomic_int_inc(&g_sessions_open);
        g_atomic_int_inc(&g_sessions_begun);
    }
    GstCaps *caps =
        gst_caps_new_simple(k->h265 ? "video/x-h265" : "video/x-h264", "stream-format",
                            G_TYPE_STRING, "byte-stream", "alignment", G_TYPE_STRING, "au", NULL);
    GstCaps *peer = gst_pad_peer_query_caps(GST_VIDEO_ENCODER_SRC_PAD(e), caps);
    if (peer && !gst_caps_is_empty(peer)) {
        gst_caps_unref(caps);
        caps = gst_caps_fixate(peer);
    }
    else if (peer) {
        gst_caps_unref(peer);
    }
    gst_video_codec_state_unref(gst_video_encoder_set_output_state(e, caps, state));
    return TRUE;
}

/* One access unit per frame, in input order: an AUD NAL. */
static GstFlowReturn va_standin_handle_frame(GstVideoEncoder *e, GstVideoCodecFrame *frame)
{
    static const guint8 au[] = {0x00, 0x00, 0x00, 0x01, 0x09, 0xf0};
    VaStandin *s = (VaStandin *)e;
    frame->output_buffer = gst_buffer_new_memdup(au, sizeof(au));
    if (s->first) {
        GST_VIDEO_CODEC_FRAME_SET_SYNC_POINT(frame);
        if (g_atomic_int_get(&g_sessions_open) < 2)
            g_atomic_int_inc(&g_lone_first_pictures);
    }
    s->first = FALSE;
    return gst_video_encoder_finish_frame(e, frame);
}

static void va_standin_class_init(gpointer klass, gpointer data)
{
    const VaStandinParams *params = data;
    GObjectClass *g = G_OBJECT_CLASS(klass);
    GstElementClass *e = GST_ELEMENT_CLASS(klass);
    GstVideoEncoderClass *v = GST_VIDEO_ENCODER_CLASS(klass);
    VaStandinClass *k = klass;
    k->h265 = params->h265;
    k->device_path = params->device_path;
    g->set_property = va_standin_set_property;
    g->get_property = va_standin_get_property;
    v->start = va_standin_start;
    v->stop = va_standin_stop;
    v->set_format = va_standin_set_format;
    v->handle_frame = va_standin_handle_frame;
    g_object_class_install_property(g, VP_B_FRAMES,
                                    g_param_spec_uint("b-frames", "b-frames",
                                                      "B frames between I/P", 0, 31, 0,
                                                      G_PARAM_READWRITE));
    g_object_class_install_property(g, VP_RATE_CONTROL,
                                    g_param_spec_int("rate-control", "rate-control",
                                                     "VA rate control", 0, 64, 0,
                                                     G_PARAM_READWRITE));
    g_object_class_install_property(
        g, VP_BITRATE,
        g_param_spec_uint("bitrate", "bitrate", "kbit/s", 0, G_MAXUINT, 0, G_PARAM_READWRITE));
    static const char *qp_names[] = {"qpi", "qpp", "qpb"};
    for (guint i = 0; i < 3; i++)
        g_object_class_install_property(
            g, VP_QPI + i,
            g_param_spec_uint(qp_names[i], qp_names[i], "qp", 0, 51, 26, G_PARAM_READWRITE));
    g_object_class_install_property(
        g, VP_DEVICE_PATH,
        g_param_spec_string("device-path", "device-path", "DRM node", NULL, G_PARAM_READABLE));
    GstCaps *sink = gst_caps_from_string("video/x-raw,format=NV12");
    GstCaps *src = gst_caps_from_string(params->h265 ? "video/x-h265" : "video/x-h264");
    gst_element_class_add_pad_template(
        e, gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS, sink));
    gst_element_class_add_pad_template(
        e, gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, src));
    gst_caps_unref(sink);
    gst_caps_unref(src);
    gst_element_class_set_static_metadata(e, "VA stand-in", "Codec/Encoder/Video/Hardware",
                                          "stand-in", "mainstream contributors");
}

static void va_standin_init(GTypeInstance *instance, gpointer klass)
{
    VaStandin *s = (VaStandin *)instance;
    (void)klass;
    s->qp[0] = s->qp[1] = s->qp[2] = 26;
}

/* One GType per factory: an element class keeps a pointer to its factory. */
static GType register_va_encoder(const char *factory, gboolean h265, const char *device_path)
{
    VaStandinParams *params = g_new0(VaStandinParams, 1);
    params->h265 = h265;
    params->device_path = device_path;
    GTypeInfo info = {
        .class_size = sizeof(VaStandinClass),
        .class_init = va_standin_class_init,
        .class_data = params,
        .instance_size = sizeof(VaStandin),
        .instance_init = va_standin_init,
    };
    gchar *tname = g_strdup_printf("VaStandin_%s", factory);
    GType t = g_type_register_static(GST_TYPE_VIDEO_ENCODER, tname, &info, 0);
    g_free(tname);
    CHECK(gst_element_register(NULL, factory, GST_RANK_NONE, t), factory);
    return t;
}

/* ---- passthrough stand-in for nvvideoconvert and vapostproc ---- */

static void passthrough_class_init(gpointer klass, gpointer data)
{
    GstElementClass *e = GST_ELEMENT_CLASS(klass);
    GstCaps *any = gst_caps_new_any();
    gst_element_class_add_pad_template(
        e, gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS, any));
    gst_element_class_add_pad_template(
        e, gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, any));
    gst_caps_unref(any);
    gst_element_class_set_static_metadata(e, data, "Filter/Converter/Video", "stand-in",
                                          "mainstream contributors");
    GST_BASE_TRANSFORM_CLASS(klass)->passthrough_on_same_caps = TRUE;
}

static void passthrough_init(GTypeInstance *instance, gpointer klass)
{
    (void)klass;
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(instance), TRUE);
}

static void register_passthrough(const char *factory)
{
    GTypeInfo info = {
        .class_size = sizeof(GstBaseTransformClass),
        .class_init = passthrough_class_init,
        .class_data = (gpointer)factory,
        .instance_size = sizeof(GstBaseTransform),
        .instance_init = passthrough_init,
    };
    gchar *tname = g_strdup_printf("Passthrough_%s", factory);
    GType t = g_type_register_static(GST_TYPE_BASE_TRANSFORM, tname, &info, 0);
    g_free(tname);
    CHECK(gst_element_register(NULL, factory, GST_RANK_NONE, t), factory);
}

/* A registered factory whose plugin cannot load: creation returns NULL
 * (linked with -Wl,--wrap for both creation calls). */
static const char *g_fail_make;
GstElement *__real_gst_element_factory_make(const gchar *factory, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factory, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factory, const gchar *name)
{
    if (g_fail_make && g_strcmp0(factory, g_fail_make) == 0)
        return NULL;
    return __real_gst_element_factory_make(factory, name);
}
GstElement *__real_gst_element_factory_create(GstElementFactory *factory, const gchar *name);
GstElement *__wrap_gst_element_factory_create(GstElementFactory *factory, const gchar *name);
GstElement *__wrap_gst_element_factory_create(GstElementFactory *factory, const gchar *name)
{
    if (g_fail_make &&
        g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), g_fail_make) == 0)
        return NULL;
    return __real_gst_element_factory_create(factory, name);
}

static void remove_feature(const char *name)
{
    GstRegistry *reg = gst_registry_get();
    GstPluginFeature *f = gst_registry_lookup_feature(reg, name);
    if (!f)
        return;
    gst_registry_remove_feature(reg, f);
    gst_object_unref(f);
}

/* No real VA factory or software encoder may take part. */
static void remove_host_encoders(void)
{
    GList *features = gst_registry_get_feature_list(gst_registry_get(), GST_TYPE_ELEMENT_FACTORY);
    for (GList *l = features; l; l = l->next) {
        const gchar *name = gst_plugin_feature_get_name(l->data);
        if (g_str_has_prefix(name, "va"))
            gst_registry_remove_feature(gst_registry_get(), l->data);
    }
    gst_plugin_feature_list_free(features);
    remove_feature("nvvideoconvert");
    remove_feature("x264enc");
    remove_feature("x265enc");
}

/* ---- helpers ---- */

static GstElement *inner_encoder(GstElement *pipe)
{
    GstElement *nvenc = gst_bin_get_by_name(GST_BIN(pipe), "nvenc");
    GstElement *inner = nvenc ? gst_bin_get_by_name(GST_BIN(nvenc), "enc") : NULL;
    if (nvenc)
        gst_object_unref(nvenc);
    return inner;
}

static const char *inner_factory(GstElement *inner)
{
    GstElementFactory *f = inner ? gst_element_get_factory(inner) : NULL;
    return f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : "";
}

static gboolean child_is_named(GstElement *pipe, const char *child, const char *factory)
{
    GstElement *nvenc = gst_bin_get_by_name(GST_BIN(pipe), "nvenc");
    GstElement *c = nvenc ? gst_bin_get_by_name(GST_BIN(nvenc), child) : NULL;
    gboolean ok = c && g_strcmp0(inner_factory(c), factory) == 0;
    if (c)
        gst_object_unref(c);
    if (nvenc)
        gst_object_unref(nvenc);
    return ok;
}

/* ---- tests ---- */

/* DS nvv4l2h26*enc output keeps the input timestamps at num-B-Frames=0. With B
 * frames every frame keeps its input running time. A flushing seek before
 * PLAYING restarts the stream on the same timeline. */
static void test_va_timeline(const char *factory, const char *want_inner, guint bframes,
                             gboolean seek)
{
    gchar *desc = g_strdup_printf("videotestsrc num-buffers=8 ! "
                                  "video/x-raw,format=NV12,width=176,height=144,framerate=25/1 ! "
                                  "%s name=nvenc num-B-Frames=%u iframeinterval=8 ! "
                                  "appsink name=out sync=false",
                                  factory, bframes);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "parse VA timeline pipeline");
    g_clear_error(&err);
    if (!pipe)
        return;
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    if (seek) {
        CHECK(gst_element_set_state(pipe, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE,
              "timeline PAUSED");
        CHECK(gst_element_get_state(pipe, NULL, NULL, 10 * GST_SECOND) == GST_STATE_CHANGE_SUCCESS,
              "timeline prerolls");
        CHECK(gst_element_seek_simple(pipe, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH, 0),
              "flushing seek to the start");
    }
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "timeline PLAYING");
    guint count = 0, in_order = 0, seen = 0;
    GstSample *sample;
    while ((sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 10 * GST_SECOND))) {
        GstBuffer *b = gst_sample_get_buffer(sample);
        const GstSegment *seg = gst_sample_get_segment(sample);
        GstClockTime want = gst_util_uint64_scale(count, GST_SECOND, 25);
        GstClockTime rt = gst_segment_to_running_time(seg, GST_FORMAT_TIME, GST_BUFFER_PTS(b));
        guint frame = (guint)gst_util_uint64_scale_round(rt, 25, GST_SECOND);
        CHECK(GST_CLOCK_TIME_IS_VALID(rt) && frame < 8 &&
                  rt == gst_util_uint64_scale(frame, GST_SECOND, 25),
              "every coded frame keeps an input running time");
        if (frame < 8)
            seen |= 1u << frame;
        in_order += GST_BUFFER_PTS(b) == want && GST_BUFFER_DTS(b) == want;
        count++;
        gst_sample_unref(sample);
    }
    /* num-buffers counts the frame flushed by the seek, so a seeking run codes
     * one frame fewer; either way frames 0.. are each coded once. */
    CHECK(count == (seek ? 7u : 8u) && seen == (1u << count) - 1, "each input frame is coded once");
    if (!bframes)
        CHECK(in_order == count, "without B frames the output PTS and DTS equal the input PTS");
    GstElement *inner = inner_encoder(pipe);
    CHECK(g_strcmp0(inner_factory(inner), want_inner) == 0, "the VA stand-in encodes");
    if (inner) {
        guint b = G_MAXUINT;
        g_object_get(inner, "b-frames", &b, NULL);
        CHECK(b == bframes, "num-B-Frames reaches the VA encoder");
        gst_object_unref(inner);
    }
    CHECK(child_is_named(pipe, "vapost", "vapostproc"), "vapostproc uploads to the VA encoder");
    CHECK(child_is_named(pipe, "nvc", "nvvideoconvert"), "nvvideoconvert takes NVMM input");
    printf("%s timeline: b=%u seek=%d coded=%u in_order=%u\n", factory, bframes, seek, count,
           in_order);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

/* control-rate (0 VBR, 1 CBR, 2 constantQP) selects the libva rate-control mode. */
static void test_va_rate_control(void)
{
    static const struct {
        guint control_rate;
        gint va_rc;
    } map[] = {{0, 0x4}, {1, 0x2}, {2, 0x10}};
    for (guint i = 0; i < G_N_ELEMENTS(map); i++) {
        GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
        g_object_set(e, "control-rate", map[i].control_rate, "constqp", "10:20:30", "bitrate",
                     3000000u, NULL);
        CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
        GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "enc");
        CHECK(g_strcmp0(inner_factory(inner), "vah264enc") == 0, "VA stand-in in the chain");
        if (inner) {
            gint rc = -1;
            guint kbps = 0, qpi = 0, qpp = 0, qpb = 0;
            g_object_get(inner, "rate-control", &rc, "bitrate", &kbps, "qpi", &qpi, "qpp", &qpp,
                         "qpb", &qpb, NULL);
            CHECK(rc == map[i].va_rc, "control-rate selects the libva rate-control mode");
            CHECK(kbps == 3000, "bitrate reaches VA in kbit/s");
            if (map[i].control_rate == 2)
                CHECK(qpi == 10 && qpp == 20 && qpb == 30, "constqp I:P:B reaches qpi/qpp/qpb");
            else
                CHECK(qpi == 26 && qpp == 26 && qpb == 26, "outside constantQP the QPs stay");
            gst_object_unref(inner);
        }
        gst_element_set_state(e, GST_STATE_NULL);
        gst_object_unref(e);
    }
}

/* MAINSTREAM_DRM_DEVICE picks the VA factory by its device-path; empty means the default VA
 * factory. */
static void test_va_device_selection(const char *device, const char *want_inner)
{
    g_setenv("MAINSTREAM_DRM_DEVICE", device, TRUE);
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
    GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "enc");
    const char *name = inner_factory(inner);
    if (want_inner)
        CHECK(g_strcmp0(name, want_inner) == 0, "the device's VA factory encodes");
    else
        CHECK(!g_str_has_prefix(name, "va"), "no VA encoder is used");
    if (inner)
        gst_object_unref(inner);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
    g_unsetenv("MAINSTREAM_DRM_DEVICE");
}

/* One encode session: to EOS, or stopped in mid-stream after its first frames. */
static void run_session(GstElement *pipe, gboolean to_eos, const char *what)
{
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    GstBus *bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, what);
    guint count = 0;
    GstSample *sample;
    while ((to_eos || count < 3) &&
           (sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 10 * GST_SECOND))) {
        gst_sample_unref(sample);
        if (++count == 2)
            CHECK(g_atomic_int_get(&g_sessions_open) == 1,
                  "the previous session is closed once this one has coded a frame");
    }
    CHECK(to_eos ? (count == 5 && gst_app_sink_is_eos(GST_APP_SINK(sink))) : count == 3, what);
    gst_element_set_state(pipe, GST_STATE_READY);
    CHECK(g_atomic_int_get(&g_sessions_open) == 1, "a stopped session stays open for the next one");
    GstMessage *msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    CHECK(msg == NULL, "stopping posts no error");
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_object_unref(sink);
}

static GstElement *session_pipeline(const char *factory, gboolean to_eos)
{
    gchar *desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                                  "video/x-raw,format=NV12,width=176,height=144,framerate=25/1 ! "
                                  "%s name=nvenc ! appsink name=out sync=false max-buffers=1",
                                  to_eos ? 5 : -1, factory);
    GstElement *pipe = gst_parse_launch(desc, NULL);
    g_free(desc);
    CHECK(pipe != NULL, "parse session pipeline");
    return pipe;
}

static void test_va_session_overlap(void)
{
    static const struct {
        const char *factory;
        gboolean to_eos;
    } runs[] = {{"nvv4l2h265enc", TRUE},
                {"nvv4l2h265enc", TRUE},
                {"nvv4l2h264enc", FALSE},
                {"nvv4l2h265enc", FALSE},
                {"nvv4l2h265enc", TRUE}};
    for (guint i = 0; i < G_N_ELEMENTS(runs); i++) {
        GstElement *pipe = session_pipeline(runs[i].factory, runs[i].to_eos);
        run_session(pipe, runs[i].to_eos, "sequential session");
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(pipe);
        CHECK(g_atomic_int_get(&g_sessions_open) == 1, "the session outlives its pipeline");
    }
    /* One element, stopped to READY and started again. */
    GstElement *pipe = session_pipeline("nvv4l2h265enc", TRUE);
    for (guint i = 0; i < 3; i++)
        run_session(pipe, TRUE, "restarted session");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    printf("session overlap: begun=%d open=%d lone first pictures=%d\n", g_sessions_begun,
           g_sessions_open, g_lone_first_pictures);
    CHECK(g_sessions_begun == (gint)G_N_ELEMENTS(runs) + 3, "one session a run");
    /* Only the process's first session has none before it to overlap. */
    CHECK(g_lone_first_pictures == 1, "every later session begins while the last one is open");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_unsetenv("MAINSTREAM_DRM_DEVICE");
    CHECK(gst_nv_v4l2_enc_register(NULL), "register nvv4l2h26*enc");
    remove_host_encoders();
    register_passthrough("nvvideoconvert");
    register_passthrough("vapostproc");
    register_va_encoder("vah264enc", FALSE, "/dev/dri/renderD128");
    register_va_encoder("varenderD129h264enc", FALSE, "/dev/dri/renderD129");
    /* H.265 has only a low-power VA encoder. */
    register_va_encoder("vah265lpenc", TRUE, "/dev/dri/renderD128");

    test_va_session_overlap(); /* first: it counts from the process's first session */
    test_va_timeline("nvv4l2h264enc", "vah264enc", 0, FALSE);
    test_va_timeline("nvv4l2h265enc", "vah265lpenc", 0, FALSE);
    test_va_timeline("nvv4l2h264enc", "vah264enc", 0, TRUE);
    test_va_timeline("nvv4l2h264enc", "vah264enc", 2, FALSE);
    test_va_rate_control();
    test_va_device_selection("/dev/dri/renderD129", "varenderD129h264enc");
    test_va_device_selection("/dev/dri/renderD128", "vah264enc");
    test_va_device_selection("/dev/dri/renderD200", NULL);
    /* A VA factory that cannot be created is passed over: the device's encoder
     * is not used, and a VA encoder that fails falls back off VA. */
    g_fail_make = "varenderD129h264enc";
    test_va_device_selection("/dev/dri/renderD129", NULL);
    g_fail_make = "vah264enc";
    test_va_device_selection("", NULL);
    g_fail_make = NULL;
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2enc_va_standin: all checks passed\n");
    return 0;
}
