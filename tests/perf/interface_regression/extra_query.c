/* SPDX-License-Identifier: Apache-2.0 */
/* Public query round trips with host-only tokens and GStreamer values. */
#include "gst-nvquery.h"
#include "gst-nvquery-internal.h"
#include <assert.h>
#include <dlfcn.h>
#include <string.h>
static __typeof__(&gst_nvquery_nppstream_new) p_gst_nvquery_nppstream_new;
static __typeof__(&gst_nvquery_is_nppstream) p_gst_nvquery_is_nppstream;
static __typeof__(&gst_nvquery_nppstream_set) p_gst_nvquery_nppstream_set;
static __typeof__(&gst_nvquery_nppstream_parse) p_gst_nvquery_nppstream_parse;
static __typeof__(&gst_nvquery_resolution_new) p_gst_nvquery_resolution_new;
static __typeof__(&gst_nvquery_is_resolution) p_gst_nvquery_is_resolution;
static __typeof__(&gst_nvquery_resolution_set) p_gst_nvquery_resolution_set;
static __typeof__(&gst_nvquery_resolution_parse) p_gst_nvquery_resolution_parse;
static __typeof__(&gst_nvquery_stream_caps_new) p_gst_nvquery_stream_caps_new;
static __typeof__(&gst_nvquery_is_stream_caps) p_gst_nvquery_is_stream_caps;
static __typeof__(&gst_nvquery_stream_caps_set) p_gst_nvquery_stream_caps_set;
static __typeof__(&gst_nvquery_stream_caps_parse) p_gst_nvquery_stream_caps_parse;
static __typeof__(&gst_nvquery_stream_caps_parse_streamid) p_gst_nvquery_stream_caps_parse_streamid;
static __typeof__(&gst_nvquery_num_surfaces_per_buffer_new)
    p_gst_nvquery_num_surfaces_per_buffer_new;
static __typeof__(&gst_nvquery_is_num_surfaces_per_buffer) p_gst_nvquery_is_num_surfaces_per_buffer;
static __typeof__(&gst_nvquery_num_surfaces_per_buffer_set)
    p_gst_nvquery_num_surfaces_per_buffer_set;
static __typeof__(&gst_nvquery_num_surfaces_per_buffer_parse)
    p_gst_nvquery_num_surfaces_per_buffer_parse;
static __typeof__(&gst_nvquery_uri_from_streamid_new) p_gst_nvquery_uri_from_streamid_new;
static __typeof__(&gst_nvquery_is_uri_from_streamid) p_gst_nvquery_is_uri_from_streamid;
static __typeof__(&gst_nvquery_uri_from_streamid_set) p_gst_nvquery_uri_from_streamid_set;
static __typeof__(&gst_nvquery_uri_from_streamid_parse) p_gst_nvquery_uri_from_streamid_parse;
static __typeof__(&gst_nvquery_uri_from_streamid_parse_streamid)
    p_gst_nvquery_uri_from_streamid_parse_streamid;
static __typeof__(&gst_nvquery_sourceid_new) p_gst_nvquery_sourceid_new;
static __typeof__(&gst_nvquery_is_sourceid) p_gst_nvquery_is_sourceid;
static __typeof__(&gst_nvquery_sourceid_set) p_gst_nvquery_sourceid_set;
static __typeof__(&gst_nvquery_sourceid_parse) p_gst_nvquery_sourceid_parse;
static __typeof__(&gst_nvquery_text_embedding_new) p_gst_nvquery_text_embedding_new;
static __typeof__(&gst_nvquery_is_text_embedding) p_gst_nvquery_is_text_embedding;
static __typeof__(&gst_nvquery_text_embedding_set) p_gst_nvquery_text_embedding_set;
static __typeof__(&gst_nvquery_text_embedding_parse) p_gst_nvquery_text_embedding_parse;
static __typeof__(&gst_nvquery_text_embedding_parse_request)
    p_gst_nvquery_text_embedding_parse_request;
static __typeof__(&gst_nvquery_image_embedding_new) p_gst_nvquery_image_embedding_new;
static __typeof__(&gst_nvquery_is_image_embedding) p_gst_nvquery_is_image_embedding;
static __typeof__(&gst_nvquery_image_embedding_set) p_gst_nvquery_image_embedding_set;
static __typeof__(&gst_nvquery_image_embedding_parse) p_gst_nvquery_image_embedding_parse;
static __typeof__(&gst_nvquery_image_embedding_parse_request)
    p_gst_nvquery_image_embedding_parse_request;
