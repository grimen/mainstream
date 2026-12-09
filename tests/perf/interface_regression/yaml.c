/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <gst/gst.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "nvds_yml_parser.h"
/* A common CPU property sink isolates parser work from device/plugin startup. */
struct property {
    const char *name;
    char kind;
};
static const struct property properties[] = {
    {"async", 'B'},
    {"batch-size", 'U'},
    {"batched-push-timeout", 'U'},
    {"bitrate", 'U'},
    {"bufapi-version", 'B'},
    {"caps", 'C'},
    {"columns", 'U'},
    {"comp-id", 'U'},
    {"config", 'S'},
    {"config-file", 'S'},
    {"config-file-path", 'S'},
    {"conn-str", 'S'},
    {"device", 'S'},
    {"display-bbox", 'B'},
    {"display-text", 'B'},
    {"drop-on-latency", 'B'},
    {"enable-batch-process", 'B'},
    {"gpu-id", 'U'},
    {"height", 'U'},
    {"iframeinterval", 'U'},
    {"insert-sps-pps", 'B'},
    {"interval", 'U'},
    {"latency", 'U'},
    {"live-source", 'B'},
    {"ll-config-file", 'S'},
    {"ll-lib-file", 'S'},
    {"location", 'S'},
    {"max-batch-size", 'U'},
    {"p2p-gpu-id", 'I'},
    {"payload-type", 'U'},
    {"preset-level", 'U'},
    {"process-mode", 'U'},
    {"proto-lib", 'S'},
    {"qos", 'B'},
    {"rows", 'U'},
    {"sensor-id", 'U'},
    {"sensor-id-list", 'S'},
    {"sync", 'B'},
    {"topic", 'S'},
    {"tracker-height", 'U'},
    {"tracker-width", 'U'},
    {"unique-id", 'U'},
    {"uri", 'S'},
    {"uri-list", 'S'},
    {"width", 'U'},
};
#define NPROPS (sizeof(properties) / sizeof(*properties))
typedef struct {
    GstElement parent;
    GValue values[128];
    unsigned sets;
} PerfElement;
typedef struct {
    GstElementClass parent;
} PerfElementClass;
G_DEFINE_TYPE(PerfElement, perf_element, GST_TYPE_ELEMENT)
static GParamSpec *specs[128];
static void prop_set(GObject *o, guint id, const GValue *value, GParamSpec *spec)
{
    (void)spec;
    assert(id > 0 && id <= NPROPS);
    PerfElement *p = (PerfElement *)o;
    g_value_copy(value, p->values + id);
    ++p->sets;
}
static void prop_get(GObject *o, guint id, GValue *value, GParamSpec *spec)
{
    (void)spec;
    assert(id > 0 && id <= NPROPS);
    g_value_copy(((PerfElement *)o)->values + id, value);
}
static void prop_finalize(GObject *o)
{
    PerfElement *p = (PerfElement *)o;
    for (guint i = 1; i <= NPROPS; ++i)
        g_value_unset(p->values + i);
    G_OBJECT_CLASS(perf_element_parent_class)->finalize(o);
}
static void perf_element_class_init(PerfElementClass *klass)
{
    GObjectClass *c = G_OBJECT_CLASS(klass);
    c->set_property = prop_set;
    c->get_property = prop_get;
    c->finalize = prop_finalize;
    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(klass), "CPU performance property sink",
                                          "Generic", "Property assignment fixture", "mainstream");
    for (guint i = 0; i < NPROPS; ++i) {
        const char *name = properties[i].name;
        GParamSpec *s = NULL;
        switch (properties[i].kind) {
            case 'S':
                s = g_param_spec_string(name, name, name, "", G_PARAM_READWRITE);
                break;
            case 'U':
                s = g_param_spec_uint(name, name, name, 0, G_MAXUINT, 0, G_PARAM_READWRITE);
                break;
            case 'I':
                s = g_param_spec_int(name, name, name, -1, G_MAXINT, 0, G_PARAM_READWRITE);
                break;
            case 'B':
                s = g_param_spec_boolean(name, name, name, FALSE, G_PARAM_READWRITE);
                break;
            case 'C':
                s = g_param_spec_boxed(name, name, name, GST_TYPE_CAPS, G_PARAM_READWRITE);
                break;
        }
        assert(s);
        specs[i + 1] = s;
        g_object_class_install_property(c, i + 1, s);
    }
}
static void perf_element_init(PerfElement *p)
{
    p->sets = 0;
    for (guint i = 1; i <= NPROPS; ++i) {
        g_value_init(p->values + i, G_PARAM_SPEC_VALUE_TYPE(specs[i]));
        g_param_value_set_default(specs[i], p->values + i);
    }
}
static const char *perf_names[] = {"nvds_parse_3d_sink",         "nvds_parse_alsasrc",
                                   "nvds_parse_codec_status",    "nvds_parse_egl_sink",
                                   "nvds_parse_fake_sink",       "nvds_parse_file_sink",
                                   "nvds_parse_file_source",     "nvds_parse_gie",
                                   "nvds_parse_gie_type",        "nvds_parse_msgbroker",
                                   "nvds_parse_msgconv",         "nvds_parse_multifilesrc",
                                   "nvds_parse_multiurisrcbin",  "nvds_parse_nvarguscamerasrc",
                                   "nvds_parse_nvdsanalytics",   "nvds_parse_nvv4l2h264enc",
                                   "nvds_parse_nvv4l2h265enc",   "nvds_parse_nvxfer",
                                   "nvds_parse_nvxfer_position", "nvds_parse_osd",
                                   "nvds_parse_rtsp_source",     "nvds_parse_source_list",
                                   "nvds_parse_streammux",       "nvds_parse_tiler",
                                   "nvds_parse_tracker",         "nvds_parse_uridecodebin",
                                   "nvds_parse_v4l2src"};
