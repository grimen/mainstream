/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "nvds_yml_parser.h"

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/*
 * Stand-in element for the DeepStream elements the header names (nvinfer,
 * nvtracker, nvstreammux, ...), which are not all built on a CPU host. It
 * declares the documented path keys of those elements (config-file-path,
 * ll-config-file, ll-lib-file, model-engine-file) plus properties of the
 * kinds a YAML scalar must or must not reach.
 */
enum {
    P_0,
    P_CONFIG_FILE_PATH,
    P_LL_CONFIG_FILE,
    P_LL_LIB_FILE,
    P_MODEL_ENGINE_FILE,
    P_GPU_ID,
    P_BOUNDED,
    P_RATIO,
    P_READ_ONLY,
    P_CONSTRUCT_ONLY,
    P_OBJECT,
    P_POINTER,
    P_N
};
typedef struct {
    GstElement parent;
    gchar *str[P_MODEL_ENGINE_FILE + 1];
    guint gpu_id;
    gint bounded;
    gdouble ratio;
    gint construct_only;
    GstElement *object;
    gpointer pointer;
} TestProps;
typedef struct {
    GstElementClass parent_class;
} TestPropsClass;
GType test_props_get_type(void);
G_DEFINE_TYPE(TestProps, test_props, GST_TYPE_ELEMENT)

