/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultiurisrcbin property contract, from the DS 9.1 Gst-nvmultiurisrcbin
 * docs and the Apache creator call sites
 * (gst-nvmultiurisrcbincreator.cpp s_nvmultiurisrcbincreator_set_properties_*):
 *
 *   - every documented property is readable and writable: a value written is
 *     the value read back;
 *   - the nvurisrcbin group (file-loop, latency, rtsp-*, smart-rec-*, ipc-*,
 *     dec-skip-frames, ...) reaches each inner nvurisrcbin;
 *   - the nvstreammux group (max-batch-size -> batch-size,
 *     batched-push-timeout, width, height, live-source, drop-pipeline-eos, ...)
 *     reaches the inner nvstreammux;
 *   - uri-list / sensor-id-list / sensor-name-list are comma separated and
 *     mapped one to one by position.
 *
 * Needs nvurisrcbin + nvstreammux on GST_PLUGIN_PATH; SKIPs otherwise.
 * Sources stay in READY, so no media or decoder is needed.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

/* A valid value of `ps` that differs from its default. */
static gboolean other_value(GParamSpec *ps, GValue *v)
{
    GType t = G_PARAM_SPEC_VALUE_TYPE(ps);

    g_value_init(v, t);
    if (t == G_TYPE_BOOLEAN) {
        g_value_set_boolean(v, !G_PARAM_SPEC_BOOLEAN(ps)->default_value);
    }
    else if (t == G_TYPE_UINT) {
        GParamSpecUInt *p = G_PARAM_SPEC_UINT(ps);
        g_value_set_uint(v, p->default_value < p->maximum ? p->default_value + 1
                                                          : p->default_value - 1);
    }
    else if (t == G_TYPE_INT) {
        GParamSpecInt *p = G_PARAM_SPEC_INT(ps);
        g_value_set_int(v, p->default_value < p->maximum ? p->default_value + 1
                                                         : p->default_value - 1);
    }
    else if (t == G_TYPE_UINT64) {
        GParamSpecUInt64 *p = G_PARAM_SPEC_UINT64(ps);
        g_value_set_uint64(v, p->default_value < p->maximum ? p->default_value + 1
                                                            : p->default_value - 1);
    }
    else if (t == G_TYPE_STRING) {
        /* "port" is the REST port number as a string. */
        if (strcmp(ps->name, "port") == 0)
            g_value_set_string(v, "18123");
        else {
            gchar *s = g_strdup_printf("value-of-%s", ps->name);
            g_value_take_string(v, s);
        }
    }
    else if (G_TYPE_IS_ENUM(t)) {
        GParamSpecEnum *p = G_PARAM_SPEC_ENUM(ps);
        guint i;
        for (i = 0; i < p->enum_class->n_values; i++) {
            if (p->enum_class->values[i].value != p->default_value) {
                g_value_set_enum(v, p->enum_class->values[i].value);
                return TRUE;
            }
        }
        return FALSE;
    }
    else {
        return FALSE;
    }
    return TRUE;
}

