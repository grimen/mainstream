/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Backend selection and failure handling of nvv4l2h264enc / nvv4l2h26xenc on
 * the host (no VA device). The encoder library boundary (x264enc) is replaced
 * by stand-in factories that fail in a chosen way. Every assertion follows the
 * element contract: the encoders always negotiate byte-stream/au coded caps,
 * a backend that cannot be built falls back to another one, a child that
 * fails NULL->READY fails the bin's state change, nvv4l2h26xenc with no
 * downstream preference produces H.264, and invalid GObject property ids are
 * reported with a warning.
 */
#include <stdio.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/gst.h>

#include "gstnvv4l2enc.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- log capture ---- */

static guint g_warnings;
static guint g_criticals;
static GString *g_last_log;

static void log_handler(const gchar *domain, GLogLevelFlags level, const gchar *msg, gpointer data)
{
    (void)domain;
    (void)data;
    if (level & G_LOG_LEVEL_CRITICAL)
        g_criticals++;
    else if (level & G_LOG_LEVEL_WARNING)
        g_warnings++;
    g_string_assign(g_last_log, msg);
}

static void log_reset(void)
{
    g_warnings = 0;
    g_criticals = 0;
    g_string_truncate(g_last_log, 0);
}

/* ---- stand-in encoder factory ---- */

typedef enum {
    STANDIN_AUDIO_SINK,  /* sink pad only accepts audio: raw video cannot link */
    STANDIN_FAIL_READY,  /* NULL->READY returns FAILURE */
    STANDIN_SRC_RENAMED, /* src pad is called "out", not "src" */
    STANDIN_PROPS,       /* passthrough with rate-control and profile properties */
} StandinMode;

static StandinMode g_mode;

typedef struct {
    GstElement parent;
    GstPad *sinkpad;
    GstPad *srcpad;
    gint rate_control;
    gchar *profile;
    guint qp[3]; /* qpi, qpp, qpb */
} Standin;

typedef struct {
    GstElementClass parent_class;
} StandinClass;

GType standin_get_type(void);
G_DEFINE_TYPE(Standin, standin, GST_TYPE_ELEMENT)

enum { SP_0, SP_RATE_CONTROL, SP_PROFILE, SP_QPI, SP_QPP, SP_QPB };

static void standin_set_property(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    Standin *s = (Standin *)o;
    if (id == SP_RATE_CONTROL)
        s->rate_control = g_value_get_int(v);
    else if (id == SP_PROFILE) {
        g_free(s->profile);
        s->profile = g_value_dup_string(v);
    }
    else if (id >= SP_QPI && id <= SP_QPB)
        s->qp[id - SP_QPI] = g_value_get_uint(v);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}

static void standin_get_property(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    Standin *s = (Standin *)o;
    if (id == SP_RATE_CONTROL)
        g_value_set_int(v, s->rate_control);
    else if (id == SP_PROFILE)
        g_value_set_string(v, s->profile);
    else if (id >= SP_QPI && id <= SP_QPB)
        g_value_set_uint(v, s->qp[id - SP_QPI]);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}

static void standin_finalize(GObject *o)
{
    g_free(((Standin *)o)->profile);
    G_OBJECT_CLASS(standin_parent_class)->finalize(o);
}

static GstStateChangeReturn standin_change_state(GstElement *e, GstStateChange t)
{
    if (t == GST_STATE_CHANGE_NULL_TO_READY && g_mode == STANDIN_FAIL_READY)
        return GST_STATE_CHANGE_FAILURE;
    return GST_ELEMENT_CLASS(standin_parent_class)->change_state(e, t);
}

static GstFlowReturn standin_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)pad;
    return gst_pad_push(((Standin *)parent)->srcpad, buf);
}