static const char *factory_names[] = {"nv3dsink",
                                      "alsasrc",
                                      "cpu-perf-property-sink",
                                      "nveglglessink",
                                      "fakesink",
                                      "filesink",
                                      "filesrc",
                                      "nvinfer",
                                      "cpu-perf-property-sink",
                                      "nvmsgbroker",
                                      "nvmsgconv",
                                      "multifilesrc",
                                      "nvmultiurisrcbin",
                                      "nvarguscamerasrc",
                                      "nvdsanalytics",
                                      "nvv4l2h264enc",
                                      "nvv4l2h265enc",
                                      "nvdsxfer",
                                      "cpu-perf-property-sink",
                                      "nvdsosd",
                                      "rtspsrc",
                                      "cpu-perf-property-sink",
                                      "nvstreammux",
                                      "nvmultistreamtiler",
                                      "nvtracker",
                                      "uridecodebin",
                                      "v4l2src"};
static const char *selected_factory;
static const char *documents[] = {
    "perf:\n  enable: 1\n  sync: 1\n  async: 0\n  qos: 1\n",
    "perf:\n  enable: 1\n  device: \"default\"\n",
    "perf:\n  enable: 1\n  codec: 1\n",
    "perf:\n  enable: 1\n  sync: 1\n  async: 0\n  qos: 1\n",
    "perf:\n  enable: 1\n  sync: 1\n  async: 0\n  qos: 1\n",
    "perf:\n  enable: 1\n  location: \"/tmp/output.mp4\"\n  sync: 1\n  async: 0\n",
    "perf:\n  enable: 1\n  location: \"/tmp/input.h264\"\n",
    "perf:\n  enable: 1\n  plugin-type: 0\n  config-file-path: \"/tmp/perf-primary.cfg\"\n  "
    "gie-unique-id: 7\n  gpu-id: 1\n  batch-size: 4\n  interval: 1\n",
    "perf:\n  enable: 1\n  plugin-type: 0\n",
    "perf:\n  enable: 1\n  proto-lib: \"/tmp/libproto.so\"\n  conn-str: \"localhost;9092;test\"\n  "
    "topic: \"events\"\n  sync: 1\n",
    "perf:\n  enable: 1\n  config: \"/tmp/msgconv.txt\"\n  payload-type: 0\n  comp-id: 7\n",
    "perf:\n  enable: 1\n  location: \"/tmp/frame%05d.jpg\"\n  caps: "
    "\"image/jpeg,framerate=(fraction)30/1\"\n",
    "perf:\n  enable: 1\n  uri-list: \"file:///tmp/a.mp4,file:///tmp/b.mp4\"\n  sensor-id-list: "
    "\"1,2\"\n  width: 640\n  height: 480\n  max-batch-size: 4\n",
    "perf:\n  enable: 1\n  sensor-id: 1\n  bufapi-version: 1\n",
    "perf:\n  enable: 1\n  config-file: \"/tmp/analytics.txt\"\n",
    "perf:\n  enable: 1\n  bitrate: 4000000\n  iframeinterval: 30\n  preset-level: 1\n  "
    "insert-sps-pps: 1\n",
    "perf:\n  enable: 1\n  bitrate: 4000000\n  iframeinterval: 30\n  preset-level: 1\n  "
    "insert-sps-pps: 1\n",
    "perf:\n  enable: 1\n  gpu-id: 1\n  p2p-gpu-id: 0\n",
    "perf:\n  enable: 1\n  position: 1\n",
    "perf:\n  enable: 1\n  process-mode: 0\n  display-text: 1\n  display-bbox: 1\n  gpu-id: 1\n",
    "perf:\n  enable: 1\n  location: \"rtsp://127.0.0.1/stream\"\n  latency: 200\n  "
    "drop-on-latency: 1\n",
    "perf:\n  enable: 1\n  list: \"file:///tmp/a.mp4;file:///tmp/b.mp4;\"\n",
    "perf:\n  enable: 1\n  batch-size: 4\n  batched-push-timeout: 40000\n  width: 640\n  height: "
    "480\n  live-source: 0\n",
    "perf:\n  enable: 1\n  rows: 2\n  columns: 2\n  width: 640\n  height: 480\n  gpu-id: 1\n",
    "perf:\n  enable: 1\n  tracker-width: 640\n  tracker-height: 384\n  ll-lib-file: "
    "\"/tmp/libtracker.so\"\n  ll-config-file: \"/tmp/tracker.yml\"\n  gpu-id: 1\n  "
    "enable-batch-process: 1\n",
    "perf:\n  enable: 1\n  uri: \"file:///tmp/input.mp4\"\n",
    "perf:\n  enable: 1\n  device: \"/dev/video0\"\n"};
