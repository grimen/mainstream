/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvvideoencfilesinkbin: "Ready-to-use bin for encoding video and writing the
 * result to a file" (DeepStream Gst-nvdsbins). The stock apps
 * (deepstream-pose-classification, deepstream-bodypose-3d,
 * runtime_source_add_delete, custom-tile-config) create it by factory name,
 * link raw video into its sink pad and set output-file, bitrate, codec and
 * enc-type (1: software encoder). Codec and container follow what each call
 * site asks for:
 *   deepstream-pose-classification  codec=1 //hevc
 *   deepstream-bodypose-3d          codec=2 //hevc
 *   runtime_source_add_delete       container=2, output-file test.mkv
 * so codec 0 is H.264 and 1 or 2 is H.265; container 0 or 1 is MP4 and 2 is
 * Matroska.
 *
 * The produced file is checked from the outside: qtdemux must parse it, the
 * video track must carry the expected codec, hold one sample per input frame
 * and decode back to that many frames.
 *
 * The encode cases need a software encoder (x264enc for H.264, x265enc for
 * H.265); a missing one skips its cases, and with neither the test is skipped.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gst/gst.h>

static int g_fail;
static int g_skip;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define FRAMES 12

static gboolean have(const char *factory)
{
    GstElementFactory *f = gst_element_factory_find(factory);
    if (f)
        gst_object_unref(f);
    return f != NULL;
}

/* Runs a pipeline to EOS. Returns FALSE on an error message or timeout. */
static gboolean run_to_eos(GstElement *pipeline)
{
    GstBus *bus = gst_element_get_bus(pipeline);
    gboolean ok = gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    if (ok) {
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 60 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *err = NULL;
            gst_message_parse_error(msg, &err, NULL);
            fprintf(stderr, "pipeline error: %s\n", err ? err->message : "?");
            g_clear_error(&err);
        }
        if (msg)
            gst_message_unref(msg);
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    return ok;
}

/* videotestsrc ! capsfilter ! sink-bin, the shape of the stock apps' tail. */
/* Returns whether the bin linked; *ran tells whether the pipeline reached EOS. */
static gboolean try_encode(GstElement *bin, const char *format, const char *pattern, gboolean *ran)
{
    GstElement *pipeline = gst_pipeline_new(NULL);
    GstElement *src = gst_element_factory_make("videotestsrc", NULL);
    GstElement *filter = gst_element_factory_make("capsfilter", NULL);
    gchar *caps_str =
        g_strdup_printf("video/x-raw,format=%s,width=320,height=240,framerate=30/1", format);
    GstCaps *caps = gst_caps_from_string(caps_str);
    g_free(caps_str);
    g_object_set(src, "num-buffers", FRAMES, NULL);
    gst_util_set_object_arg(G_OBJECT(src), "pattern", pattern);
    g_object_set(filter, "caps", caps, NULL);
    gst_caps_unref(caps);
    gst_bin_add_many(GST_BIN(pipeline), src, filter, bin, NULL);
    gboolean linked = gst_element_link_many(src, filter, bin, NULL);
    *ran = linked && run_to_eos(pipeline);
    gst_object_unref(pipeline);
    return linked;
}

static gboolean encode(GstElement *bin, const char *format, const char *pattern)
{
    gboolean ran = FALSE;
    CHECK(try_encode(bin, format, pattern, &ran), "raw video links into the bin's sink pad");
    return ran;
}

typedef struct {
    gboolean parsed;
    gchar *codec; /* caps name of the video track */
    int samples;  /* demuxed access units */
    int decoded;  /* frames out of the decoder, -1 when no decoder */
} Probe;

typedef struct {
    int buffers;
    gchar *caps_name;
} Count;

static void on_handoff(GstElement *sink, GstBuffer *buf, GstPad *pad, gpointer data)
{
    Count *c = data;
    (void)sink;
    (void)buf;
    c->buffers++;
    if (!c->caps_name) {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        if (caps) {
            c->caps_name = g_strdup(gst_structure_get_name(gst_caps_get_structure(caps, 0)));
            gst_caps_unref(caps);
        }
    }
}