static void standin_class_init(StandinClass *k)
{
    GObjectClass *g = G_OBJECT_CLASS(k);
    GstElementClass *e = GST_ELEMENT_CLASS(k);
    g->set_property = standin_set_property;
    g->get_property = standin_get_property;
    g->finalize = standin_finalize;
    e->change_state = standin_change_state;
    g_object_class_install_property(
        g, SP_RATE_CONTROL,
        g_param_spec_int("rate-control", "rate-control", "rc", -1, 64, -1, G_PARAM_READWRITE));
    g_object_class_install_property(
        g, SP_PROFILE,
        g_param_spec_string("profile", "profile", "profile", NULL, G_PARAM_READWRITE));
    /* gst-plugin-va encoders: one constant QP per frame type. */
    static const char *qp_names[] = {"qpi", "qpp", "qpb"};
    for (guint i = 0; i < 3; i++)
        g_object_class_install_property(
            g, SP_QPI + i,
            g_param_spec_uint(qp_names[i], qp_names[i], "qp", 0, 51, 26, G_PARAM_READWRITE));
    gst_element_class_set_static_metadata(e, "stand-in", "Codec/Encoder/Video", "stand-in",
                                          "mainstream contributors");
}

static void standin_init(Standin *s)
{
    GstCaps *sink_caps = gst_caps_from_string(g_mode == STANDIN_AUDIO_SINK ? "audio/x-raw" : "ANY");
    GstPadTemplate *st = gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS, sink_caps);
    GstCaps *any = gst_caps_new_any();
    GstPadTemplate *rt = gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, any);
    s->rate_control = -1;
    s->qp[0] = s->qp[1] = s->qp[2] = 26;
    s->sinkpad = gst_pad_new_from_template(st, "sink");
    s->srcpad = gst_pad_new_from_template(rt, g_mode == STANDIN_SRC_RENAMED ? "out" : "src");
    gst_pad_set_chain_function(s->sinkpad, standin_chain);
    gst_element_add_pad(GST_ELEMENT(s), s->sinkpad);
    gst_element_add_pad(GST_ELEMENT(s), s->srcpad);
    gst_object_unref(st);
    gst_object_unref(rt);
    gst_caps_unref(sink_caps);
    gst_caps_unref(any);
}

/* gst_element_factory_make() of the named factory returns NULL (linked with
 * -Wl,--wrap=gst_element_factory_make): the plugin of a registered factory
 * can no longer be loaded. */
