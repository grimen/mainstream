/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * NvDsYamlParser against the YAML configs shipped with the upstream sample
 * apps (src/apps/sample_apps/, Apache-2.0) and the contract in the frozen
 * includes/nvds_yml_parser.h:
 *   - a group's keys are set as properties on the element; the sample
 *     YAMLs write boolean properties as 0/1 (dstest3 `sink: qos: 0`,
 *     dstest4 `sink: sync: 1`), and the apps abort on
 *     NVDS_YAML_PARSER_ERROR, so 0/1 must set the boolean
 *   - nvds_parse_source_list: "A key "list" is present in the group which
 *     contains semicolon separated uri(s)" (dstest3 `list: uri;`)
 *   - nvds_parse_codec_status: "codec type and enable status of encoder"
 *     (dsserver `encoder: {codec: 1, enable: 0}`; deepstream-server builds
 *     the encoder branch iff codec_status.enable)
 *   - nvds_parse_nvdsanalytics: nvdsanalytics' property is "config-file"
 *     (gst-nvdsanalytics/gstnvdsanalytics.cpp); the dsserver analytics group
 *     writes `config-file:`
 *   - element properties of any GObject type the element declares
 *     (gint64, GstCaps, flags, enum by nick) are set from the YAML scalar.
 */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "nvds_yml_parser.h"

#ifndef SAMPLE_APPS_DIR
#error "SAMPLE_APPS_DIR must point at src/apps/sample_apps"
#endif

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gchar *sample(const char *rel)
{
    return g_build_filename(SAMPLE_APPS_DIR, rel, NULL);
}

/* Minimal element exposing only nvdsanalytics' "config-file" string
 * property (name and type from the Apache gstnvdsanalytics.cpp). */
typedef struct {
    GstElement parent;
    gchar *config_file;
} TestAnalytics;
typedef struct {
    GstElementClass parent_class;
} TestAnalyticsClass;
GType test_analytics_get_type(void);
G_DEFINE_TYPE(TestAnalytics, test_analytics, GST_TYPE_ELEMENT)