/* Keep the original extended configurations above reproducible. NVIDIA 9.1
 * explicitly reports these extra keys as unknown; the primary CPU timing
 * workload uses its supported keys and still hashes every output property. */
static const char *common_documents[27] = {
    [11] = "perf:\n  enable: 1\n  location: \"/tmp/frame%05d.jpg\"\n",
    [12] = "perf:\n  enable: 1\n  uri-list: \"file:///tmp/a.mp4,file:///tmp/b.mp4\"\n"
           "  width: 640\n  height: 480\n  max-batch-size: 4\n",
    [15] = "perf:\n  enable: 1\n  bitrate: 4000000\n  iframeinterval: 30\n",
    [16] = "perf:\n  enable: 1\n  bitrate: 4000000\n  iframeinterval: 30\n",
    [24] = "perf:\n  enable: 1\n  tracker-width: 640\n  tracker-height: 384\n"
           "  ll-lib-file: \"/tmp/libtracker.so\"\n  ll-config-file: \"/tmp/tracker.yml\"\n  "
           "gpu-id: 1\n",
};
static char directory[] = "/tmp/interface-yaml-XXXXXX";
static char paths[27][256];
static const int perf_serial = 0;
struct perf_fixture {
    PerfElement *element;
    NvDsYamlParserStatus status;
    GList *list;
    NvDsGieType gie;
    NvDsYamlCodecStatus codec;
    guint position;
};
static void cleanup_inputs(void)
{
    for (guint i = 0; i < 27; ++i)
        if (paths[i][0])
            unlink(paths[i]);
    rmdir(directory);
}
static void perf_prepare(int argc, char **argv)
{
    gst_init(NULL, NULL);
    assert(mkdtemp(directory));
    assert(!atexit(cleanup_inputs));
    selected_factory = "cpu-perf-property-sink";
    if (argc > 1)
        for (guint i = 0; i < 27; ++i)
            if (!strcmp(argv[1], perf_names[i]))
                selected_factory = factory_names[i];
    assert(gst_element_register(NULL, selected_factory, GST_RANK_NONE, perf_element_get_type()));
    for (guint i = 0; i < 27; ++i) {
        snprintf(paths[i], sizeof(paths[i]), "%s/%s.yml", directory, perf_names[i]);
        FILE *f = fopen(paths[i], "w");
        assert(f);
        const char *extended = getenv("PERF_YAML_EXTENDED");
        const char *document = extended && extended[0] ? documents[i]
                               : common_documents[i]   ? common_documents[i]
                                                       : documents[i];
        fputs(document, f);
        assert(!fclose(f));
    }
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    (void)which;
    memset(f, 0, sizeof(*f));
    f->element = (PerfElement *)gst_element_factory_make(selected_factory, selected_factory);
    assert(f->element);
    f->status = NVDS_YAML_PARSER_ERROR;
    f->position = G_MAXUINT;
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            f->status = nvds_parse_3d_sink(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 1:
            f->status = nvds_parse_alsasrc(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 2:
            f->status = nvds_parse_codec_status(paths[which], "perf", &f->codec);
            break;
        case 3:
            f->status = nvds_parse_egl_sink(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 4:
            f->status = nvds_parse_fake_sink(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 5:
            f->status = nvds_parse_file_sink(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 6:
            f->status = nvds_parse_file_source(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 7:
            f->status = nvds_parse_gie(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 8:
            f->status = nvds_parse_gie_type(&f->gie, paths[which], "perf");
            break;
        case 9:
            f->status = nvds_parse_msgbroker(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 10:
            f->status = nvds_parse_msgconv(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 11:
            f->status = nvds_parse_multifilesrc(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 12:
            f->status = nvds_parse_multiurisrcbin(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 13:
            f->status = nvds_parse_nvarguscamerasrc(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 14:
            f->status = nvds_parse_nvdsanalytics(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 15:
            f->status = nvds_parse_nvv4l2h264enc(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 16:
            f->status = nvds_parse_nvv4l2h265enc(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 17:
            f->status = nvds_parse_nvxfer(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 18:
            f->status = nvds_parse_nvxfer_position(paths[which], "perf", &f->position);
            break;
        case 19:
            f->status = nvds_parse_osd(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 20:
            f->status = nvds_parse_rtsp_source(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 21:
            f->status = nvds_parse_source_list(&f->list, paths[which], "perf");
            break;
        case 22:
            f->status = nvds_parse_streammux(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 23:
            f->status = nvds_parse_tiler(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 24:
            f->status = nvds_parse_tracker(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 25:
            f->status = nvds_parse_uridecodebin(GST_ELEMENT(f->element), paths[which], "perf");
            break;
        case 26:
            f->status = nvds_parse_v4l2src(GST_ELEMENT(f->element), paths[which], "perf");
            break;
    }
}
static uint64_t perf_output_digest;
static int digest_ready;
static uint64_t perf_digest(struct perf_fixture *f, size_t which);
static void perf_check(struct perf_fixture *f, size_t which)
{
    assert(f->status == NVDS_YAML_PARSER_SUCCESS);
    if (which == 1) {
        gchar *device = NULL;
        g_object_get(f->element, "device", &device, NULL);
        assert(device && !strcmp(device, "default"));
        g_free(device);
    }
    if (which == 21) {
        assert(g_list_length(f->list) == 2);
    }
    if (which == 8) {
        assert(f->gie == NVDS_GIE_PLUGIN_INFER);
    }
    if (which == 2) {
        assert(f->codec.codec_type == 1 && f->codec.enable);
    }
    if (which == 18) {
        assert(f->position == 1);
    }
    if (which != 21 && which != 2 && which != 18 && which != 8)
        assert(f->element->sets > 0);
    uint64_t current = perf_digest(f, which);
    if (digest_ready)
        assert(current == perf_output_digest);
    else {
        perf_output_digest = current;
        digest_ready = 1;
    }
}
static uint64_t hash_bytes(uint64_t h, const char *s)
{
    for (; *s; ++s) {
        h ^= (unsigned char)*s;
        h *= 1099511628211ULL;
    }
    return h;
}
static uint64_t perf_digest(struct perf_fixture *f, size_t which)
{
    uint64_t h = 1469598103934665603ULL;
    for (guint i = 1; i <= NPROPS; ++i) {
        gchar *value = gst_value_serialize(f->element->values + i);
        if (getenv("PERF_DUMP_PROPERTIES"))
            fprintf(stderr, "PROPERTY %s=%s\n", properties[i - 1].name, value ? value : "<null>");
        h = hash_bytes(h, properties[i - 1].name);
        h = hash_bytes(h, value ? value : "<null>");
        g_free(value);
    }
    for (GList *p = f->list; p; p = p->next)
        h = hash_bytes(h, p->data);
    char extra[128];
    snprintf(extra, sizeof(extra), "%d:%u:%u:%u", f->gie, f->codec.codec_type, f->codec.enable,
             f->position);
    (void)which;
    return hash_bytes(h, extra);
}
#define PERF_HAS_DIGEST 1
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
    g_list_free_full(f->list, g_free);
    gst_object_unref(f->element);
}
#include "bench_driver.h"