/* Every property declared by the element reads back what was written. */
static void test_every_property_roundtrips(void)
{
    GstElement *e = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GParamSpec **props;
    guint n = 0, i, checked = 0;

    CHECK(e != NULL, "nvmultiurisrcbin factory");
    if (!e)
        return;
    props = g_object_class_list_properties(G_OBJECT_GET_CLASS(e), &n);
    for (i = 0; i < n; i++) {
        GParamSpec *ps = props[i];
        GValue want = G_VALUE_INIT, got = G_VALUE_INIT;

        if (ps->owner_type != G_OBJECT_TYPE(e))
            continue; /* GstObject / GstBin properties */
        if (!(ps->flags & G_PARAM_WRITABLE) || !(ps->flags & G_PARAM_READABLE)) {
            CHECK(FALSE, ps->name); /* DS documents all of them as read/write */
            continue;
        }
        if (!other_value(ps, &want)) {
            CHECK(FALSE, ps->name);
            g_value_unset(&want);
            continue;
        }
        g_object_set_property(G_OBJECT(e), ps->name, &want);
        g_value_init(&got, G_PARAM_SPEC_VALUE_TYPE(ps));
        g_object_get_property(G_OBJECT(e), ps->name, &got);
        if (gst_value_compare(&want, &got) != GST_VALUE_EQUAL) {
            gchar *a = gst_value_serialize(&want), *b = gst_value_serialize(&got);
            fprintf(stderr, "  %s: wrote %s, read %s\n", ps->name, a, b);
            g_free(a);
            g_free(b);
            CHECK(FALSE, ps->name);
        }
        checked++;
        g_value_unset(&want);
        g_value_unset(&got);
    }
    g_free(props);
    CHECK(checked >= 70, "all DS properties checked");
    printf("roundtrip: %u properties\n", checked);
    gst_object_unref(e);
}

static GstElement *first_child(GstElement *bin, const char *factory)
{
    GstIterator *it = gst_bin_iterate_elements(GST_BIN(bin));
    GValue v = G_VALUE_INIT;
    GstElement *found = NULL;

    while (!found && gst_iterator_next(it, &v) == GST_ITERATOR_OK) {
        GstElement *el = g_value_get_object(&v);
        GstElementFactory *f = gst_element_get_factory(el);
        if (f && g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)), factory) == 0)
            found = gst_object_ref(el);
        g_value_reset(&v);
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return found;
}

/* Inner property `prop` of `el` serializes to `want` (skipped when the
 * inner element does not have that property). */
static void check_inner(GstElement *el, const char *prop, const char *want, const char *what)
{
    GParamSpec *ps;
    GValue v = G_VALUE_INIT;
    gchar *got;

    if (!el)
        return;
    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(el), prop);
    if (!ps) {
        printf("note: %s has no %s\n", GST_OBJECT_NAME(el), prop);
        return;
    }
    g_value_init(&v, ps->value_type);
    g_object_get_property(G_OBJECT(el), prop, &v);
    if (G_VALUE_HOLDS_ENUM(&v))
        got = g_strdup_printf("%d", g_value_get_enum(&v));
    else
        got = gst_value_serialize(&v);
    if (g_strcmp0(got, want) != 0) {
        fprintf(stderr, "  %s %s: got %s want %s\n", what, prop, got, want);
        CHECK(FALSE, what);
    }
    g_free(got);
    g_value_unset(&v);
}

typedef struct {
    const char *bin_prop;
    const char *bin_value; /* gst-launch string form */
    const char *inner_prop;
    const char *inner_value; /* serialized inner value (enums as numbers) */
} PassThrough;