static const char *perf_names[] = {"gst_nvquery_nppstream_new",
                                   "gst_nvquery_is_nppstream",
                                   "gst_nvquery_nppstream_set",
                                   "gst_nvquery_nppstream_parse",
                                   "gst_nvquery_resolution_new",
                                   "gst_nvquery_is_resolution",
                                   "gst_nvquery_resolution_set",
                                   "gst_nvquery_resolution_parse",
                                   "gst_nvquery_stream_caps_new",
                                   "gst_nvquery_is_stream_caps",
                                   "gst_nvquery_stream_caps_set",
                                   "gst_nvquery_stream_caps_parse",
                                   "gst_nvquery_stream_caps_parse_streamid",
                                   "gst_nvquery_num_surfaces_per_buffer_new",
                                   "gst_nvquery_is_num_surfaces_per_buffer",
                                   "gst_nvquery_num_surfaces_per_buffer_set",
                                   "gst_nvquery_num_surfaces_per_buffer_parse",
                                   "gst_nvquery_uri_from_streamid_new",
                                   "gst_nvquery_is_uri_from_streamid",
                                   "gst_nvquery_uri_from_streamid_set",
                                   "gst_nvquery_uri_from_streamid_parse",
                                   "gst_nvquery_uri_from_streamid_parse_streamid",
                                   "gst_nvquery_sourceid_new",
                                   "gst_nvquery_is_sourceid",
                                   "gst_nvquery_sourceid_set",
                                   "gst_nvquery_sourceid_parse",
                                   "gst_nvquery_text_embedding_new",
                                   "gst_nvquery_is_text_embedding",
                                   "gst_nvquery_text_embedding_set",
                                   "gst_nvquery_text_embedding_parse",
                                   "gst_nvquery_text_embedding_parse_request",
                                   "gst_nvquery_image_embedding_new",
                                   "gst_nvquery_is_image_embedding",
                                   "gst_nvquery_image_embedding_set",
                                   "gst_nvquery_image_embedding_parse",
                                   "gst_nvquery_image_embedding_parse_request"};