/* Runs "<desc> ! fakesink" to EOS and counts what reaches the sink. */
static gboolean count_frames(const char *desc, Count *c)
{
    gchar *full = g_strdup_printf("%s ! fakesink name=out sync=false signal-handoffs=true", desc);
    GError *err = NULL;
    GstElement *pipeline = gst_parse_launch(full, &err);
    g_free(full);
    if (!pipeline) {
        g_clear_error(&err);
        return FALSE;
    }
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "out");
    g_signal_connect(sink, "handoff", G_CALLBACK(on_handoff), c);
    gst_object_unref(sink);
    gboolean ok = run_to_eos(pipeline);
    gst_object_unref(pipeline);
    return ok;
}

/* The file is playable: the demuxer parses it, and its video track decodes. */
static Probe probe_file_with(const char *path, const char *demux)
{
    Probe p = {FALSE, NULL, 0, -1};
    Count demuxed = {0, NULL};
    gchar *desc = g_strdup_printf("filesrc location=%s ! %s", path, demux);
    p.parsed = count_frames(desc, &demuxed);
    g_free(desc);
    p.codec = demuxed.caps_name;
    p.samples = demuxed.buffers;
    if (!p.parsed || !p.codec)
        return p;
    gboolean h265 = strcmp(p.codec, "video/x-h265") == 0;
    const char *dec = h265 ? "avdec_h265" : "avdec_h264";
    if (!have(dec))
        return p;
    Count decoded = {0, NULL};
    desc = g_strdup_printf("filesrc location=%s ! %s ! %s ! %s", path, demux,
                           h265 ? "h265parse" : "h264parse", dec);
    if (count_frames(desc, &decoded))
        p.decoded = decoded.buffers;
    g_free(desc);
    g_free(decoded.caps_name);
    return p;
}

static Probe probe_file(const char *path)
{
    return probe_file_with(path, "qtdemux");
}

/* Reads the first n bytes of a file; FALSE when it is shorter. */
static gboolean file_head(const char *path, unsigned char *buf, size_t n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return FALSE;
    size_t got = fread(buf, 1, n, f);
    fclose(f);
    return got == n;
}

/* ISO BMFF (MP4): the first box is "ftyp". */
static gboolean is_mp4(const char *path)
{
    unsigned char h[8];
    return file_head(path, h, sizeof h) && memcmp(h + 4, "ftyp", 4) == 0;
}

/* Matroska: the file starts with the EBML header ID 0x1A45DFA3. */
static gboolean is_matroska(const char *path)
{
    static const unsigned char ebml[4] = {0x1A, 0x45, 0xDF, 0xA3};
    unsigned char h[4];
    return file_head(path, h, sizeof h) && memcmp(h, ebml, 4) == 0;
}

static off_t file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? st.st_size : -1;
}

static gchar *g_dir;

static gchar *out_path(const char *name)
{
    return g_build_filename(g_dir, name, NULL);
}

static GstElement *make_bin(void)
{
    GstElement *bin = gst_element_factory_make("nvvideoencfilesinkbin", NULL);
    CHECK(bin != NULL, "nvvideoencfilesinkbin factory");
    return bin;
}