static const char *g_fail_make;
GstElement *__real_gst_element_factory_make(const gchar *factory, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factory, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factory, const gchar *name)
{
    if (g_fail_make && g_strcmp0(factory, g_fail_make) == 0)
        return NULL;
    return __real_gst_element_factory_make(factory, name);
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

/* This test covers the software and dummy backends. A VA device on the host
 * would win the backend choice, so its encoders leave the registry. */
static void remove_va_encoders(void)
{
    GList *features = gst_registry_get_feature_list(gst_registry_get(), GST_TYPE_ELEMENT_FACTORY);
    for (GList *l = features; l; l = l->next) {
        const gchar *name = gst_plugin_feature_get_name(l->data);
        if (g_str_has_prefix(name, "va") && g_str_has_suffix(name, "enc"))
            gst_registry_remove_feature(gst_registry_get(), l->data);
    }
    gst_plugin_feature_list_free(features);
}

/* x264enc is replaced once by the stand-in; g_mode picks its behaviour per test.
 * (The element class keeps a pointer to its factory, so the factory must stay.) */
static void use_standin(void)
{
    static gboolean registered;
    if (registered)
        return;
    remove_feature("x264enc");
    CHECK(gst_element_register(NULL, "x264enc", GST_RANK_PRIMARY + 10, standin_get_type()),
          "register stand-in");
    registered = TRUE;
}

/* ---- helpers ---- */

typedef struct {
    guint count;
    GstCaps *caps;
} Out;

static GstElement *pipeline(const char *enc, const char *filter)
{
    gchar *desc = g_strdup_printf(
        "videotestsrc num-buffers=3 ! video/x-raw,format=NV12,width=64,height=48,framerate=25/1 "
        "! %s name=enc %s! appsink name=out sync=false",
        enc, filter);
    GError *err = NULL;
    GstElement *p = gst_parse_launch(desc, &err);
    CHECK(p && !err, desc);
    g_clear_error(&err);
    g_free(desc);
    return p;
}

static void drain(GstElement *p, Out *o)
{
    memset(o, 0, sizeof(*o));
    GstElement *sink = gst_bin_get_by_name(GST_BIN(p), "out");
    CHECK(gst_element_set_state(p, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    GstSample *s;
    while ((s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 10 * GST_SECOND))) {
        if (!o->caps)
            o->caps = gst_caps_copy(gst_sample_get_caps(s));
        o->count++;
        gst_sample_unref(s);
    }
    CHECK(gst_app_sink_is_eos(GST_APP_SINK(sink)), "EOS reaches the sink");
    gst_object_unref(sink);
}

static gboolean coded(const Out *o, const char *mime)
{
    const GstStructure *st = o->caps ? gst_caps_get_structure(o->caps, 0) : NULL;
    return st && gst_structure_has_name(st, mime) &&
           g_strcmp0(gst_structure_get_string(st, "stream-format"), "byte-stream") == 0 &&
           g_strcmp0(gst_structure_get_string(st, "alignment"), "au") == 0;
}

static void out_clear(Out *o)
{
    if (o->caps)
        gst_caps_unref(o->caps);
    o->caps = NULL;
}

static gboolean inner_is(GstElement *enc, GType type)
{
    GstElement *inner = gst_bin_get_by_name(GST_BIN(enc), "enc");
    gboolean is = inner && G_TYPE_CHECK_INSTANCE_TYPE(inner, type);
    if (inner)
        gst_object_unref(inner);
    return is;
}

/* Run nvv4l2h264enc over three frames and require a coded H.264 byte-stream. */
static void expect_coded_h264(const char *label)
{
    GstElement *p = pipeline("nvv4l2h264enc", "");
    if (!p)
        return;
    Out o;
    drain(p, &o);
    CHECK(o.count == 3, label);
    CHECK(coded(&o, "video/x-h264"), label);
    GstElement *enc = gst_bin_get_by_name(GST_BIN(p), "enc");
    CHECK(!inner_is(enc, standin_get_type()), "a broken backend is not left in the chain");
    gst_object_unref(enc);
    out_clear(&o);
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(p);
}

/* ---- tests ---- */

static void test_invalid_property_id_warns(void)
{
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "bitrate");
    /* The class that installed the property dispatches it. */
    GObjectClass *k = g_type_class_peek(ps->owner_type);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    g_value_set_uint(&v, 7);
    log_reset();
    k->set_property(G_OBJECT(e), 9999, &v, ps);
    CHECK(g_warnings == 1, "set_property with an invalid id warns");
    CHECK(strstr(g_last_log->str, "invalid") != NULL, "warning names the invalid property id");
    guint before = 0;
    g_object_get(e, "bitrate", &before, NULL);
    CHECK(before == 4000000u, "invalid id does not change bitrate");
    log_reset();
    k->get_property(G_OBJECT(e), 9999, &v, ps);
    CHECK(g_warnings == 1, "get_property with an invalid id warns");
    CHECK(g_value_get_uint(&v) == 7, "invalid id leaves the value untouched");
    g_value_unset(&v);
    gst_object_unref(e);
}

/* nvv4l2h26xenc taken to READY with nothing linked has no downstream preference: H.264. */
static void test_h26x_unlinked_defaults_to_h264(void)
{
    GstElement *p = gst_pipeline_new(NULL);
    GstElement *src = gst_parse_bin_from_description(
        "videotestsrc num-buffers=3 ! video/x-raw,format=NV12,width=64,height=48,framerate=25/1",
        TRUE, NULL);
    GstElement *enc = gst_element_factory_make("nvv4l2h26xenc", "enc");
    gst_bin_add_many(GST_BIN(p), src, enc, NULL);
    CHECK(gst_element_link(src, enc), "link source");
    CHECK(gst_element_set_state(p, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY unlinked");
    /* Before streaming, the src pad still offers either coded format to a new peer. */
    GstPad *esrc = gst_element_get_static_pad(enc, "src");
    GstCaps *h265 = gst_caps_from_string("video/x-h265");
    GstCaps *offered = gst_pad_query_caps(esrc, h265);
    CHECK(gst_caps_can_intersect(offered, h265), "h26x in READY offers H.265 to a new peer");
    gst_caps_unref(offered);
    gst_caps_unref(h265);
    gst_object_unref(esrc);
    GstElement *sink = gst_element_factory_make("appsink", "out");
    g_object_set(sink, "sync", FALSE, NULL);
    gst_bin_add(GST_BIN(p), sink);
    CHECK(gst_element_link(enc, sink), "link appsink after READY");
    Out o;
    drain(p, &o);
    CHECK(o.count == 3, "h26x unlinked: all frames encoded");
    CHECK(coded(&o, "video/x-h264"), "h26x unlinked at READY produces H.264");
    out_clear(&o);
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(p);
}

static gboolean answer_caps_without_result(GstPad *pad, GstObject *parent, GstQuery *q)
{
    (void)pad;
    (void)parent;
    (void)q;
    return TRUE;
}

/* Counts criticals other than the one gst_pad_query_caps() itself raises
 * for an answer without caps. */
static void count_later_criticals(const gchar *d, GLogLevelFlags l, const gchar *m, gpointer u)
{
    (void)d;
    (void)l;
    if (!strstr(m, "gst_mini_object_ref"))
        (*(guint *)u)++;
}

/* A downstream peer that answers the caps query without caps gives no codec
 * preference: h26x picks H.264, as with no peer at all. */
static void test_h26x_peer_without_caps_answer(void)
{
    GstElement *enc = gst_element_factory_make("nvv4l2h26xenc", NULL);
    GstPad *src = gst_element_get_static_pad(enc, "src");
    GstPad *peer = gst_pad_new("peer", GST_PAD_SINK);
    gst_pad_set_query_function(peer, answer_caps_without_result);
    CHECK(gst_pad_link_full(src, peer, GST_PAD_LINK_CHECK_NOTHING) == GST_PAD_LINK_OK, "link peer");
    guint later = 0;
    guint h = g_log_set_handler("GStreamer", G_LOG_LEVEL_CRITICAL, count_later_criticals, &later);
    CHECK(gst_element_set_state(enc, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "READY with a peer that returns no caps");
    g_log_remove_handler("GStreamer", h);
    CHECK(later == 0, "the missing caps are not used");
    GstElement *inner = gst_bin_get_by_name(GST_BIN(enc), "enc");
    GstElementFactory *f = inner ? gst_element_get_factory(inner) : NULL;
    CHECK(f && strcmp(GST_OBJECT_NAME(f), "x264enc") == 0, "no caps answer: H.264 encoder");
    if (inner)
        gst_object_unref(inner);
    gst_element_set_state(enc, GST_STATE_NULL);
    gst_pad_unlink(src, peer);
    gst_object_unref(peer);
    gst_object_unref(src);
    gst_object_unref(enc);
}

static gint speed_preset_for(gboolean raw, gint level)
{
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    if (raw) {
        /* Past GObject's enum validation, as a direct class call delivers it. */
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "preset-level");
        GObjectClass *k = g_type_class_peek(ps->owner_type);
        GValue v = G_VALUE_INIT;
        g_value_init(&v, ps->value_type);
        g_value_set_enum(&v, level);
        k->set_property(G_OBJECT(e), ps->param_id, &v, ps);
        g_value_unset(&v);
    }
    else
        g_object_set(e, "preset-level", level, NULL);
    gint sp = -1;
    if (gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE) {
        GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "enc");
        if (inner && g_object_class_find_property(G_OBJECT_GET_CLASS(inner), "speed-preset"))
            g_object_get(inner, "speed-preset", &sp, NULL);
        if (inner)
            gst_object_unref(inner);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
    return sp;
}

/* A preset-level outside GstV4L2VideoEncHwPreset selects the default preset
 * (UltraFastPreset, 1). */
static void test_out_of_range_preset_level(void)
{
    GstElementFactory *f = gst_element_factory_find("x264enc");
    if (!f) {
        printf("note: no x264enc; out-of-range preset-level not exercised\n");
        return;
    }
    gst_object_unref(f);
    gint def = speed_preset_for(FALSE, 1);
    CHECK(def >= 0, "x264enc backend has a speed preset");
    CHECK(speed_preset_for(TRUE, 9) == def, "unknown preset-level maps like UltraFastPreset");
}

static void test_backend_link_failure_falls_back(void)
{
    g_mode = STANDIN_AUDIO_SINK;
    use_standin();
    expect_coded_h264("encoder that cannot take raw video: fallback still encodes");
}

static void test_backend_without_src_pad_falls_back(void)
{
    /* "src" is the GStreamer name of an encoder's always output pad. */
    g_mode = STANDIN_SRC_RENAMED;
    use_standin();
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
    g_object_set(e, "force-idr", TRUE, "force-intra", TRUE, NULL);
    gboolean idr = FALSE;
    g_object_get(e, "force-idr", &idr, NULL);
    CHECK(idr, "force-idr is stored without a src pad to send it from");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_backend_failing_ready_fails_bin(void)
{
    g_mode = STANDIN_FAIL_READY;
    use_standin();
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "a child failing NULL->READY fails the encoder");
    CHECK(GST_BIN_NUMCHILDREN(e) == 0, "failed NULL->READY leaves no children behind");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_backend_uninstantiable_falls_back(void)
{
    g_mode = STANDIN_PROPS;
    use_standin();
    g_fail_make = "x264enc";
    expect_coded_h264("encoder factory that cannot create: fallback still encodes");
    g_fail_make = NULL;
}

static void test_backend_props_mapping(void)
{
    g_mode = STANDIN_PROPS;
    use_standin();
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    g_object_set(e, "Profile", 2, "control-rate", 0, NULL);
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
    GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "enc");
    CHECK(inner && G_TYPE_CHECK_INSTANCE_TYPE(inner, standin_get_type()), "stand-in in chain");
    if (inner) {
        gchar *profile = NULL;
        gint vbr = -1, cbr = -1;
        g_object_get(inner, "profile", &profile, "rate-control", &vbr, NULL);
        CHECK(g_strcmp0(profile, "main") == 0, "Profile=2 selects H.264 Main on the backend");
        g_free(profile);
        g_object_set(e, "Profile", 4, "control-rate", 1, NULL);
        g_object_get(inner, "profile", &profile, "rate-control", &cbr, NULL);
        CHECK(g_strcmp0(profile, "high") == 0, "Profile=4 selects H.264 High on the backend");
        g_free(profile);
        g_object_set(e, "Profile", 0, NULL);
        g_object_get(inner, "profile", &profile, NULL);
        CHECK(g_strcmp0(profile, "baseline") == 0, "Profile=0 selects Baseline on the backend");
        g_free(profile);
        g_object_set(inner, "profile", "none", NULL);
        g_object_set(e, "Profile", 7, NULL);
        g_object_get(inner, "profile", &profile, NULL);
        CHECK(g_strcmp0(profile, "none") == 0, "High444 has no backend profile name: unchanged");
        g_free(profile);
        CHECK(vbr >= 0 && cbr >= 0 && vbr != cbr, "VBR and CBR select different rate modes");
        gst_object_unref(inner);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

/* constqp "I:P:B" (DeepStream: constant QP values for I, P and B frames) reaches a backend
 * that takes one QP per frame type; outside constantQP mode, or with an invalid string, the
 * backend QPs are left alone. */
static void test_backend_constqp_per_frame_type(void)
{
    g_mode = STANDIN_PROPS;
    use_standin();
    static const struct {
        gint control_rate;
        const char *constqp;
        guint i, p, b;
    } cases[] = {
        {2, "20:25:30", 20, 25, 30}, {2, "33", 33, 33, 33}, /* missing fields repeat the previous
                                                               one */
        {2, "18:22", 18, 22, 22},    {2, "0:25:30", 26, 26, 26}, /* QP 0 is outside 1..51: not
                                                                    constant QP */
        {2, "x", 26, 26, 26},        {2, NULL, 26, 26, 26},      {1, "20:25:30", 26, 26, 26},
    };
    for (guint c = 0; c < G_N_ELEMENTS(cases); c++) {
        GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
        g_object_set(e, "control-rate", cases[c].control_rate, "constqp", cases[c].constqp, NULL);
        CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "READY");
        GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "enc");
        guint qi = 0, qp = 0, qb = 0;
        if (inner) {
            g_object_get(inner, "qpi", &qi, "qpp", &qp, "qpb", &qb, NULL);
            gst_object_unref(inner);
        }
        if (qi != cases[c].i || qp != cases[c].p || qb != cases[c].b) {
            fprintf(stderr,
                    "FAIL constqp '%s' control-rate %d: qpi/qpp/qpb %u/%u/%u, want "
                    "%u/%u/%u\n",
                    cases[c].constqp ? cases[c].constqp : "(null)", cases[c].control_rate, qi, qp,
                    qb, cases[c].i, cases[c].p, cases[c].b);
            g_fail++;
        }
        gst_element_set_state(e, GST_STATE_NULL);
        gst_object_unref(e);
    }
}

static void test_child_name_clash(void)
{
    g_mode = STANDIN_PROPS;
    use_standin();
    /* An application child already called "enc": the backend cannot be added. */
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    gst_bin_add(GST_BIN(e), gst_element_factory_make("identity", "enc"));
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "name clash on the backend: fallback reaches READY");
    CHECK(!inner_is(e, standin_get_type()), "the clashing backend is not used");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);

    /* "outcaps" taken as well: no backend can be built, NULL->READY fails. */
    e = gst_element_factory_make("nvv4l2h264enc", NULL);
    gst_bin_add(GST_BIN(e), gst_element_factory_make("identity", "enc"));
    gst_bin_add(GST_BIN(e), gst_element_factory_make("identity", "outcaps"));
    CHECK(gst_element_set_state(e, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "no buildable backend fails NULL->READY");
    CHECK(GST_BIN_NUMCHILDREN(e) == 2, "only the application's children remain");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

/* Without capsfilter neither the software nor the fallback chain can be built. */
static void test_no_capsfilter_fails_ready(void)
{
    g_mode = STANDIN_PROPS;
    use_standin();
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    g_fail_make = "capsfilter";
    CHECK(gst_element_set_state(e, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "no capsfilter: NULL->READY fails");
    g_fail_make = NULL;
    CHECK(GST_BIN_NUMCHILDREN(e) == 0, "no children left after the failure");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

/* ---- dummy byte-stream path driven pad by pad ---- */

typedef struct {
    GstCaps *caps;
    guint buffers;
} Sunk;

static GstFlowReturn sunk_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)parent;
    Sunk *s = g_object_get_data(G_OBJECT(pad), "sunk");
    s->buffers++;
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

static gboolean sunk_event(GstPad *pad, GstObject *parent, GstEvent *ev)
{
    (void)parent;
    Sunk *s = g_object_get_data(G_OBJECT(pad), "sunk");
    if (GST_EVENT_TYPE(ev) == GST_EVENT_CAPS) {
        GstCaps *c = NULL;
        gst_event_parse_caps(ev, &c);
        gst_caps_replace(&s->caps, c);
    }
    gst_event_unref(ev);
    return TRUE;
}

static void caps_wh_fps(GstCaps *c, gint *w, gint *h, gint *fn, gint *fd)
{
    const GstStructure *st = c ? gst_caps_get_structure(c, 0) : NULL;
    *w = *h = *fn = *fd = 0;
    if (!st)
        return;
    gst_structure_get_int(st, "width", w);
    gst_structure_get_int(st, "height", h);
    gst_structure_get_fraction(st, "framerate", fn, fd);
}

/* With caps == NULL a buffer is pushed before any caps event. */
static void run_dummy(GstCaps *caps, Sunk *sunk)
{
    GstElement *e = gst_element_factory_make("nvv4l2h264enc", NULL);
    GstPad *src = gst_pad_new("testsrc", GST_PAD_SRC);
    GstPad *sink = gst_pad_new("testsink", GST_PAD_SINK);
    memset(sunk, 0, sizeof(*sunk));
    g_object_set_data(G_OBJECT(sink), "sunk", sunk);
    gst_pad_set_chain_function(sink, sunk_chain);
    gst_pad_set_event_function(sink, sunk_event);
    GstPad *esink = gst_element_get_static_pad(e, "sink");
    GstPad *esrc = gst_element_get_static_pad(e, "src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    CHECK(gst_pad_link(src, esink) == GST_PAD_LINK_OK, "link test src");
    CHECK(gst_pad_link(esrc, sink) == GST_PAD_LINK_OK, "link test sink");
    gst_pad_set_active(src, TRUE);
    gst_pad_set_active(sink, TRUE);
    gst_pad_push_event(src, gst_event_new_stream_start("s"));
    if (caps)
        CHECK(gst_pad_push_event(src, gst_event_new_caps(caps)), "caps accepted");
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(src, gst_event_new_segment(&seg));
    GstBuffer *b = gst_buffer_new_allocate(NULL, 64, NULL);
    GST_BUFFER_PTS(b) = 0;
    CHECK(gst_pad_push(src, b) == GST_FLOW_OK, "buffer flows");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_set_active(src, FALSE);
    gst_pad_set_active(sink, FALSE);
    gst_object_unref(esink);
    gst_object_unref(esrc);
    gst_object_unref(src);
    gst_object_unref(sink);
    gst_object_unref(e);
}

static void test_dummy_buffer_before_caps(void)
{
    Sunk s;
    run_dummy(NULL, &s);
    gint w, h, fn, fd;
    caps_wh_fps(s.caps, &w, &h, &fn, &fd);
    CHECK(s.buffers == 1, "buffer before caps is still encoded");
    CHECK(s.caps && gst_structure_has_name(gst_caps_get_structure(s.caps, 0), "video/x-h264"),
          "coded caps set before the first output buffer");
    CHECK(w > 0 && h > 0 && fn > 0 && fd > 0, "coded caps carry a positive size and rate");
    gst_caps_replace(&s.caps, NULL);
}

static void test_dummy_unsizable_caps(void)
{
    /* Accepted by the sink template but too large for any frame layout. */
    GstCaps *c = gst_caps_from_string("video/x-raw,format=NV12,width=2147483647,"
                                      "height=2147483647,framerate=0/1");
    Sunk s;
    run_dummy(c, &s);
    gst_caps_unref(c);
    gint w, h, fn, fd;
    caps_wh_fps(s.caps, &w, &h, &fn, &fd);
    CHECK(s.buffers == 1, "unsizable caps: buffer still encoded");
    CHECK(s.caps && gst_structure_has_name(gst_caps_get_structure(s.caps, 0), "video/x-h264") &&
              w > 0 && h > 0 && fn > 0 && fd > 0,
          "unsizable caps: coded caps with a positive size and rate");
    gst_caps_replace(&s.caps, NULL);
}

#define RUN(t)                                                                                     \
    do {                                                                                           \
        fprintf(stderr, "-- %s\n", #t);                                                            \
        t();                                                                                       \
    } while (0)

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_last_log = g_string_new(NULL);
    g_log_set_default_handler(log_handler, NULL);
    g_log_set_handler("GLib-GObject", G_LOG_LEVEL_MASK, log_handler, NULL);
    g_log_set_handler("GStreamer", G_LOG_LEVEL_MASK, log_handler, NULL);
    g_log_set_always_fatal(G_LOG_FATAL_MASK);
    CHECK(gst_nv_v4l2_enc_register(NULL), "register");
    /* nvvideoconvert is not part of this host chain. */
    remove_feature("nvvideoconvert");
    remove_va_encoders();
    RUN(test_invalid_property_id_warns);
    {
        GstElement *enc = gst_element_factory_make("nvv4l2h264enc", NULL);
        CHECK(enc != NULL, "make nvv4l2h264enc for gpu-id/qp-range");
        if (enc) {
            guint gpu_id = 99;
            gchar *qp_range = NULL;
            g_object_set(enc, "gpu-id", 1u, "qp-range", "10,30:10,30:10,30", NULL);
            g_object_get(enc, "gpu-id", &gpu_id, "qp-range", &qp_range, NULL);
            CHECK(gpu_id == 1u, "gpu-id roundtrip");
            CHECK(g_strcmp0(qp_range, "10,30:10,30:10,30") == 0, "qp-range roundtrip");
            g_free(qp_range);
            gst_object_unref(enc);
        }
    }
    RUN(test_h26x_unlinked_defaults_to_h264);
    RUN(test_out_of_range_preset_level);
    RUN(test_h26x_peer_without_caps_answer);
    RUN(test_backend_link_failure_falls_back);
    RUN(test_backend_without_src_pad_falls_back);
    RUN(test_backend_failing_ready_fails_bin);
    RUN(test_backend_uninstantiable_falls_back);
    RUN(test_backend_props_mapping);
    RUN(test_backend_constqp_per_frame_type);
    RUN(test_child_name_clash);
    RUN(test_no_capsfilter_fails_ready);
    /* Dummy path: no x264enc / x265enc at all. */
    remove_feature("x264enc");
    remove_feature("x265enc");
    RUN(test_dummy_buffer_before_caps);
    RUN(test_dummy_unsizable_caps);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2enc_backend: all checks passed\n");
    return 0;
}