static void tp_set(GObject *o, guint id, const GValue *v, GParamSpec *ps)
{
    TestProps *self = (TestProps *)o;
    switch (id) {
        case P_CONFIG_FILE_PATH:
        case P_LL_CONFIG_FILE:
        case P_LL_LIB_FILE:
        case P_MODEL_ENGINE_FILE:
            g_free(self->str[id]);
            self->str[id] = g_value_dup_string(v);
            break;
        case P_GPU_ID:
            self->gpu_id = g_value_get_uint(v);
            break;
        case P_BOUNDED:
            self->bounded = g_value_get_int(v);
            break;
        case P_RATIO:
            self->ratio = g_value_get_double(v);
            break;
        case P_CONSTRUCT_ONLY:
            self->construct_only = g_value_get_int(v);
            break;
        case P_OBJECT:
            self->object = g_value_get_object(v);
            break;
        case P_POINTER:
            self->pointer = g_value_get_pointer(v);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, ps);
    }
}
static void tp_get(GObject *o, guint id, GValue *v, GParamSpec *ps)
{
    TestProps *self = (TestProps *)o;
    switch (id) {
        case P_CONFIG_FILE_PATH:
        case P_LL_CONFIG_FILE:
        case P_LL_LIB_FILE:
        case P_MODEL_ENGINE_FILE:
            g_value_set_string(v, self->str[id]);
            break;
        case P_GPU_ID:
            g_value_set_uint(v, self->gpu_id);
            break;
        case P_BOUNDED:
            g_value_set_int(v, self->bounded);
            break;
        case P_RATIO:
            g_value_set_double(v, self->ratio);
            break;
        case P_READ_ONLY:
            g_value_set_int(v, 42);
            break;
        case P_CONSTRUCT_ONLY:
            g_value_set_int(v, self->construct_only);
            break;
        case P_OBJECT:
            g_value_set_object(v, self->object);
            break;
        case P_POINTER:
            g_value_set_pointer(v, self->pointer);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, ps);
    }
}
static void tp_finalize(GObject *o)
{
    TestProps *self = (TestProps *)o;
    for (guint i = 0; i < G_N_ELEMENTS(self->str); i++)
        g_free(self->str[i]);
    G_OBJECT_CLASS(test_props_parent_class)->finalize(o);
}
static void test_props_class_init(TestPropsClass *k)
{
    GObjectClass *oc = G_OBJECT_CLASS(k);
    const GParamFlags rw = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS;
    oc->set_property = tp_set;
    oc->get_property = tp_get;
    oc->finalize = tp_finalize;
    g_object_class_install_property(oc, P_CONFIG_FILE_PATH,
                                    g_param_spec_string("config-file-path", "c", "c", NULL, rw));
    g_object_class_install_property(oc, P_LL_CONFIG_FILE,
                                    g_param_spec_string("ll-config-file", "l", "l", NULL, rw));
    g_object_class_install_property(oc, P_LL_LIB_FILE,
                                    g_param_spec_string("ll-lib-file", "l", "l", NULL, rw));
    g_object_class_install_property(oc, P_MODEL_ENGINE_FILE,
                                    g_param_spec_string("model-engine-file", "m", "m", NULL, rw));
    g_object_class_install_property(oc, P_GPU_ID,
                                    g_param_spec_uint("gpu-id", "g", "g", 0, G_MAXUINT, 0, rw));
    g_object_class_install_property(oc, P_BOUNDED,
                                    g_param_spec_int("bounded", "b", "b", 0, 10, 0, rw));
    g_object_class_install_property(oc, P_RATIO,
                                    g_param_spec_double("ratio", "r", "r", 0.0, 1.0, 0.0, rw));
    g_object_class_install_property(oc, P_READ_ONLY,
                                    g_param_spec_int("read-only", "r", "r", 0, 100, 42,
                                                     G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        oc, P_CONSTRUCT_ONLY,
        g_param_spec_int("construct-only", "c", "c", 0, 100, 0, rw | G_PARAM_CONSTRUCT_ONLY));
    g_object_class_install_property(oc, P_OBJECT,
                                    g_param_spec_object("object", "o", "o", GST_TYPE_ELEMENT, rw));
    g_object_class_install_property(oc, P_POINTER, g_param_spec_pointer("pointer", "p", "p", rw));
}
static void test_props_init(TestProps *self)
{
    (void)self;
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

static guint get_gpu_id(GstElement *e)
{
    guint v = 0;
    g_object_get(e, "gpu-id", &v, NULL);
    return v;
}

typedef NvDsYamlParserStatus (*ElemParser)(GstElement *, gchar *, const char *);

/* Every element parser of the header: "Set properties of a <element> element
 * from values specified in a YAML configuration file" — the group's keys land
 * on the element, a disabled group sets nothing, a missing group is an error. */
static void test_every_element_parser(const char *dir)
{
    static const struct {
        const char *name;
        ElemParser fn;
    } parsers[] = {
        {"file_source", nvds_parse_file_source},
        {"uridecodebin", nvds_parse_uridecodebin},
        {"rtsp_source", nvds_parse_rtsp_source},
        {"nvarguscamerasrc", nvds_parse_nvarguscamerasrc},
        {"v4l2src", nvds_parse_v4l2src},
        {"multifilesrc", nvds_parse_multifilesrc},
        {"alsasrc", nvds_parse_alsasrc},
        {"streammux", nvds_parse_streammux},
        {"tracker", nvds_parse_tracker},
        {"osd", nvds_parse_osd},
        {"tiler", nvds_parse_tiler},
        {"msgbroker", nvds_parse_msgbroker},
        {"msgconv", nvds_parse_msgconv},
        {"gie", nvds_parse_gie},
        {"egl_sink", nvds_parse_egl_sink},
        {"3d_sink", nvds_parse_3d_sink},
        {"file_sink", nvds_parse_file_sink},
        {"fake_sink", nvds_parse_fake_sink},
        {"nvv4l2h264enc", nvds_parse_nvv4l2h264enc},
        {"nvv4l2h265enc", nvds_parse_nvv4l2h265enc},
        {"multiurisrcbin", nvds_parse_multiurisrcbin},
        {"nvxfer", nvds_parse_nvxfer},
        {"nvdsanalytics", nvds_parse_nvdsanalytics},
    };
    char path[512];
    snprintf(path, sizeof path, "%s/every.yml", dir);
    write_file(path, "on:\n  gpu-id: 3\n"
                     "off:\n  enable: 0\n  gpu-id: 5\n");
    for (guint i = 0; i < G_N_ELEMENTS(parsers); i++) {
        GstElement *e = g_object_new(test_props_get_type(), NULL);
        gchar *m = g_strdup_printf("%s: group keys set on the element", parsers[i].name);
        CHECK(parsers[i].fn(e, path, "on") == NVDS_YAML_PARSER_SUCCESS && get_gpu_id(e) == 3, m);
        g_free(m);
        m = g_strdup_printf("%s: disabled group sets nothing", parsers[i].name);
        CHECK(parsers[i].fn(e, path, "off") == NVDS_YAML_PARSER_DISABLED && get_gpu_id(e) == 3, m);
        g_free(m);
        m = g_strdup_printf("%s: missing group is an error", parsers[i].name);
        CHECK(parsers[i].fn(e, path, "absent") == NVDS_YAML_PARSER_ERROR, m);
        g_free(m);
        gst_object_unref(e);
    }
}

/* Relative file keys in a DeepStream config are relative to the config
 * file's directory (dstest1 `config-file-path: dstest1_pgie_config.yml`,
 * dsserver `config-file-path: config_new_nvstreammux.txt`); absolute paths
 * and URIs are kept as written. */
static void test_path_keys(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/paths.yml", dir);
    write_file(path, "tracker:\n"
                     "  ll-config-file: tracker.yml\n"
                     "  ll-lib-file: /opt/lib/libtracker.so\n"
                     "  model-engine-file: models/a.engine\n"
                     "gie:\n"
                     "  config-file: pgie.yml\n");
    GstElement *e = g_object_new(test_props_get_type(), NULL);
    CHECK(nvds_parse_tracker(e, path, "tracker") == NVDS_YAML_PARSER_SUCCESS, "tracker paths");
    gchar *a = NULL, *b = NULL, *c = NULL;
    g_object_get(e, "ll-config-file", &a, "ll-lib-file", &b, "model-engine-file", &c, NULL);
    gchar *want = g_build_filename(dir, "tracker.yml", NULL);
    CHECK(a && !strcmp(a, want), "ll-config-file relative to the config dir");
    g_free(want);
    CHECK(b && !strcmp(b, "/opt/lib/libtracker.so"), "absolute ll-lib-file kept");
    want = g_build_filename(dir, "models/a.engine", NULL);
    CHECK(c && !strcmp(c, want), "model-engine-file relative to the config dir");
    g_free(want);
    g_free(a);
    g_free(b);
    g_free(c);

    /* `config-file:` sets an element whose property is config-file-path
     * (nvinfer's key; nvdsanalytics' own key is config-file). */
    CHECK(nvds_parse_gie(e, path, "gie") == NVDS_YAML_PARSER_SUCCESS, "gie config-file");
    g_object_get(e, "config-file-path", &a, NULL);
    want = g_build_filename(dir, "pgie.yml", NULL);
    CHECK(a && !strcmp(a, want), "config-file -> config-file-path, resolved");
    g_free(want);
    g_free(a);

    /* A config path without a directory part: relative to the working dir. */
    gchar *cwd = g_get_current_dir();
    CHECK(chdir(dir) == 0, "chdir");
    write_file("pgie.yml", "");
    CHECK(nvds_parse_gie(e, (gchar *)"paths.yml", "gie") == NVDS_YAML_PARSER_SUCCESS,
          "bare config name");
    g_object_get(e, "config-file-path", &a, NULL);
    CHECK(a && g_file_test(a, G_FILE_TEST_IS_REGULAR), "resolves to the file next to the config");
    g_free(a);
    CHECK(chdir(cwd) == 0, "chdir back");
    g_free(cwd);
    gst_object_unref(e);
}

/* Keys that name no settable property are skipped; values that do not fit
 * the property's type or range are an error ("Encountered an error while
 * setting properties"). */
static void test_property_errors(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/props.yml", dir);
    write_file(path, "skips:\n"
                     "  no-such-key: 1\n"
                     "  read-only: 7\n"
                     "  construct-only: 7\n"
                     "  object: foo\n"
                     "  pointer: foo\n"
                     "  ? [a, b]\n"
                     "  : 1\n"
                     "  bounded: [1, 2]\n"
                     "  plugin-type: 1\n"
                     "  ratio: 0.25\n"
                     "out-of-range:\n  bounded: 99\n"
                     "not-a-number:\n  gpu-id: abc\n"
                     "empty-bool:\n  sync: \"\"\n"
                     "number-bool:\n  sync: 2\n");
    GstElement *e = g_object_new(test_props_get_type(), "construct-only", 1, NULL);
    CHECK(nvds_parse_streammux(e, path, "skips") == NVDS_YAML_PARSER_SUCCESS,
          "unsettable keys are skipped");
    gint ro = 0, co = 0, bounded = -1;
    gdouble ratio = 0;
    gpointer obj = (gpointer)1, ptr = (gpointer)1;
    g_object_get(e, "read-only", &ro, "construct-only", &co, "bounded", &bounded, "ratio", &ratio,
                 "object", &obj, "pointer", &ptr, NULL);
    CHECK(ro == 42 && co == 1 && bounded == 0 && obj == NULL && ptr == NULL,
          "skipped keys leave the element unchanged");
    CHECK(ratio == 0.25, "keys after skipped ones are still set");

    CHECK(nvds_parse_streammux(e, path, "out-of-range") == NVDS_YAML_PARSER_ERROR,
          "value outside the property range");
    g_object_get(e, "bounded", &bounded, NULL);
    CHECK(bounded == 0, "out-of-range value not applied");
    CHECK(nvds_parse_streammux(e, path, "not-a-number") == NVDS_YAML_PARSER_ERROR,
          "non-numeric value for a numeric property");
    CHECK(nvds_parse_streammux(NULL, path, "skips") == NVDS_YAML_PARSER_ERROR, "NULL element");
    gst_object_unref(e);

    GstElement *s = gst_element_factory_make("fakesink", NULL);
    CHECK(nvds_parse_fake_sink(s, path, "empty-bool") == NVDS_YAML_PARSER_ERROR,
          "empty boolean value");
    g_object_set(s, "sync", FALSE, NULL);
    CHECK(nvds_parse_fake_sink(s, path, "number-bool") == NVDS_YAML_PARSER_SUCCESS,
          "non-zero integer boolean");
    gboolean sync = FALSE;
    g_object_get(s, "sync", &sync, NULL);
    CHECK(sync, "2 -> TRUE");
    gst_object_unref(s);
}

/* Malformed or unreadable YAML, a document that is not a mapping, and a
 * group that is not a mapping: NVDS_YAML_PARSER_ERROR from every entry. */
static void test_bad_documents(const char *dir)
{
    char bad[512], seq[512], scal[512], missing[512];
    snprintf(bad, sizeof bad, "%s/bad.yml", dir);
    snprintf(seq, sizeof seq, "%s/seq.yml", dir);
    snprintf(scal, sizeof scal, "%s/scalar-group.yml", dir);
    snprintf(missing, sizeof missing, "%s/does-not-exist.yml", dir);
    write_file(bad, "sink:\n  sync: [1, 2\n  qos: : :\n");
    write_file(seq, "- sink\n- sync\n");
    write_file(scal, "sink: 5\n");
    const char *files[] = {bad, seq, scal, missing};
    for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
        gchar *f = (gchar *)files[i];
        GstElement *s = gst_element_factory_make("fakesink", NULL);
        CHECK(nvds_parse_fake_sink(s, f, "sink") == NVDS_YAML_PARSER_ERROR, f);
        gst_object_unref(s);
        GList *l = NULL;
        CHECK(nvds_parse_source_list(&l, f, "sink") == NVDS_YAML_PARSER_ERROR && !l, f);
        NvDsGieType t;
        CHECK(nvds_parse_gie_type(&t, f, "sink") == NVDS_YAML_PARSER_ERROR, f);
        NvDsYamlCodecStatus cs;
        CHECK(nvds_parse_codec_status(f, "sink", &cs) == NVDS_YAML_PARSER_ERROR && !cs.enable, f);
        guint pos;
        CHECK(nvds_parse_nvxfer_position(f, "sink", &pos) == NVDS_YAML_PARSER_ERROR, f);
        CHECK(check_enable_status(f, "sink") == FALSE, f);
    }
    GstElement *s = gst_element_factory_make("fakesink", NULL);
    CHECK(nvds_parse_fake_sink(s, NULL, "sink") == NVDS_YAML_PARSER_ERROR, "NULL config path");
    CHECK(nvds_parse_fake_sink(s, bad, NULL) == NVDS_YAML_PARSER_ERROR, "NULL group");
    gst_object_unref(s);
}

/* nvds_parse_source_list: "A key "list" is present in the group which
 * contains semicolon separated uri(s)". */
static void test_source_list(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/sources.yml", dir);
    write_file(path, "spaced:\n  list: \" file:///a.mp4 ; ; rtsp://cam/1 \"\n"
                     "no-list:\n  other: 1\n"
                     "null-list:\n  list:\n"
                     "map-list:\n  list:\n    a: 1\n"
                     "seq-list:\n  list:\n    - file:///a.mp4\n    - \" \"\n    - rtsp://cam/1\n"
                     "nested-list:\n  list:\n    - [file:///a.mp4]\n"
                     "off:\n  enable: 0\n  list: file:///a.mp4\n");
    GList *l = (GList *)1;
    CHECK(nvds_parse_source_list(&l, path, "spaced") == NVDS_YAML_PARSER_SUCCESS, "spaced list");
    CHECK(g_list_length(l) == 2, "blank entries dropped");
    if (g_list_length(l) == 2) {
        CHECK(!strcmp(g_list_nth_data(l, 0), "file:///a.mp4"), "uri 0 trimmed");
        CHECK(!strcmp(g_list_nth_data(l, 1), "rtsp://cam/1"), "uri 1 trimmed");
    }
    g_list_free_full(l, g_free);

    l = (GList *)1;
    CHECK(nvds_parse_source_list(&l, path, "no-list") == NVDS_YAML_PARSER_SUCCESS && !l,
          "group without a list: empty");
    l = (GList *)1;
    CHECK(nvds_parse_source_list(&l, path, "null-list") == NVDS_YAML_PARSER_SUCCESS && !l,
          "empty list key: empty");
    /* "list" is one semicolon separated string (header). DeepStream reads
     * string keys with as<std::string>(), which throws on a YAML sequence,
     * and pysm-apps/common/utils.py splits ["list"] on ';': a sequence is
     * not a uri list. */
    l = (GList *)1;
    CHECK(nvds_parse_source_list(&l, path, "seq-list") == NVDS_YAML_PARSER_ERROR && !l,
          "a sequence is not a uri list");
    l = (GList *)1;
    CHECK(nvds_parse_source_list(&l, path, "nested-list") == NVDS_YAML_PARSER_ERROR && !l,
          "a nested sequence is not a uri list");
    CHECK(nvds_parse_source_list(&l, path, "map-list") == NVDS_YAML_PARSER_ERROR && !l,
          "a mapping is not a uri list");
    CHECK(nvds_parse_source_list(&l, path, "off") == NVDS_YAML_PARSER_DISABLED && !l,
          "disabled group");
    CHECK(nvds_parse_source_list(NULL, path, "spaced") == NVDS_YAML_PARSER_ERROR, "NULL list");
}

/* nvds_parse_gie_type: plugin-type 0 is nvinfer, 1 is nvinferserver (the
 * sample YAMLs: "## Inference using nvinferserver: plugin-type: 1"); without
 * the key the type is nvinfer. */
static void test_gie_type(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/gie.yml", dir);
    write_file(path, "server:\n  plugin-type: 1\n"
                     "default:\n  config-file-path: pgie.yml\n"
                     "bad:\n  plugin-type: nvinfer\n"
                     "off:\n  enable: 0\n  plugin-type: 1\n");
    NvDsGieType t = NVDS_GIE_PLUGIN_INFER;
    CHECK(nvds_parse_gie_type(&t, path, "server") == NVDS_YAML_PARSER_SUCCESS, "server");
    CHECK(t == NVDS_GIE_PLUGIN_INFER_SERVER, "plugin-type 1 -> nvinferserver");
    t = NVDS_GIE_PLUGIN_INFER_SERVER;
    CHECK(nvds_parse_gie_type(&t, path, "default") == NVDS_YAML_PARSER_SUCCESS, "default");
    CHECK(t == NVDS_GIE_PLUGIN_INFER, "no plugin-type -> nvinfer");
    CHECK(nvds_parse_gie_type(&t, path, "bad") == NVDS_YAML_PARSER_ERROR, "non-numeric type");
    CHECK(nvds_parse_gie_type(&t, path, "off") == NVDS_YAML_PARSER_DISABLED, "disabled");
    CHECK(nvds_parse_gie_type(NULL, path, "server") == NVDS_YAML_PARSER_ERROR, "NULL out");
}

/* nvds_parse_codec_status: "Type codec=1 h264, codec=2 h265". */
static void test_codec_values(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/codec.yml", dir);
    write_file(path, "default:\n  bitrate: 4000000\n"
                     "zero:\n  codec: 0\n"
                     "word:\n  codec: h264\n"
                     "list:\n  codec: [1]\n");
    NvDsYamlCodecStatus cs;
    memset(&cs, 0, sizeof cs);
    CHECK(nvds_parse_codec_status(path, "default", &cs) == NVDS_YAML_PARSER_SUCCESS, "default");
    CHECK(cs.enable && cs.codec_type == 1, "no codec key: enabled h264");
    CHECK(nvds_parse_codec_status(path, "zero", &cs) == NVDS_YAML_PARSER_ERROR, "codec 0");
    CHECK(nvds_parse_codec_status(path, "word", &cs) == NVDS_YAML_PARSER_ERROR, "codec word");
    CHECK(nvds_parse_codec_status(path, "list", &cs) == NVDS_YAML_PARSER_ERROR, "codec list");
    CHECK(!cs.enable, "error: not enabled");
    CHECK(nvds_parse_codec_status(path, "default", NULL) == NVDS_YAML_PARSER_ERROR, "NULL out");
}

/* nvds_parse_nvxfer_position: position 0/1/2 picks where nvdsxfer sits
 * (dsmultigpu_config.yml); without the key the position is 0. */
static void test_nvxfer_position(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/nvxfer.yml", dir);
    write_file(path, "two:\n  gpu-id: 1\n  position: 2\n"
                     "none:\n  gpu-id: 1\n"
                     "negative:\n  position: -1\n"
                     "word:\n  position: after-pgie\n"
                     "off:\n  enable: 0\n  position: 2\n");
    guint pos = 99;
    CHECK(nvds_parse_nvxfer_position(path, "two", &pos) == NVDS_YAML_PARSER_SUCCESS && pos == 2,
          "position 2");
    pos = 99;
    CHECK(nvds_parse_nvxfer_position(path, "none", &pos) == NVDS_YAML_PARSER_SUCCESS && pos == 0,
          "no position: 0");
    CHECK(nvds_parse_nvxfer_position(path, "negative", &pos) == NVDS_YAML_PARSER_ERROR,
          "negative position");
    CHECK(nvds_parse_nvxfer_position(path, "word", &pos) == NVDS_YAML_PARSER_ERROR,
          "non-numeric position");
    CHECK(nvds_parse_nvxfer_position(path, "off", &pos) == NVDS_YAML_PARSER_DISABLED, "disabled");
    CHECK(nvds_parse_nvxfer_position(path, "two", NULL) == NVDS_YAML_PARSER_ERROR, "NULL out");

    gchar *sample = g_build_filename(SAMPLE_APPS_DIR, "deepstream-multigpu-nvlink-test",
                                     "dsmultigpu_config.yml", NULL);
    pos = 99;
    CHECK(nvds_parse_nvxfer_position(sample, "nvxfer", &pos) == NVDS_YAML_PARSER_SUCCESS &&
              pos == 0,
          "dsmultigpu nvxfer position: 0");
    g_free(sample);
}

/* check_enable_status: a group is enabled unless it says otherwise; a group
 * that is not there is not enabled (deepstream-server builds the analytics
 * branch only when check_enable_status(cfg, "analytics")). */
static void test_enable_status(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/enable.yml", dir);
    write_file(path, "words-off:\n  enable: false\n"
                     "words-on:\n  enable: yes\n"
                     "odd:\n  enable: maybe\n"
                     "list:\n  enable: [0]\n"
                     "map:\n  enable:\n    a: 1\n"
                     "blank:\n  enable:\n");
    CHECK(check_enable_status(path, "words-off") == FALSE, "enable: false");
    CHECK(check_enable_status(path, "words-on") == TRUE, "enable: yes");
    CHECK(check_enable_status(path, "absent") == FALSE, "missing group");
    /* DeepStream reads enable with as<gboolean>() (apps/common/src/deepstream-yaml,
     * deepstream_gie_yaml.cpp:37), which throws on a value that is not a
     * number: the group is not usable, so it is not enabled and every
     * parse entry returns NVDS_YAML_PARSER_ERROR. */
    const char *bad[] = {"odd", "list", "map", "blank"};
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        CHECK(check_enable_status(path, bad[i]) == FALSE, bad[i]);
        GstElement *s = gst_element_factory_make("fakesink", NULL);
        CHECK(nvds_parse_fake_sink(s, path, bad[i]) == NVDS_YAML_PARSER_ERROR, bad[i]);
        gst_object_unref(s);
        GList *l = (GList *)1;
        CHECK(nvds_parse_source_list(&l, path, bad[i]) == NVDS_YAML_PARSER_ERROR && !l, bad[i]);
        NvDsGieType t;
        CHECK(nvds_parse_gie_type(&t, path, bad[i]) == NVDS_YAML_PARSER_ERROR, bad[i]);
        NvDsYamlCodecStatus cs;
        CHECK(nvds_parse_codec_status(path, bad[i], &cs) == NVDS_YAML_PARSER_ERROR && !cs.enable,
              bad[i]);
        guint pos;
        CHECK(nvds_parse_nvxfer_position(path, bad[i], &pos) == NVDS_YAML_PARSER_ERROR, bad[i]);
    }
}