/* Encodes FRAMES frames with the given settings and checks the file. */
static void check_encode(const char *what, const char *file, guint codec, guint enc_type,
                         const char *format, const char *want_codec)
{
    const char *encoder = strcmp(want_codec, "video/x-h265") == 0 ? "x265enc" : "x264enc";
    if (!have(encoder)) {
        printf("skipped %s: %s not installed\n", what, encoder);
        g_skip++;
        return;
    }
    gchar *path = out_path(file);
    GstElement *bin = make_bin();
    if (!bin) {
        g_free(path);
        return;
    }
    g_object_set(bin, "output-file", path, "codec", codec, "enc-type", enc_type, NULL);
    CHECK(encode(bin, format, "smpte"), what);
    Probe p = probe_file(path);
    CHECK(p.parsed, "qtdemux parses the output file");
    if (!p.codec || strcmp(p.codec, want_codec) != 0)
        fprintf(stderr, "%s: video track %s, want %s\n", what, p.codec ? p.codec : "(none)",
                want_codec);
    CHECK(p.codec && strcmp(p.codec, want_codec) == 0, "video track codec");
    if (p.samples != FRAMES)
        fprintf(stderr, "%s: %d samples, want %d\n", what, p.samples, FRAMES);
    CHECK(p.samples == FRAMES, "one sample per input frame");
    if (p.decoded >= 0)
        CHECK(p.decoded == FRAMES, "the track decodes back to every frame");
    else
        printf("%s: no decoder, decode check not run\n", what);
    g_free(p.codec);
    g_free(path);
}

static void test_properties(void)
{
    GstElement *bin = make_bin();
    if (!bin)
        return;
    GstPad *sink = gst_element_get_static_pad(bin, "sink");
    CHECK(sink != NULL, "always sink pad");
    if (sink)
        gst_object_unref(sink);

    const char *names[] = {"output-file", "bitrate", "codec", "enc-type", "gpu-id", "container"};
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
        CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(bin), names[i]) != NULL, names[i]);

    /* Values the stock apps set read back unchanged. */
    gchar *path = out_path("props.mp4");
    g_object_set(bin, "output-file", path, "bitrate", 4000000, "codec", 1, "enc-type", 1, "gpu-id",
                 0, NULL);
    gchar *got_path = NULL;
    guint bitrate = 0, codec = 9, enc_type = 9, gpu_id = 9, container = 9;
    g_object_get(bin, "output-file", &got_path, "bitrate", &bitrate, "codec", &codec, "enc-type",
                 &enc_type, "gpu-id", &gpu_id, "container", &container, NULL);
    CHECK(g_strcmp0(got_path, path) == 0, "output-file");
    CHECK(bitrate == 4000000, "bitrate");
    CHECK(codec == 1, "codec");
    CHECK(enc_type == 1, "enc-type");
    CHECK(gpu_id == 0, "gpu-id");
    g_object_set(bin, "gpu-id", 1, NULL);
    g_object_get(bin, "gpu-id", &gpu_id, NULL);
    CHECK(gpu_id == 1, "gpu-id 1");
    g_object_set(bin, "container", 1, NULL);
    g_object_get(bin, "container", &container, NULL);
    CHECK(container == 1, "container");
    g_free(got_path);
    g_free(path);

    /* The sink pad stays usable after the codec changes. */
    g_object_set(bin, "codec", 0, NULL);
    sink = gst_element_get_static_pad(bin, "sink");
    CHECK(sink != NULL, "sink pad after codec change");
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(bin);
}

/* bitrate is in bits per second: a lower target gives a smaller file for the
 * same noisy input. */
static void test_bitrate(void)
{
    if (!have("x264enc")) {
        printf("skipped bitrate: x264enc not installed\n");
        g_skip++;
        return;
    }
    const guint rates[] = {100000, 8000000};
    off_t sizes[2] = {-1, -1};
    for (int i = 0; i < 2; i++) {
        gchar *name = g_strdup_printf("bitrate-%u.mp4", rates[i]);
        gchar *path = out_path(name);
        GstElement *bin = make_bin();
        if (bin) {
            g_object_set(bin, "output-file", path, "enc-type", 1, "bitrate", rates[i], NULL);
            CHECK(encode(bin, "I420", "snow"), "bitrate encode");
            sizes[i] = file_size(path);
        }
        g_free(path);
        g_free(name);
    }
    printf("bitrate 100k -> %lld bytes, 8M -> %lld bytes\n", (long long)sizes[0],
           (long long)sizes[1]);
    CHECK(sizes[0] > 0 && sizes[1] > 2 * sizes[0], "higher bitrate, larger file");
}

/* deepstream-bodypose-3d: codec=2 //hevc. The value is accepted, reads back,
 * and the file carries H.265. */