static void ta_set(GObject *o, guint id, const GValue *v, GParamSpec *ps)
{
    TestAnalytics *self = (TestAnalytics *)o;
    if (id == 1) {
        g_free(self->config_file);
        self->config_file = g_value_dup_string(v);
    }
    else {
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, ps);
    }
}
static void ta_get(GObject *o, guint id, GValue *v, GParamSpec *ps)
{
    TestAnalytics *self = (TestAnalytics *)o;
    if (id == 1)
        g_value_set_string(v, self->config_file);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, ps);
}
static void ta_finalize(GObject *o)
{
    g_free(((TestAnalytics *)o)->config_file);
    G_OBJECT_CLASS(test_analytics_parent_class)->finalize(o);
}
static void test_analytics_class_init(TestAnalyticsClass *k)
{
    GObjectClass *oc = G_OBJECT_CLASS(k);
    oc->set_property = ta_set;
    oc->get_property = ta_get;
    oc->finalize = ta_finalize;
    g_object_class_install_property(
        oc, 1,
        g_param_spec_string("config-file", "config-file", "analytics config", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}
static void test_analytics_init(TestAnalytics *self)
{
    self->config_file = NULL;
}

static void write_file(const char *path, const char *body)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write yml");
    if (f) {
        fputs(body, f);
        fclose(f);
    }
}

static void test_sample_bool_sinks(void)
{
    /* dstest3: sink: qos: 0 */
    gchar *cfg = sample("deepstream-test3/dstest3_config.yml");
    GstElement *sink = gst_element_factory_make("fakesink", NULL);
    CHECK(sink != NULL, "fakesink");
    g_object_set(sink, "qos", TRUE, NULL);
    CHECK(nvds_parse_fake_sink(sink, cfg, "sink") == NVDS_YAML_PARSER_SUCCESS,
          "dstest3 sink (qos: 0) parses");
    gboolean qos = TRUE;
    g_object_get(sink, "qos", &qos, NULL);
    CHECK(qos == FALSE, "dstest3 qos: 0 -> FALSE");
    gst_object_unref(sink);
    g_free(cfg);

    /* dstest4: sink: sync: 1 */
    cfg = sample("deepstream-test4/dstest4_config.yml");
    sink = gst_element_factory_make("fakesink", NULL);
    g_object_set(sink, "sync", FALSE, NULL);
    CHECK(nvds_parse_fake_sink(sink, cfg, "sink") == NVDS_YAML_PARSER_SUCCESS,
          "dstest4 sink (sync: 1) parses");
    gboolean sync = FALSE;
    g_object_get(sink, "sync", &sync, NULL);
    CHECK(sync == TRUE, "dstest4 sync: 1 -> TRUE");
    gst_object_unref(sink);
    g_free(cfg);
}

static void test_sample_source_list(void)
{
    gchar *cfg = sample("deepstream-test3/dstest3_config.yml");
    GList *list = NULL;
    CHECK(nvds_parse_source_list(&list, cfg, "source-list") == NVDS_YAML_PARSER_SUCCESS,
          "dstest3 source-list");
    CHECK(g_list_length(list) == 1, "dstest3 source-list: one uri (trailing ';' adds none)");
    if (list)
        CHECK(strcmp((const char *)list->data,
                     "file:///opt/nvidia/deepstream/deepstream/samples/streams/"
                     "sample_1080p_h264.mp4") == 0,
              "dstest3 uri");
    g_list_free_full(list, g_free);
    g_free(cfg);
}

static void test_sample_server(void)
{
    gchar *cfg = sample("deepstream-server/dsserver_config.yml");
    NvDsYamlCodecStatus cs;
    memset(&cs, 0xff, sizeof cs);
    NvDsYamlParserStatus st = nvds_parse_codec_status(cfg, "encoder", &cs);
    CHECK(st != NVDS_YAML_PARSER_ERROR, "dsserver encoder parses");
    CHECK(cs.enable == FALSE, "dsserver encoder enable: 0 -> enable FALSE");
    CHECK(cs.codec_type == 1, "dsserver encoder codec: 1");
    CHECK(check_enable_status(cfg, "analytics") == FALSE, "dsserver analytics enable: 0");
    g_free(cfg);
}

static void test_source_list_many(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/list.yml", dir);
    write_file(path, "source-list:\n"
                     "  list: file:///a.mp4;rtsp://cam/1;file:///c.mp4\n"
                     "empty-list:\n"
                     "  list: \"\"\n");
    GList *list = NULL;
    CHECK(nvds_parse_source_list(&list, path, "source-list") == NVDS_YAML_PARSER_SUCCESS,
          "three uris");
    CHECK(g_list_length(list) == 3, "three uris: length");
    if (g_list_length(list) == 3) {
        CHECK(strcmp(g_list_nth_data(list, 0), "file:///a.mp4") == 0, "uri 0");
        CHECK(strcmp(g_list_nth_data(list, 1), "rtsp://cam/1") == 0, "uri 1");
        CHECK(strcmp(g_list_nth_data(list, 2), "file:///c.mp4") == 0, "uri 2");
    }
    g_list_free_full(list, g_free);

    list = NULL;
    CHECK(nvds_parse_source_list(&list, path, "empty-list") != NVDS_YAML_PARSER_ERROR,
          "empty list parses");
    CHECK(list == NULL, "empty list: no uris");
}

static void test_codec_status(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/codec.yml", dir);
    write_file(path, "h265-on:\n"
                     "  codec: 2\n"
                     "  enable: 1\n"
                     "h265-off:\n"
                     "  codec: 2\n"
                     "  enable: 0\n"
                     "h265-sw:\n"
                     "  codec: 2\n"
                     "  enc-type: 0\n");
    NvDsYamlCodecStatus cs;
    memset(&cs, 0, sizeof cs);
    CHECK(nvds_parse_codec_status(path, "h265-on", &cs) == NVDS_YAML_PARSER_SUCCESS, "h265-on");
    CHECK(cs.enable == TRUE && cs.codec_type == 2, "h265-on: enable, codec 2");

    memset(&cs, 0xff, sizeof cs);
    CHECK(nvds_parse_codec_status(path, "h265-off", &cs) != NVDS_YAML_PARSER_ERROR, "h265-off");
    CHECK(cs.enable == FALSE, "h265-off: enable FALSE");
    CHECK(cs.codec_type == 2, "h265-off: codec type still reported");

    /* No encoder group at all: nothing to enable. */
    memset(&cs, 0xff, sizeof cs);
    nvds_parse_codec_status(path, "no-such-encoder", &cs);
    CHECK(cs.enable == FALSE, "missing group: enable FALSE");

    /* enc-type (deepstream-app: 0 hw / 1 sw) is not the codec. */
    memset(&cs, 0, sizeof cs);
    CHECK(nvds_parse_codec_status(path, "h265-sw", &cs) == NVDS_YAML_PARSER_SUCCESS, "h265-sw");
    CHECK(cs.codec_type == 2, "enc-type does not override codec");
}

static void test_config_file_key(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/analytics.yml", dir);
    write_file(path, "analytics:\n"
                     "  enable: 1\n"
                     "  config-file: /etc/config_nvdsanalytics.txt\n");
    GstElement *an = g_object_new(test_analytics_get_type(), NULL);
    CHECK(nvds_parse_nvdsanalytics(an, path, "analytics") == NVDS_YAML_PARSER_SUCCESS,
          "analytics parses");
    gchar *v = NULL;
    g_object_get(an, "config-file", &v, NULL);
    CHECK(v && strcmp(v, "/etc/config_nvdsanalytics.txt") == 0, "analytics config-file set");
    g_free(v);
    gst_object_unref(an);
}

static void test_bool_forms(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/bool.yml", dir);
    write_file(path, "one:\n  sync: 1\n  qos: 1\n"
                     "zero:\n  sync: 0\n  qos: 0\n"
                     "words:\n  sync: true\n  qos: false\n"
                     "bad:\n  sync: maybe\n");
    GstElement *s = gst_element_factory_make("fakesink", NULL);
    gboolean sync, qos;

    g_object_set(s, "sync", FALSE, "qos", FALSE, NULL);
    CHECK(nvds_parse_fake_sink(s, path, "one") == NVDS_YAML_PARSER_SUCCESS, "bool 1");
    g_object_get(s, "sync", &sync, "qos", &qos, NULL);
    CHECK(sync && qos, "bool 1 -> TRUE");

    CHECK(nvds_parse_fake_sink(s, path, "zero") == NVDS_YAML_PARSER_SUCCESS, "bool 0");
    g_object_get(s, "sync", &sync, "qos", &qos, NULL);
    CHECK(!sync && !qos, "bool 0 -> FALSE");

    CHECK(nvds_parse_fake_sink(s, path, "words") == NVDS_YAML_PARSER_SUCCESS, "bool words");
    g_object_get(s, "sync", &sync, "qos", &qos, NULL);
    CHECK(sync && !qos, "true/false");

    CHECK(nvds_parse_fake_sink(s, path, "bad") == NVDS_YAML_PARSER_ERROR, "bad bool -> ERROR");
    gst_object_unref(s);
}

static void test_property_types(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/types.yml", dir);
    write_file(path, "sink:\n"
                     "  ts-offset: 5000\n"
                     "  max-lateness: 20000000\n"
                     "  state-error: ready-to-paused\n"
                     "caps:\n"
                     "  caps: video/x-raw,format=NV12,width=320\n"
                     "multifile:\n"
                     "  location: img_%04d.jpg\n"
                     "  caps: image/jpeg,framerate=30/1\n"
                     "  start-index: 3\n"
                     "rtsp:\n"
                     "  latency: 150\n"
                     "  protocols: 4\n"
                     "  buffer-mode: slave\n");

    /* gint64 + enum by nick on a core element */
    GstElement *s = gst_element_factory_make("fakesink", NULL);
    CHECK(nvds_parse_fake_sink(s, path, "sink") == NVDS_YAML_PARSER_SUCCESS, "fakesink types");
    gint64 ts = 0, ml = 0;
    gint se = 0;
    g_object_get(s, "ts-offset", &ts, "max-lateness", &ml, "state-error", &se, NULL);
    CHECK(ts == 5000, "gint64 ts-offset");
    CHECK(ml == 20000000, "gint64 max-lateness");
    GEnumClass *ec = g_type_class_ref(G_PARAM_SPEC_VALUE_TYPE(
        g_object_class_find_property(G_OBJECT_GET_CLASS(s), "state-error")));
    GEnumValue *ev = g_enum_get_value_by_nick(ec, "ready-to-paused");
    CHECK(ev && se == ev->value, "enum by nick");
    g_type_class_unref(ec);
    gst_object_unref(s);

    /* GstCaps on a core element (capsfilter): same property type as
     * multifilesrc "caps", which lives in gst-plugins-good. */
    GstElement *cf = gst_element_factory_make("capsfilter", NULL);
    CHECK(cf != NULL, "capsfilter");
    CHECK(nvds_parse_fake_sink(cf, path, "caps") == NVDS_YAML_PARSER_SUCCESS, "caps parses");
    GstCaps *caps = NULL;
    g_object_get(cf, "caps", &caps, NULL);
    GstCaps *want = gst_caps_from_string("video/x-raw,format=NV12,width=320");
    CHECK(caps && gst_caps_is_equal(caps, want), "GstCaps from string");
    if (caps)
        gst_caps_unref(caps);
    gst_caps_unref(want);
    gst_object_unref(cf);

    /* multifilesrc (gst-plugins-good; skipped when not installed) */
    GstElement *mf = gst_element_factory_make("multifilesrc", NULL);
    if (mf) {
        CHECK(nvds_parse_multifilesrc(mf, path, "multifile") == NVDS_YAML_PARSER_SUCCESS,
              "multifilesrc");
        caps = NULL;
        gint idx = 0;
        g_object_get(mf, "caps", &caps, "start-index", &idx, NULL);
        want = gst_caps_from_string("image/jpeg,framerate=30/1");
        CHECK(caps && gst_caps_is_equal(caps, want), "multifilesrc caps");
        CHECK(idx == 3, "multifilesrc start-index");
        if (caps)
            gst_caps_unref(caps);
        gst_caps_unref(want);
        gst_object_unref(mf);
    }
    else {
        printf("SKIP multifilesrc (plugin not installed)\n");
    }

    /* rtspsrc flags + enum nick (gst-plugins-good; skipped when absent) */
    GstElement *rt = gst_element_factory_make("rtspsrc", NULL);
    if (rt) {
        CHECK(nvds_parse_rtsp_source(rt, path, "rtsp") == NVDS_YAML_PARSER_SUCCESS, "rtspsrc");
        guint lat = 0, proto = 0;
        gint bm = 0;
        g_object_get(rt, "latency", &lat, "protocols", &proto, "buffer-mode", &bm, NULL);
        CHECK(lat == 150, "rtspsrc latency");
        CHECK(proto == 4, "rtspsrc protocols flags (tcp)");
        ec = g_type_class_ref(G_PARAM_SPEC_VALUE_TYPE(
            g_object_class_find_property(G_OBJECT_GET_CLASS(rt), "buffer-mode")));
        ev = g_enum_get_value_by_nick(ec, "slave");
        CHECK(ev && bm == ev->value, "rtspsrc buffer-mode nick");
        g_type_class_unref(ec);
        gst_object_unref(rt);
    }
    else {
        printf("SKIP rtspsrc (plugin not installed)\n");
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char dir[] = "/tmp/yml-parser-samples-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");

    test_sample_bool_sinks();
    test_sample_source_list();
    test_sample_server();
    test_source_list_many(dir);
    test_codec_status(dir);
    test_config_file_key(dir);
    test_bool_forms(dir);
    test_property_types(dir);

    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("yml_parser_samples: all checks passed\n");
    return 0;
}