/* gst-nvmultiurisrcbincreator.cpp: nvurisrcbin property group. */
static const PassThrough k_uribin[] = {
    {"file-loop", "true", "file-loop", "true"},
    {"disable-audio", "false", "disable-audio", "false"},
    {"gpu-id", "0", "gpu-id", "0"},
    {"num-extra-surfaces", "5", "num-extra-surfaces", "5"},
    {"cudadec-memtype", "memtype_pinned", "cudadec-memtype", "1"},
    {"drop-frame-interval", "3", "drop-frame-interval", "3"},
    {"drop-on-latency", "false", "drop-on-latency", "false"},
    {"dec-skip-frames", "decode_key", "dec-skip-frames", "2"},
    {"buffer-mode", "slave", "buffer-mode", "1"},
    {"select-rtp-protocol", "rtp-tcp", "select-rtp-protocol", "4"},
    {"leaky", "downstream-leak", "leaky", "2"},
    {"max-size-buffers", "17", "max-size-buffers", "17"},
    {"disable-passthrough", "true", "disable-passthrough", "true"},
    {"low-latency-mode", "true", "low-latency-mode", "true"},
    {"latency", "250", "latency", "250"},
    {"udp-buffer-size", "65536", "udp-buffer-size", "65536"},
    {"rtsp-reconnect-interval", "7", "rtsp-reconnect-interval", "7"},
    {"init-rtsp-reconnect-interval", "3", "init-rtsp-reconnect-interval", "3"},
    {"rtsp-reconnect-attempts", "4", "rtsp-reconnect-attempts", "4"},
    {"extract-sei-type5-data-dec", "true", "extract-sei-type5-data", "true"},
    {"sei-uuid", "uuid-x", "sei-uuid", "uuid-x"},
    {"simulate-fps-interval-ms", "40", "simulate-fps-interval-ms", "40"},
    {"smart-record", "smart-rec-multi", "smart-record", "2"},
    {"smart-rec-dir-path", "/tmp/ms-sr", "smart-rec-dir-path", "/tmp/ms-sr"},
    {"smart-rec-file-prefix", "ms_prefix", "smart-rec-file-prefix", "ms_prefix"},
    {"smart-rec-cache", "9", "smart-rec-cache", "9"},
    {"smart-rec-mode", "smart-rec-mode-video", "smart-rec-mode", "1"},
    {"smart-rec-container", "smart-rec-mkv", "smart-rec-container", "1"},
    {"smart-rec-default-duration", "11", "smart-rec-default-duration", "11"},
    {"ipc-socket-path", "/tmp/ms-ipc.sock", "ipc-socket-path", "/tmp/ms-ipc.sock"},
    {"ipc-buffer-timestamp-copy", "true", "ipc-buffer-timestamp-copy", "true"},
    {"ipc-connection-attempts", "6", "ipc-connection-attempts", "6"},
    {"ipc-connection-interval", "2000000", "ipc-connection-interval", "2000000"},
};

/* nvstreammux property group. */
static const PassThrough k_mux[] = {
    {"max-batch-size", "3", "batch-size", "3"},
    {"batched-push-timeout", "40000", "batched-push-timeout", "40000"},
    {"width", "320", "width", "320"},
    {"height", "240", "height", "240"},
    {"live-source", "true", "live-source", "true"},
    {"sync-inputs", "true", "sync-inputs", "true"},
    {"drop-pipeline-eos", "true", "drop-pipeline-eos", "true"},
    {"frame-num-reset-on-eos", "true", "frame-num-reset-on-eos", "true"},
    {"frame-num-reset-on-stream-reset", "true", "frame-num-reset-on-stream-reset", "true"},
    {"num-surfaces-per-frame", "2", "num-surfaces-per-frame", "2"},
    {"buffer-pool-size", "8", "buffer-pool-size", "8"},
    {"enable-padding", "true", "enable-padding", "true"},
    {"max-latency", "5000", "max-latency", "5000"},
    {"attach-sys-ts", "false", "attach-sys-ts", "false"},
    {"frame-duration", "33", "frame-duration", "33"},
    {"async-process", "false", "async-process", "false"},
    {"extract-sei-type5-data", "true", "extract-sei-type5-data", "true"},
    {"sort-batch", "true", "sort-batch", "true"},
    {"cache-buffer", "true", "cache-buffer", "true"},
    {"cache-buffer-timeout", "1000", "cache-buffer-timeout", "1000"},
    {"extract-sei-sim-time", "true", "extract-sei-sim-time", "true"},
    {"align-first-buffer", "true", "align-first-buffer", "true"},
    {"sync-inputs-ntp", "100", "sync-inputs-ntp", "100"},
    {"drop-backward-sei", "true", "drop-backward-sei", "true"},
};

/* Mux knobs whose inner value type varies (int vs enum) are checked as
 * numbers only when the mux exposes them as plain ints. */
static const PassThrough k_mux_numeric[] = {
    {"nvbuf-memory-type", "2", "nvbuf-memory-type", "2"},
    {"compute-hw", "1", "compute-hw", "1"},
    {"interpolation-method", "3", "interpolation-method", "3"},
};