static void test_bodypose_codec(void)
{
    GstElement *bin = make_bin();
    if (!bin)
        return;
    guint codec = 9;
    g_object_set(bin, "codec", 2, NULL);
    g_object_get(bin, "codec", &codec, NULL);
    CHECK(codec == 2, "codec=2 is accepted and reads back");
    gst_object_unref(bin);
    check_encode("H.265 software (codec=2)", "h265-codec2.mp4", 2, 1, "I420", "video/x-h265");
}

/* runtime_source_add_delete: container=2 with test.mkv writes Matroska;
 * container 0 and 1 write MP4. */
static void test_containers(void)
{
    if (!have("x264enc")) {
        printf("skipped containers: x264enc not installed\n");
        g_skip++;
        return;
    }
    const struct {
        guint container;
        const char *file;
        gboolean mkv;
    } cases[] = {{0, "c0.mp4", FALSE},
                 {1, "c1.mp4", FALSE},
                 {2, "test.mkv", TRUE},
                 /* An unknown container number falls back to MP4. */
                 {7, "c7.mp4", FALSE}};
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        gchar *path = out_path(cases[i].file);
        GstElement *bin = make_bin();
        if (!bin) {
            g_free(path);
            continue;
        }
        g_object_set(bin, "container", cases[i].container, "output-file", path, "enc-type", 1,
                     NULL);
        guint got = 9;
        g_object_get(bin, "container", &got, NULL);
        CHECK(got == cases[i].container, "container reads back");
        CHECK(encode(bin, "NV12", "smpte"), cases[i].file);
        if (cases[i].mkv) {
            CHECK(is_matroska(path), "container=2 writes a Matroska file");
            CHECK(!is_mp4(path), "container=2 does not write MP4");
        }
        else {
            CHECK(is_mp4(path), "container 0/1 writes an MP4 file");
        }
        Probe p = probe_file_with(path, cases[i].mkv ? "matroskademux" : "qtdemux");
        CHECK(p.parsed, "the demuxer parses the file");
        CHECK(p.codec && strcmp(p.codec, "video/x-h264") == 0, "container: H.264 track");
        CHECK(p.samples == FRAMES, "container: one sample per input frame");
        if (p.decoded >= 0)
            CHECK(p.decoded == FRAMES, "container: decodes back to every frame");
        g_free(p.codec);
        g_free(path);
    }
}

static int g_gobject_criticals;

static void count_critical(const gchar *domain, GLogLevelFlags level, const gchar *message,
                           gpointer data)
{
    (void)domain;
    (void)level;
    (void)data;
    fprintf(stderr, "critical: %s\n", message);
    g_gobject_criticals++;
}

/* A GStreamer installation without the parser or muxer the bin needs (for
 * example no h265parse) cannot produce the file. The bin must fail visibly:
 * an error on the bus, or no sink pad to link, never a crash or a silent
 * EOS. Runs last: it removes factories from this process's registry. */