static const int perf_serial = 0;
struct perf_fixture {
    GstQuery *q;
    GstCaps *caps;
    GstStructure *str;
    GValue data;
    const GValue *parsed;
    const gchar *id, *model, *input;
    guint a, b;
    guint64 created;
    gpointer token;
    gboolean ok, bbox;
    gdouble left, top, width, height;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
    p_gst_nvquery_nppstream_new = dlsym(RTLD_DEFAULT, "gst_nvquery_nppstream_new");
    p_gst_nvquery_is_nppstream = dlsym(RTLD_DEFAULT, "gst_nvquery_is_nppstream");
    p_gst_nvquery_nppstream_set = dlsym(RTLD_DEFAULT, "gst_nvquery_nppstream_set");
    p_gst_nvquery_nppstream_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_nppstream_parse");
    p_gst_nvquery_resolution_new = dlsym(RTLD_DEFAULT, "gst_nvquery_resolution_new");
    p_gst_nvquery_is_resolution = dlsym(RTLD_DEFAULT, "gst_nvquery_is_resolution");
    p_gst_nvquery_resolution_set = dlsym(RTLD_DEFAULT, "gst_nvquery_resolution_set");
    p_gst_nvquery_resolution_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_resolution_parse");
    p_gst_nvquery_stream_caps_new = dlsym(RTLD_DEFAULT, "gst_nvquery_stream_caps_new");
    p_gst_nvquery_is_stream_caps = dlsym(RTLD_DEFAULT, "gst_nvquery_is_stream_caps");
    p_gst_nvquery_stream_caps_set = dlsym(RTLD_DEFAULT, "gst_nvquery_stream_caps_set");
    p_gst_nvquery_stream_caps_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_stream_caps_parse");
    p_gst_nvquery_stream_caps_parse_streamid =
        dlsym(RTLD_DEFAULT, "gst_nvquery_stream_caps_parse_streamid");
    p_gst_nvquery_num_surfaces_per_buffer_new =
        dlsym(RTLD_DEFAULT, "gst_nvquery_num_surfaces_per_buffer_new");
    p_gst_nvquery_is_num_surfaces_per_buffer =
        dlsym(RTLD_DEFAULT, "gst_nvquery_is_num_surfaces_per_buffer");
    p_gst_nvquery_num_surfaces_per_buffer_set =
        dlsym(RTLD_DEFAULT, "gst_nvquery_num_surfaces_per_buffer_set");
    p_gst_nvquery_num_surfaces_per_buffer_parse =
        dlsym(RTLD_DEFAULT, "gst_nvquery_num_surfaces_per_buffer_parse");
    p_gst_nvquery_uri_from_streamid_new = dlsym(RTLD_DEFAULT, "gst_nvquery_uri_from_streamid_new");
    p_gst_nvquery_is_uri_from_streamid = dlsym(RTLD_DEFAULT, "gst_nvquery_is_uri_from_streamid");
    p_gst_nvquery_uri_from_streamid_set = dlsym(RTLD_DEFAULT, "gst_nvquery_uri_from_streamid_set");
    p_gst_nvquery_uri_from_streamid_parse =
        dlsym(RTLD_DEFAULT, "gst_nvquery_uri_from_streamid_parse");
    p_gst_nvquery_uri_from_streamid_parse_streamid =
        dlsym(RTLD_DEFAULT, "gst_nvquery_uri_from_streamid_parse_streamid");
    p_gst_nvquery_sourceid_new = dlsym(RTLD_DEFAULT, "gst_nvquery_sourceid_new");
    p_gst_nvquery_is_sourceid = dlsym(RTLD_DEFAULT, "gst_nvquery_is_sourceid");
    p_gst_nvquery_sourceid_set = dlsym(RTLD_DEFAULT, "gst_nvquery_sourceid_set");
    p_gst_nvquery_sourceid_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_sourceid_parse");
    p_gst_nvquery_text_embedding_new = dlsym(RTLD_DEFAULT, "gst_nvquery_text_embedding_new");
    p_gst_nvquery_is_text_embedding = dlsym(RTLD_DEFAULT, "gst_nvquery_is_text_embedding");
    p_gst_nvquery_text_embedding_set = dlsym(RTLD_DEFAULT, "gst_nvquery_text_embedding_set");
    p_gst_nvquery_text_embedding_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_text_embedding_parse");
    p_gst_nvquery_text_embedding_parse_request =
        dlsym(RTLD_DEFAULT, "gst_nvquery_text_embedding_parse_request");
    p_gst_nvquery_image_embedding_new = dlsym(RTLD_DEFAULT, "gst_nvquery_image_embedding_new");
    p_gst_nvquery_is_image_embedding = dlsym(RTLD_DEFAULT, "gst_nvquery_is_image_embedding");
    p_gst_nvquery_image_embedding_set = dlsym(RTLD_DEFAULT, "gst_nvquery_image_embedding_set");
    p_gst_nvquery_image_embedding_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_image_embedding_parse");
    p_gst_nvquery_image_embedding_parse_request =
        dlsym(RTLD_DEFAULT, "gst_nvquery_image_embedding_parse_request");
}
static size_t kind(size_t w)
{
    const size_t ends[] = {4, 8, 13, 17, 22, 26, 31, 36};
    for (size_t k = 0; k < 8; k++)
        if (w < ends[k])
            return k;
    assert(0);
    return 0;
}
static size_t op(size_t w)
{
    const size_t starts[] = {0, 4, 8, 13, 17, 22, 26, 31};
    return w - starts[kind(w)];
}
static GstQuery *create(struct perf_fixture *f, size_t k)
{
    (void)f;
    switch (k) {
        case 0:
            return p_gst_nvquery_nppstream_new();
        case 1:
            return p_gst_nvquery_resolution_new();
        case 2:
            return p_gst_nvquery_stream_caps_new(7);
        case 3:
            return p_gst_nvquery_num_surfaces_per_buffer_new();
        case 4:
            return p_gst_nvquery_uri_from_streamid_new(7);
        case 5:
            return p_gst_nvquery_sourceid_new();
        case 6:
            return p_gst_nvquery_text_embedding_new("cpu-input", "cpu-model");
        case 7:
            return p_gst_nvquery_image_embedding_new("/tmp/cpu-image.png", "cpu-model", TRUE, 1.,
                                                     2., 32., 24.);
        default:
            assert(0);
            return NULL;
    }
}
static void set(struct perf_fixture *f, size_t k)
{
    switch (k) {
        case 0:
            p_gst_nvquery_nppstream_set(f->q, f);
            break;
        case 1:
            p_gst_nvquery_resolution_set(f->q, 320, 240);
            break;
        case 2:
            p_gst_nvquery_stream_caps_set(f->q, f->caps);
            break;
        case 3:
            p_gst_nvquery_num_surfaces_per_buffer_set(f->q, 4);
            break;
        case 4:
            p_gst_nvquery_uri_from_streamid_set(f->q, "file:///tmp/cpu-input.mp4");
            break;
        case 5:
            p_gst_nvquery_sourceid_set(f->q, 7);
            break;
        case 6:
            p_gst_nvquery_text_embedding_set(f->q, "cpu-id", 42, "cpu-model", &f->data);
            break;
        case 7:
            p_gst_nvquery_image_embedding_set(f->q, "cpu-id", 42, "cpu-model", &f->data);
            break;
    }
}
static gboolean parse(struct perf_fixture *f, size_t k)
{
    switch (k) {
        case 0:
            return p_gst_nvquery_nppstream_parse(f->q, &f->token);
        case 1:
            return p_gst_nvquery_resolution_parse(f->q, &f->a, &f->b);
        case 2:
            return p_gst_nvquery_stream_caps_parse(f->q, &f->str);
        case 3:
            return p_gst_nvquery_num_surfaces_per_buffer_parse(f->q, &f->a);
        case 4:
            return p_gst_nvquery_uri_from_streamid_parse(f->q, &f->input);
        case 5:
            return p_gst_nvquery_sourceid_parse(f->q, &f->a);
        case 6:
            return p_gst_nvquery_text_embedding_parse(f->q, &f->id, &f->created, &f->model,
                                                      &f->parsed);
        case 7:
            return p_gst_nvquery_image_embedding_parse(f->q, &f->id, &f->created, &f->model,
                                                       &f->parsed);
        default:
            return FALSE;
    }
}
static gboolean extra(struct perf_fixture *f, size_t k)
{
    switch (k) {
        case 2:
            return p_gst_nvquery_stream_caps_parse_streamid(f->q, &f->a);
        case 4:
            return p_gst_nvquery_uri_from_streamid_parse_streamid(f->q, &f->a);
        case 6:
            return p_gst_nvquery_text_embedding_parse_request(f->q, &f->input, &f->model);
        case 7:
            return p_gst_nvquery_image_embedding_parse_request(
                f->q, &f->input, &f->model, &f->bbox, &f->left, &f->top, &f->width, &f->height);
        default:
            return FALSE;
    }
}
static void perf_setup(struct perf_fixture *f, size_t w)
{
    assert(dlsym(RTLD_DEFAULT, perf_names[w]));
    memset(f, 0, sizeof(*f));
    f->caps = gst_caps_from_string("video/x-raw,format=RGBA,width=320,height=240");
    g_value_init(&f->data, GST_TYPE_ARRAY);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_DOUBLE);
    g_value_set_double(&v, 0.25);
    gst_value_array_append_value(&f->data, &v);
    g_value_unset(&v);
    if (op(w)) {
        f->q = create(f, kind(w));
        if (!(op(w) == 4 && kind(w) >= 6))
            set(f, kind(w));
    }
}
static void perf_invoke(struct perf_fixture *f, size_t w)
{
    size_t k = kind(w);
    switch (op(w)) {
        case 0:
            f->q = create(f, k);
            break;
        case 1:
            switch (k) {
                case 0:
                    f->ok = p_gst_nvquery_is_nppstream(f->q);
                    break;
                case 1:
                    f->ok = p_gst_nvquery_is_resolution(f->q);
                    break;
                case 2:
                    f->ok = p_gst_nvquery_is_stream_caps(f->q);
                    break;
                case 3:
                    f->ok = p_gst_nvquery_is_num_surfaces_per_buffer(f->q);
                    break;
                case 4:
                    f->ok = p_gst_nvquery_is_uri_from_streamid(f->q);
                    break;
                case 5:
                    f->ok = p_gst_nvquery_is_sourceid(f->q);
                    break;
                case 6:
                    f->ok = p_gst_nvquery_is_text_embedding(f->q);
                    break;
                case 7:
                    f->ok = p_gst_nvquery_is_image_embedding(f->q);
                    break;
            }
            break;
        case 2:
            set(f, k);
            break;
        case 3:
            f->ok = parse(f, k);
            break;
        case 4:
            f->ok = extra(f, k);
            break;
    }
}
/* Check constructors/setters through the stored structure, independently of
 * either implementation's text parsers (their reference output is reported).
 * These are public GstStructure values, not assumed private field names. */