static void test_pass_through(void)
{
    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstElement *uribin, *mux;
    gchar *uri = NULL;
    guint i;

    CHECK(bin != NULL, "nvmultiurisrcbin factory");
    if (!bin)
        return;
    g_object_set(bin, "uri-list", "file:///nonexistent/ms-props/a.mp4", "sensor-id-list", "camP",
                 "port", "0", NULL);
    for (i = 0; i < G_N_ELEMENTS(k_uribin); i++)
        gst_util_set_object_arg(G_OBJECT(bin), k_uribin[i].bin_prop, k_uribin[i].bin_value);
    for (i = 0; i < G_N_ELEMENTS(k_mux); i++)
        gst_util_set_object_arg(G_OBJECT(bin), k_mux[i].bin_prop, k_mux[i].bin_value);
    for (i = 0; i < G_N_ELEMENTS(k_mux_numeric); i++)
        gst_util_set_object_arg(G_OBJECT(bin), k_mux_numeric[i].bin_prop,
                                k_mux_numeric[i].bin_value);
    CHECK(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "pass-through bin READY");

    uribin = first_child(bin, "nvurisrcbin");
    mux = first_child(bin, "nvstreammux");
    CHECK(uribin != NULL, "inner nvurisrcbin");
    CHECK(mux != NULL, "inner nvstreammux");
    if (uribin) {
        g_object_get(uribin, "uri", &uri, NULL);
        CHECK(g_strcmp0(uri, "file:///nonexistent/ms-props/a.mp4") == 0, "uri reaches nvurisrcbin");
        g_free(uri);
        check_inner(uribin, "source-id", "0", "first source has source-id 0");
        for (i = 0; i < G_N_ELEMENTS(k_uribin); i++)
            check_inner(uribin, k_uribin[i].inner_prop, k_uribin[i].inner_value,
                        k_uribin[i].bin_prop);
        gst_object_unref(uribin);
    }
    if (mux) {
        for (i = 0; i < G_N_ELEMENTS(k_mux); i++)
            check_inner(mux, k_mux[i].inner_prop, k_mux[i].inner_value, k_mux[i].bin_prop);
        for (i = 0; i < G_N_ELEMENTS(k_mux_numeric); i++)
            check_inner(mux, k_mux_numeric[i].inner_prop, k_mux_numeric[i].inner_value,
                        k_mux_numeric[i].bin_prop);
        gst_object_unref(mux);
    }
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);
}

/* With every property at its default the inner nvstreammux still gets a
 * usable configuration: a finite batched-push-timeout and the default
 * max-batch-size (30) as batch-size. */
static void test_default_push_timeout(void)
{
    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstElement *mux;
    gint bpt = 0;
    guint batch = 0;

    if (!bin)
        return;
    CHECK(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS, "default READY");
    mux = first_child(bin, "nvstreammux");
    CHECK(mux != NULL, "inner nvstreammux");
    if (mux) {
        g_object_get(mux, "batched-push-timeout", &bpt, "batch-size", &batch, NULL);
        CHECK(bpt > 0, "mux batched-push-timeout is finite");
        CHECK(batch == 30, "mux batch-size is max-batch-size (30)");
        gst_object_unref(mux);
    }
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);
}

/* nvstreammux documents frame-duration -1 as "disables frame rate based NTP
 * timestamp correction"; on its guint64 property that is G_MAXUINT64
 * (GST_CLOCK_TIME_NONE, its default). The bin's gint -1 must arrive as that,
 * and a large max-latency must arrive unchanged. */