static void test_missing_plugins(void)
{
    GstRegistry *registry = gst_registry_get();
    GstPluginFeature *parser = gst_registry_lookup_feature(registry, "h265parse");
    if (parser) {
        gst_registry_remove_feature(registry, parser);
        gst_object_unref(parser);
    }
    gchar *path = out_path("missing-parser.mp4");
    GstElement *bin = make_bin();
    if (bin) {
        g_object_set(bin, "output-file", path, "enc-type", 1, "codec", 1, NULL);
        gboolean ran = TRUE;
        try_encode(bin, "I420", "smpte", &ran);
        CHECK(!ran, "no H.265 parser: the pipeline does not reach EOS");
        Probe p = probe_file(path);
        CHECK(!p.codec || strcmp(p.codec, "video/x-h265") != 0, "no H.265 file written");
        g_free(p.codec);
    }
    g_free(path);

    /* After a codec switch that cannot be built, setting the encoder
     * properties is still a plain property set: no GObject criticals. */
    bin = make_bin();
    if (bin) {
        guint handler =
            g_log_set_handler("GLib-GObject", G_LOG_LEVEL_CRITICAL, count_critical, NULL);
        g_gobject_criticals = 0;
        g_object_set(bin, "codec", 1, NULL);
        g_object_set(bin, "bitrate", 2000000, "enc-type", 0, NULL);
        guint bitrate = 0;
        g_object_get(bin, "bitrate", &bitrate, NULL);
        g_log_remove_handler("GLib-GObject", handler);
        CHECK(g_gobject_criticals == 0, "no criticals after a failed codec switch");
        CHECK(bitrate == 2000000, "bitrate still reads back after a failed codec switch");
        gst_object_unref(bin);
    }

    /* Without a Matroska muxer, container=2 keeps writing a playable MP4. */
    GstPluginFeature *mkvmux = gst_registry_lookup_feature(registry, "matroskamux");
    if (mkvmux) {
        gst_registry_remove_feature(registry, mkvmux);
        gst_object_unref(mkvmux);
    }
    if (have("x264enc")) {
        path = out_path("no-matroskamux.mkv");
        bin = make_bin();
        if (bin) {
            g_object_set(bin, "container", 2, "output-file", path, "enc-type", 1, NULL);
            CHECK(encode(bin, "NV12", "smpte"), "no matroskamux: still encodes");
            CHECK(is_mp4(path), "no matroskamux: the file is MP4");
            Probe p = probe_file(path);
            CHECK(p.samples == FRAMES, "no matroskamux: one sample per input frame");
            g_free(p.codec);
        }
        g_free(path);
    }

    /* Without the H.264 encoder (the default codec) or the MP4 muxer there is
     * nothing to link raw video into. */
    const char *needed[] = {"nvv4l2h264enc", "qtmux"};
    for (size_t i = 0; i < G_N_ELEMENTS(needed); i++) {
        GstPluginFeature *feature = gst_registry_lookup_feature(registry, needed[i]);
        if (feature) {
            gst_registry_remove_feature(registry, feature);
            gst_object_unref(feature);
        }
        bin = make_bin();
        if (bin) {
            /* Choosing a container on such a bin is harmless. */
            g_object_set(bin, "container", 2, NULL);
            GstPad *sink = gst_element_get_static_pad(bin, "sink");
            CHECK(sink == NULL, needed[i]);
            if (sink)
                gst_object_unref(sink);
            gst_object_unref(bin);
        }
    }
}

/* GObject: an unknown property id is reported with a warning and changes
 * nothing. */
static int g_invalid_warnings;

static void count_invalid(const gchar *domain, GLogLevelFlags level, const gchar *message,
                          gpointer data)
{
    (void)domain;
    (void)level;
    (void)data;
    if (strstr(message, "invalid") && strstr(message, "property"))
        g_invalid_warnings++;
}

static void test_invalid_property_id(void)
{
    GstElement *bin = make_bin();
    if (!bin)
        return;
    GObjectClass *k = G_OBJECT_GET_CLASS(bin);
    GParamSpec *pspec = g_object_class_find_property(k, "bitrate");
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    g_value_set_uint(&v, 123);
    /* The warning is logged in the element's own (default) log domain. */
    guint handler = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_invalid, NULL);
    g_invalid_warnings = 0;
    k->set_property(G_OBJECT(bin), 999, &v, pspec);
    k->get_property(G_OBJECT(bin), 999, &v, pspec);
    g_log_remove_handler(NULL, handler);
    CHECK(g_invalid_warnings == 2, "unknown property ids are reported for set and get");
    CHECK(g_value_get_uint(&v) == 123, "get with an unknown id leaves the value alone");
    guint bitrate = 0;
    g_object_get(bin, "bitrate", &bitrate, NULL);
    CHECK(bitrate == 4000000, "set with an unknown id changes no property");
    g_value_unset(&v);
    gst_object_unref(bin);
}

/* GST_PLUGIN_DEFINE exports gst_plugin_<name>_get_desc (GStreamer >= 1.14):
 * the descriptor names the plugin, and its init registers the element. */