/* A group that is present but empty (every key commented out) is a YAML
 * null. DeepStream iterates configyml[group] and finds no keys, so the
 * group keeps its defaults and parses: SUCCESS, enabled. */
static void test_empty_group(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/empty.yml", dir);
    write_file(path, "sink:\n  #sync: 1\n  #qos: 0\n"
                     "source-list:\n"
                     "primary-gie:\n"
                     "encoder:\n"
                     "nvxfer:\n");
    GstElement *s = gst_element_factory_make("fakesink", NULL);
    g_object_set(s, "sync", TRUE, NULL);
    CHECK(nvds_parse_fake_sink(s, path, "sink") == NVDS_YAML_PARSER_SUCCESS, "empty sink");
    gboolean sync = FALSE;
    g_object_get(s, "sync", &sync, NULL);
    CHECK(sync, "empty sink: properties untouched");
    gst_object_unref(s);
    GList *l = (GList *)1;
    CHECK(nvds_parse_source_list(&l, path, "source-list") == NVDS_YAML_PARSER_SUCCESS && !l,
          "empty source-list: no uris");
    NvDsGieType t = NVDS_GIE_PLUGIN_INFER_SERVER;
    CHECK(nvds_parse_gie_type(&t, path, "primary-gie") == NVDS_YAML_PARSER_SUCCESS &&
              t == NVDS_GIE_PLUGIN_INFER,
          "empty gie: nvinfer");
    NvDsYamlCodecStatus cs;
    memset(&cs, 0, sizeof cs);
    CHECK(nvds_parse_codec_status(path, "encoder", &cs) == NVDS_YAML_PARSER_SUCCESS && cs.enable &&
              cs.codec_type == 1,
          "empty encoder: enabled h264");
    guint pos = 99;
    CHECK(nvds_parse_nvxfer_position(path, "nvxfer", &pos) == NVDS_YAML_PARSER_SUCCESS && pos == 0,
          "empty nvxfer: position 0");
    CHECK(check_enable_status(path, "sink") == TRUE, "empty group is enabled");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char dir[] = "/tmp/yml-parser-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256];
    snprintf(path, sizeof path, "%s/app.yml", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write yml");
    fprintf(f, "rtsp:\n  location: rtsp://127.0.0.1/stream\n"
               "source:\n"
               "  location: clip.h264\n"
               "colon-source:\n"
               "  location: take:2.h264\n"
               "streammux:\n"
               "  batch-size: 2\n"
               "  batched-push-timeout: 40000\n"
               "  width: 320\n"
               "  height: 240\n"
               "primary-gie:\n"
               "  plugin-type: 0\n"
               "  config-file-path: pgie.yml\n"
               "  unique-id: 7\n"
               "disabled-sink:\n"
               "  enable: 0\n"
               "  location: /tmp/out.mp4\n"
               "encoder:\n"
               "  codec: 2\n");
    fclose(f);

    GstElement *src = gst_element_factory_make("filesrc", NULL);
    CHECK(src != NULL, "filesrc");
    CHECK(nvds_parse_file_source(src, path, "source") == NVDS_YAML_PARSER_SUCCESS, "file_source");
    gchar *loc = NULL;
    g_object_get(src, "location", &loc, NULL);
    CHECK(loc && strstr(loc, "clip.h264"), "location resolved");
    g_free(loc);
    /* a colon in a relative file name does not make it a URI */
    CHECK(nvds_parse_file_source(src, path, "colon-source") == NVDS_YAML_PARSER_SUCCESS,
          "file_source with a colon in its name");
    g_object_get(src, "location", &loc, NULL);
    gchar *want = g_strdup_printf("%s/take:2.h264", dir);
    CHECK(loc && !strcmp(loc, want), "colon file name resolved against the config directory");
    g_free(want);
    g_free(loc);
    CHECK(nvds_parse_rtsp_source(src, path, "rtsp") == NVDS_YAML_PARSER_SUCCESS, "rtsp source");
    g_object_get(src, "location", &loc, NULL);
    CHECK(loc && !strcmp(loc, "rtsp://127.0.0.1/stream"), "URI is not a relative path");
    g_free(loc);
    gst_object_unref(src);

    GstElement *mux = gst_element_factory_make("identity", NULL);
    /* identity has no batch-size; missing props are skipped, still SUCCESS */
    CHECK(nvds_parse_streammux(mux, path, "streammux") == NVDS_YAML_PARSER_SUCCESS,
          "streammux skip unknown");
    gst_object_unref(mux);

    GstElement *infer = gst_element_factory_make("identity", NULL);
    NvDsGieType t = NVDS_GIE_PLUGIN_INFER_SERVER;
    CHECK(nvds_parse_gie_type(&t, path, "primary-gie") == NVDS_YAML_PARSER_SUCCESS, "gie_type");
    CHECK(t == NVDS_GIE_PLUGIN_INFER, "plugin-type 0");
    CHECK(nvds_parse_gie(infer, path, "primary-gie") == NVDS_YAML_PARSER_SUCCESS, "gie");
    gst_object_unref(infer);

    GstElement *sink = gst_element_factory_make("filesink", NULL);
    CHECK(nvds_parse_file_sink(sink, path, "disabled-sink") == NVDS_YAML_PARSER_DISABLED,
          "enable 0");
    gst_object_unref(sink);

    CHECK(nvds_parse_streammux(NULL, path, "no-such") == NVDS_YAML_PARSER_ERROR, "missing group");
    CHECK(check_enable_status(path, "streammux") == TRUE, "enable default");
    CHECK(check_enable_status(path, "disabled-sink") == FALSE, "enable 0 status");

    NvDsYamlCodecStatus cs;
    CHECK(nvds_parse_codec_status(path, "encoder", &cs) == NVDS_YAML_PARSER_SUCCESS, "codec");
    CHECK(cs.codec_type == 2, "codec 2");

    test_every_element_parser(dir);
    test_path_keys(dir);
    test_property_errors(dir);
    test_bad_documents(dir);
    test_source_list(dir);
    test_gie_type(dir);
    test_codec_values(dir);
    test_nvxfer_position(dir);
    test_enable_status(dir);
    test_empty_group(dir);

    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("yml_parser: all checks passed\n");
    return 0;
}