static void test_mux_widened_values(void)
{
    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstElement *mux;
    guint64 frame_duration = 0, max_latency = 0;

    if (!bin)
        return;
    g_object_set(bin, "frame-duration", -1, "max-latency", 4000000000u, NULL);
    CHECK(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "widened values READY");
    mux = first_child(bin, "nvstreammux");
    CHECK(mux != NULL, "inner nvstreammux");
    if (mux) {
        g_object_get(mux, "frame-duration", &frame_duration, "max-latency", &max_latency, NULL);
        if (frame_duration != G_MAXUINT64)
            fprintf(stderr, "  frame-duration: got %" G_GUINT64_FORMAT "\n", frame_duration);
        CHECK(frame_duration == G_MAXUINT64, "frame-duration -1 disables correction on the mux");
        CHECK(max_latency == 4000000000u, "max-latency reaches the mux unchanged");
        gst_object_unref(mux);
    }
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);
}

static void collect_adds(GstBus *bus, guint want, guint *ids, gchar **sids, gchar **names)
{
    guint n = 0;

    while (n < want) {
        GstMessage *m = gst_bus_timed_pop_filtered(bus, GST_SECOND, GST_MESSAGE_ELEMENT);
        const GstStructure *s;
        if (!m)
            break;
        s = gst_message_get_structure(m);
        if (s && gst_structure_has_name(s, "stream-add")) {
            gst_structure_get_uint(s, "source-id", &ids[n]);
            sids[n] = g_strdup(gst_structure_get_string(s, "sensor-id"));
            names[n] = g_strdup(gst_structure_get_string(s, "sensor-name"));
            n++;
        }
        gst_message_unref(m);
    }
}

/* Comma separated lists: entries are trimmed, empty uri entries add no
 * source, and sensor ids / names map by position in uri-list. Lists shorter
 * than uri-list leave the later sources without an id / name. */