static void test_plugin_descriptor(void)
{
    void *module = dlopen(ENCFILESINKBIN_PLUGIN, RTLD_NOW | RTLD_LOCAL);
    CHECK(module != NULL, "open the plugin module");
    if (!module)
        return;
    const GstPluginDesc *(*get_desc)(void) =
        (const GstPluginDesc *(*)(void))dlsym(module, "gst_plugin_nvvideoencfilesinkbin_get_desc");
    CHECK(get_desc != NULL, "plugin exports its descriptor getter");
    const GstPluginDesc *desc = get_desc ? get_desc() : NULL;
    CHECK(desc && strcmp(desc->name, "nvvideoencfilesinkbin") == 0 &&
              desc->major_version == GST_VERSION_MAJOR &&
              desc->minor_version == GST_VERSION_MINOR && desc->plugin_init != NULL,
          "descriptor names nvvideoencfilesinkbin for this GStreamer");
    /* ..._register() registers the same plugin statically (GStreamer >= 1.14). */
    void (*register_plugin)(void) =
        (void (*)(void))dlsym(module, "gst_plugin_nvvideoencfilesinkbin_register");
    CHECK(register_plugin != NULL, "plugin exports its static register function");
    if (register_plugin)
        register_plugin();
    GstElementFactory *factory = gst_element_factory_find("nvvideoencfilesinkbin");
    CHECK(factory != NULL, "the element is registered after register()");
    if (factory)
        gst_object_unref(factory);
    /* Not closed: the element type lives in this module. */
}

/* Stand-in elements for the parser and muxer the bin links. */
static GstStaticPadTemplate g_any_sink =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static GstStaticPadTemplate g_odd_src = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("application/x-not-video"));

/* A "parser" whose output no muxer accepts. */
typedef GstElement OddParser;
typedef GstElementClass OddParserClass;
G_DEFINE_TYPE(OddParser, odd_parser, GST_TYPE_ELEMENT)
static void odd_parser_class_init(OddParserClass *k)
{
    gst_element_class_add_static_pad_template(k, &g_any_sink);
    gst_element_class_add_static_pad_template(k, &g_odd_src);
    gst_element_class_set_static_metadata(k, "odd parser", "Codec/Parser", "stand-in", "tests");
}
static void odd_parser_init(OddParser *e)
{
    gst_element_add_pad(e, gst_pad_new_from_static_template(&g_any_sink, "sink"));
    gst_element_add_pad(e, gst_pad_new_from_static_template(&g_odd_src, "src"));
}

/* A "muxer" with no pads: nothing links to it. */
typedef GstElement PadlessMux;
typedef GstElementClass PadlessMuxClass;
G_DEFINE_TYPE(PadlessMux, padless_mux, GST_TYPE_ELEMENT)
static void padless_mux_class_init(PadlessMuxClass *k)
{
    gst_element_class_set_static_metadata(k, "padless mux", "Codec/Muxer", "stand-in", "tests");
}
static void padless_mux_init(PadlessMux *e)
{
    (void)e;
}

static GstPluginFeature *replace_factory(const char *name, GType standin)
{
    GstRegistry *r = gst_registry_get();
    GstPluginFeature *real = gst_registry_lookup_feature(r, name);
    if (real)
        gst_registry_remove_feature(r, real);
    CHECK(gst_element_register(NULL, name, GST_RANK_PRIMARY, standin), name);
    return real;
}

static void restore_factory(const char *name, GstPluginFeature *real)
{
    GstRegistry *r = gst_registry_get();
    GstPluginFeature *standin = gst_registry_lookup_feature(r, name);
    if (standin) {
        gst_registry_remove_feature(r, standin);
        gst_object_unref(standin);
    }
    if (real)
        gst_registry_add_feature(r, real);
}

/* A parser whose output the muxer refuses leaves nothing to link raw video
 * into, at creation and after a codec switch; the bin stays usable once a
 * working parser is back. */