struct stored_value {
    const gchar *text;
    gboolean array, found;
};
static gboolean find_stored_value(GQuark field, const GValue *value, gpointer data)
{
    (void)field;
    struct stored_value *wanted = data;
    if (wanted->text && G_VALUE_HOLDS_STRING(value))
        wanted->found |= !g_strcmp0(g_value_get_string(value), wanted->text);
    if (wanted->array && GST_VALUE_HOLDS_ARRAY(value) && gst_value_array_get_size(value) == 1) {
        const GValue *first = gst_value_array_get_value(value, 0);
        wanted->found |= G_VALUE_HOLDS_DOUBLE(first) && g_value_get_double(first) == 0.25;
    }
    return TRUE;
}
static void check_stored(GstQuery *query, const gchar *text, gboolean array)
{
    struct stored_value value = {text, array, FALSE};
    gst_structure_foreach(gst_query_get_structure(query), find_stored_value, &value);
    assert(value.found);
}
static void perf_check(struct perf_fixture *f, size_t w)
{
    size_t k = kind(w), o = op(w);
    assert(f->q);
    if (k == 6 && o == 0) {
        check_stored(f->q, "cpu-input", FALSE);
        check_stored(f->q, "cpu-model", FALSE);
        return;
    }
    if (k == 6 && o == 2) {
        check_stored(f->q, "cpu-id", FALSE);
        check_stored(f->q, "cpu-model", FALSE);
        check_stored(f->q, NULL, TRUE);
        const GValue *created = gst_structure_get_value(gst_query_get_structure(f->q), "created");
        assert(created && G_VALUE_HOLDS_UINT64(created) && g_value_get_uint64(created) == 42);
        return;
    }
    if (o == 1) {
        assert(f->ok);
        return;
    }
    if (o == 4) {
        assert(f->ok);
        if (k == 2 || k == 4)
            assert(f->a == 7);
        else {
            assert(f->model && !strcmp(f->model, "cpu-model"));
            if (getenv("PERF_DIAG"))
                g_printerr("REQUEST input=%s model=%s\n", f->input ? f->input : "<null>",
                           f->model ? f->model : "<null>");
            assert(f->input && !strcmp(f->input, k == 6 ? "cpu-input" : "/tmp/cpu-image.png"));
            if (k == 7)
                assert(f->bbox && f->left == 1. && f->top == 2. && f->width == 32. &&
                       f->height == 24.);
        }
        return;
    }
    if (o == 0)
        set(f, k);
    if (o != 3)
        f->ok = parse(f, k);
    assert(f->ok);
    switch (k) {
        case 0:
            assert(f->token == f);
            break;
        case 1:
            assert(f->a == 320 && f->b == 240);
            break;
        case 2:
            if (getenv("PERF_DIAG") && f->str) {
                gchar *s = gst_structure_to_string(f->str);
                g_printerr("CAPS RESPONSE %s\n", s);
                g_free(s);
            }
            assert(f->str);
            const GValue *caps = gst_structure_get_value(f->str, "caps");
            assert(caps && GST_VALUE_HOLDS_CAPS(caps));
            assert(gst_caps_is_equal(gst_value_get_caps(caps), f->caps));
            break;
        case 3:
            assert(f->a == 4);
            break;
        case 4:
            assert(f->input && !strcmp(f->input, "file:///tmp/cpu-input.mp4"));
            break;
        case 5:
            assert(f->a == 7);
            break;
        default:
            assert(f->id && !strcmp(f->id, "cpu-id") && f->created == 42 && f->model &&
                   !strcmp(f->model, "cpu-model"));
            if (getenv("PERF_DIAG")) {
                gchar *s = f->parsed ? gst_value_serialize(f->parsed) : NULL;
                g_printerr("EMBED RESPONSE %s type=%s\n", s ? s : "<null>",
                           f->parsed ? G_VALUE_TYPE_NAME(f->parsed) : "<null>");
                g_free(s);
            }
            assert(f->parsed && GST_VALUE_HOLDS_ARRAY(f->parsed) &&
                   gst_value_array_get_size(f->parsed) == 1 &&
                   g_value_get_double(gst_value_array_get_value(f->parsed, 0)) == 0.25);
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t w)
{
    (void)w;
    if (f->q)
        gst_query_unref(f->q);
    gst_caps_unref(f->caps);
    g_value_unset(&f->data);
}
/* Keep dispatch outside short read-only observation loops. */
static void perf_repeat(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    switch (which) {
        case 1:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvquery_is_nppstream(f->q);
            break;
        case 5:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvquery_is_resolution(f->q);
            break;
        case 9:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvquery_is_stream_caps(f->q);
            break;
        case 14:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvquery_is_num_surfaces_per_buffer(f->q);
            break;
        case 18:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvquery_is_uri_from_streamid(f->q);
            break;
        case 23:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvquery_is_sourceid(f->q);
            break;
        case 27:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvquery_is_text_embedding(f->q);
            break;
        case 32:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvquery_is_image_embedding(f->q);
            break;
        default:
            assert(!"not a declared read-only call");
    }
}
#define PERF_REPEAT_INVOKE perf_repeat
#include "bench_driver.h"