static void test_csv_lists(void)
{
    GstElement *pipe = gst_pipeline_new(NULL);
    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstBus *bus;
    guint ids[4] = {99, 99, 99, 99};
    gchar *sids[4] = {NULL}, *names[4] = {NULL};
    guint i;

    if (!bin) {
        gst_object_unref(pipe);
        return;
    }
    gst_bin_add(GST_BIN(pipe), bin);
    g_object_set(pipe, "auto-flush-bus", FALSE, NULL);
    /* The last uri-list written is the one used. */
    g_object_set(bin, "uri-list", "file:///nonexistent/ms-props/old.mp4", NULL);
    g_object_set(bin, "uri-list",
                 " file:///nonexistent/ms-props/a.mp4 , ,file:///nonexistent/ms-props/c.mp4",
                 "sensor-id-list", "s0, s1 ,s2", "sensor-name-list", "n0", "port", "0", NULL);
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS, "csv READY");
    collect_adds(bus, 3, ids, sids, names);
    CHECK(ids[0] == 0 && g_strcmp0(sids[0], "s0") == 0 && g_strcmp0(names[0], "n0") == 0,
          "first uri: id 0, sensor s0, name n0");
    CHECK(ids[1] == 1 && g_strcmp0(sids[1], "s2") == 0 && names[1] == NULL,
          "third uri keeps its position: sensor s2, no name");
    CHECK(ids[2] == 99, "the empty uri entry added no source");
    for (i = 0; i < 4; i++) {
        g_free(sids[i]);
        g_free(names[i]);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

/* With sensorID-padID-mapping the source id is the number in the sensor id;
 * a uri-list entry whose number is taken is not added, the others are. An
 * empty uri-list adds nothing. */
static void test_mapping_collision_and_empty(void)
{
    GstElement *pipe = gst_pipeline_new(NULL);
    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstBus *bus;
    guint ids[4] = {99, 99, 99, 99};
    gchar *sids[4] = {NULL}, *names[4] = {NULL};
    guint i;

    if (!bin) {
        gst_object_unref(pipe);
        return;
    }
    gst_bin_add(GST_BIN(pipe), bin);
    g_object_set(pipe, "auto-flush-bus", FALSE, NULL);
    g_object_set(bin, "sensorID-padID-mapping", TRUE, "uri-list",
                 "file:///nonexistent/ms-props/a.mp4,file:///nonexistent/ms-props/b.mp4,"
                 "file:///nonexistent/ms-props/c.mp4",
                 "sensor-id-list", "cam2,other2,cam5", "port", "0", NULL);
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "mapping READY");
    collect_adds(bus, 3, ids, sids, names);
    CHECK(ids[0] == 2 && g_strcmp0(sids[0], "cam2") == 0, "cam2 -> source 2");
    CHECK(ids[1] == 5 && g_strcmp0(sids[1], "cam5") == 0, "other2 skipped, cam5 -> source 5");
    CHECK(ids[2] == 99, "colliding sensor id added no source");
    for (i = 0; i < 4; i++) {
        g_free(sids[i]);
        g_free(names[i]);
        sids[i] = names[i] = NULL;
        ids[i] = 99;
    }
    gst_element_set_state(pipe, GST_STATE_NULL);

    g_object_set(bin, "sensorID-padID-mapping", FALSE, "uri-list", "", NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS, "empty READY");
    collect_adds(bus, 1, ids, sids, names);
    CHECK(ids[0] == 99, "empty uri-list adds no source");
    g_free(sids[0]);
    g_free(names[0]);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

/* "port" is a number string; "0" (and anything that is not a number)
 * leaves the REST server off. */
static void test_port_strings(void)
{
    GstElement *e = gst_element_factory_make("nvmultiurisrcbin", NULL);
    const char *in[] = {"", "abc"};
    guint i;

    if (!e)
        return;
    for (i = 0; i < G_N_ELEMENTS(in); i++) {
        gchar *port = NULL;
        guint http_port = 1;
        g_object_set(e, "port", "9000", NULL);
        g_object_set(e, "port", in[i], NULL);
        g_object_get(e, "port", &port, "http-port", &http_port, NULL);
        CHECK(g_strcmp0(port, "0") == 0 && http_port == 0, "non-number port means REST off");
        g_free(port);
    }
    gst_object_unref(e);
}

/* max-batch-size is the maximum number of sources: uri-list entries past
 * it are not added. */
static void test_uri_list_capped_by_max_batch(void)
{
    GstElement *pipe = gst_pipeline_new(NULL);
    GstElement *bin = gst_element_factory_make("nvmultiurisrcbin", NULL);
    GstBus *bus;
    guint ids[4] = {99, 99, 99, 99};
    gchar *sids[4] = {NULL}, *names[4] = {NULL};
    guint i;

    if (!bin) {
        gst_object_unref(pipe);
        return;
    }
    gst_bin_add(GST_BIN(pipe), bin);
    g_object_set(pipe, "auto-flush-bus", FALSE, NULL);
    g_object_set(bin, "max-batch-size", 1u, "uri-list",
                 "file:///nonexistent/ms-props/a.mp4,file:///nonexistent/ms-props/b.mp4",
                 "sensor-id-list", "c0,c1", "port", "0", NULL);
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS, "cap READY");
    collect_adds(bus, 2, ids, sids, names);
    CHECK(ids[0] == 0 && g_strcmp0(sids[0], "c0") == 0, "first uri added");
    CHECK(ids[1] == 99, "uri past max-batch-size not added");
    for (i = 0; i < 4; i++) {
        g_free(sids[i]);
        g_free(names[i]);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    if (!have_factory("nvmultiurisrcbin")) {
        printf("SKIP nvmultiurisrcbin factory missing (GST_PLUGIN_PATH?)\n");
        return 0;
    }
    test_every_property_roundtrips();
    test_port_strings();
    if (!have_factory("nvurisrcbin") || !have_factory("nvstreammux")) {
        printf("SKIP no nvurisrcbin / nvstreammux\n");
        return g_fail ? 1 : 0;
    }
    test_pass_through();
    test_default_push_timeout();
    test_mux_widened_values();
    test_csv_lists();
    test_mapping_collision_and_empty();
    test_uri_list_capped_by_max_batch();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultiurisrcbin props ok\n");
    return 0;
}