static void test_parser_that_does_not_link(void)
{
    GstPluginFeature *real = replace_factory("h264parse", odd_parser_get_type());
    GstElement *bin = make_bin();
    if (bin) {
        GstPad *sink = gst_element_get_static_pad(bin, "sink");
        CHECK(sink == NULL, "no sink pad when the parser does not link to the muxer");
        if (sink)
            gst_object_unref(sink);
        gst_object_unref(bin);
    }
    restore_factory("h264parse", real);
    bin = make_bin();
    if (bin) {
        real = replace_factory("h264parse", odd_parser_get_type());
        g_object_set(bin, "codec", 1, NULL);
        g_object_set(bin, "codec", 0, NULL);
        guint codec = 9;
        g_object_get(bin, "codec", &codec, NULL);
        CHECK(codec == 0, "codec reads back after a switch that could not link");
        restore_factory("h264parse", real);
        gst_object_unref(bin);
    }
}

/* container=2 with a Matroska muxer that cannot link: the bin does not write
 * a file it cannot finish; the pipeline does not reach EOS. */
static void test_muxer_that_does_not_link(void)
{
    GstPluginFeature *real = replace_factory("matroskamux", padless_mux_get_type());
    gchar *path = out_path("unlinked-mux.mkv");
    GstElement *bin = make_bin();
    if (bin) {
        g_object_set(bin, "output-file", path, "enc-type", 1, "container", 2, NULL);
        if (have("x264enc")) {
            gboolean ran = TRUE;
            try_encode(bin, "NV12", "smpte", &ran);
            CHECK(!ran, "an unlinked muxer does not reach EOS");
        }
        else {
            gst_object_unref(bin);
        }
    }
    restore_factory("matroskamux", real);
    g_free(path);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!have("nvvideoencfilesinkbin")) {
        fprintf(stderr, "FAIL nvvideoencfilesinkbin is not registered (GST_PLUGIN_PATH)\n");
        return 1;
    }
    if (!have("x264enc") && !have("x265enc"))
        printf("SKIP no software encoder: only the property cases run\n");
    char tmpl[] = "/tmp/encfilesinkbin-XXXXXX";
    g_dir = g_strdup(mkdtemp(tmpl));
    CHECK(g_dir != NULL, "mkdtemp");

    test_properties();
    check_encode("H.264 software, NV12", "h264.mp4", 0, 1, "NV12", "video/x-h264");
    check_encode("H.265 software (codec=1)", "h265.mp4", 1, 1, "I420", "video/x-h265");
    /* enc-type 0 prefers the hardware encoder and still writes a file when
     * only a software one exists. */
    check_encode("H.264 hardware preferred", "hw.mp4", 0, 0, "NV12", "video/x-h264");
    test_bitrate();
    test_bodypose_codec();
    test_containers();

    /* codec switched back and forth before linking: the last value wins. */
    if (have("x264enc")) {
        gchar *path = out_path("switch.mp4");
        GstElement *bin = make_bin();
        if (bin) {
            g_object_set(bin, "output-file", path, "enc-type", 1, "codec", 1, NULL);
            g_object_set(bin, "codec", 0, NULL);
            CHECK(encode(bin, "NV12", "ball"), "encode after codec switch");
            Probe p = probe_file(path);
            CHECK(p.codec && strcmp(p.codec, "video/x-h264") == 0, "last codec wins");
            CHECK(p.samples == FRAMES, "switch: one sample per frame");
            g_free(p.codec);
        }
        g_free(path);
    }

    test_invalid_property_id();
    test_parser_that_does_not_link();
    test_muxer_that_does_not_link();
    test_plugin_descriptor();
    test_missing_plugins();

    gchar *cmd = g_strdup_printf("rm -rf '%s'", g_dir);
    if (system(cmd) != 0)
        fprintf(stderr, "could not remove %s\n", g_dir);
    g_free(cmd);
    g_free(g_dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvvideoencfilesinkbin: ok (%d encode case(s) skipped)\n", g_skip);
    return 0;
}
