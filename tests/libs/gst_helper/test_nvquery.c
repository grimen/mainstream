/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public gst-nvquery.h and gst-nvquery-internal.h contract: every query made
 * with its _new parses back the values given to its _set, its is_* predicate
 * rejects other queries, and parsing a query of another type, a NULL query or
 * into a NULL output returns FALSE. The update-caps query is used the way the
 * Apache nvdsvideotemplate builds and forwards it. */
#include <gst/gst.h>

#include <string.h>

#include "gst-nvquery-internal.h"
#include "gst-nvquery.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            g_printerr("check failed at line %d: %s\n", __LINE__, #expr);                          \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

typedef gboolean (*IsQuery)(GstQuery *);

/* Every predicate of the public and internal headers. */
static const struct {
    const char *name;
    IsQuery is;
} predicates[] = {
    {"batch-size", gst_nvquery_is_batch_size},
    {"num-streams", gst_nvquery_is_numStreams_size},
    {"preprocess-poolsize", gst_nvquery_is_preprocess_poolsize},
    {"update-caps", gst_nvquery_is_update_caps},
    {"text-embedding", gst_nvquery_is_text_embedding},
    {"image-embedding", gst_nvquery_is_image_embedding},
    {"nppstream", gst_nvquery_is_nppstream},
    {"resolution", gst_nvquery_is_resolution},
    {"stream-caps", gst_nvquery_is_stream_caps},
    {"num-surfaces-per-buffer", gst_nvquery_is_num_surfaces_per_buffer},
    {"ntp-sync", gst_nvquery_is_ntp_sync},
    {"uri-from-streamid", gst_nvquery_is_uri_from_streamid},
    {"sourceid", gst_nvquery_is_sourceid},
};

/* Exactly one predicate (the one named) accepts the query. */
static int only_predicate(GstQuery *query, const char *name)
{
    for (guint i = 0; i < G_N_ELEMENTS(predicates); i++) {
        gboolean expected = strcmp(predicates[i].name, name) == 0;
        if (predicates[i].is(query) != expected) {
            g_printerr("predicate %s on %s query: got %d\n", predicates[i].name, name, !expected);
            return 1;
        }
    }
    return 0;
}

static int check_predicates(void)
{
    GstQuery *made[] = {
        gst_nvquery_batch_size_new(),
        gst_nvquery_numStreams_size_new(),
        gst_nvquery_preprocess_poolsize_new(1),
        NULL, /* update-caps has no constructor; built below */
        gst_nvquery_text_embedding_new("text", "model"),
        gst_nvquery_image_embedding_new("/img.png", "model", FALSE, 0, 0, 0, 0),
        gst_nvquery_nppstream_new(),
        gst_nvquery_resolution_new(),
        gst_nvquery_stream_caps_new(0),
        gst_nvquery_num_surfaces_per_buffer_new(),
        gst_nvquery_ntp_sync_new(),
        gst_nvquery_uri_from_streamid_new(0),
        gst_nvquery_sourceid_new(),
    };
    G_STATIC_ASSERT(G_N_ELEMENTS(made) == G_N_ELEMENTS(predicates));
    made[3] = gst_query_new_custom(GST_QUERY_CUSTOM, gst_structure_new_empty("update-caps"));
    for (guint i = 0; i < G_N_ELEMENTS(made); i++) {
        CHECK(made[i] != NULL);
        CHECK(only_predicate(made[i], predicates[i].name) == 0);
        gst_query_unref(made[i]);
    }

    /* NULL, a standard query and a foreign custom query are none of them. */
    GstQuery *position = gst_query_new_position(GST_FORMAT_TIME);
    GstQuery *foreign = gst_query_new_custom(GST_QUERY_CUSTOM, gst_structure_new_empty("foreign"));
    for (guint i = 0; i < G_N_ELEMENTS(predicates); i++) {
        CHECK(!predicates[i].is(NULL));
        CHECK(!predicates[i].is(position));
        CHECK(!predicates[i].is(foreign));
    }
    gst_query_unref(position);
    gst_query_unref(foreign);
    return 0;
}

static int check_batch_size(void)
{
    GstQuery *batch = gst_nvquery_batch_size_new();
    guint value = 77;
    CHECK(!gst_nvquery_batch_size_parse(batch, &value)); /* no answer yet */
    CHECK(value == 77);
    gst_nvquery_batch_size_set(batch, 6);
    CHECK(gst_nvquery_batch_size_parse(batch, &value));
    CHECK(value == 6);
    gst_nvquery_batch_size_set(batch, 0);
    CHECK(gst_nvquery_batch_size_parse(batch, &value));
    CHECK(value == 0);
    CHECK(!gst_nvquery_batch_size_parse(batch, NULL));
    CHECK(!gst_nvquery_batch_size_parse(NULL, &value));

    /* "fails if the query is not a batch size query" */
    GstQuery *other = gst_nvquery_numStreams_size_new();
    gst_nvquery_batch_size_set(other, 9);
    CHECK(!gst_nvquery_batch_size_parse(other, &value));
    CHECK(!gst_nvquery_numStreams_size_parse(other, &value));
    gst_query_unref(other);
    GstQuery *position = gst_query_new_position(GST_FORMAT_TIME);
    gst_nvquery_batch_size_set(position, 9);
    CHECK(!gst_nvquery_batch_size_parse(position, &value));
    gst_query_unref(position);
    gst_nvquery_batch_size_set(NULL, 9);
    gst_query_unref(batch);
    return 0;
}

static int check_ntp_sync(void)
{
    GstQuery *ntp = gst_nvquery_ntp_sync_new();
    _NtpData input = {1700000000123456789ULL, 123456789ULL, 33333333ULL};
    _NtpData output = {0, 0, 0};
    CHECK(!gst_nvquery_ntp_sync_parse(ntp, &output));
    gst_nvquery_ntp_sync_set(ntp, NULL);
    CHECK(!gst_nvquery_ntp_sync_parse(ntp, &output));
    gst_nvquery_ntp_sync_set(ntp, &input);
    CHECK(gst_nvquery_ntp_sync_parse(ntp, &output));
    CHECK(output.ntp_time_epoch_ns == input.ntp_time_epoch_ns);
    CHECK(output.frame_timestamp == input.frame_timestamp);
    CHECK(output.avg_frame_time == input.avg_frame_time);
    CHECK(!gst_nvquery_ntp_sync_parse(ntp, NULL));
    CHECK(!gst_nvquery_ntp_sync_parse(NULL, &output));

    GstQuery *batch = gst_nvquery_batch_size_new();
    gst_nvquery_ntp_sync_set(batch, &input);
    CHECK(!gst_nvquery_ntp_sync_parse(batch, &output));
    gst_query_unref(batch);
    gst_query_unref(ntp);
    return 0;
}

typedef void (*SetUint)(GstQuery *, guint);
typedef gboolean (*ParseUint)(GstQuery *, guint *);

/* One guint answer: unanswered parse fails, set/parse round-trips, a query of
 * another family neither takes the answer nor parses as this one. */
static int check_uint_query(GstQuery *query, SetUint set, ParseUint parse)
{
    guint value = 55;
    CHECK(!parse(query, &value));
    CHECK(value == 55);
    set(query, 4096);
    CHECK(parse(query, &value));
    CHECK(value == 4096);
    set(query, 3);
    CHECK(parse(query, &value));
    CHECK(value == 3);
    CHECK(!parse(query, NULL));
    CHECK(!parse(NULL, &value));

    GstQuery *other = gst_nvquery_batch_size_new();
    set(other, 8);
    value = 55;
    CHECK(!parse(other, &value));
    CHECK(value == 55);
    gst_query_unref(other);
    set(NULL, 8);
    return 0;
}

static int check_uint_family(GstQuery *query, SetUint set, ParseUint parse)
{
    int result = check_uint_query(query, set, parse);
    gst_query_unref(query);
    return result;
}

static int check_preprocess_poolsize(void)
{
    GstQuery *pool = gst_nvquery_preprocess_poolsize_new(12);
    guint gie = 0;
    CHECK(gst_nvquery_preprocess_poolsize_gieid_parse(pool, &gie));
    CHECK(gie == 12);
    CHECK(!gst_nvquery_preprocess_poolsize_gieid_parse(pool, NULL));
    CHECK(!gst_nvquery_preprocess_poolsize_gieid_parse(NULL, &gie));
    GstQuery *other = gst_nvquery_batch_size_new();
    CHECK(!gst_nvquery_preprocess_poolsize_gieid_parse(other, &gie));
    gst_query_unref(other);

    CHECK(check_uint_query(pool, gst_nvquery_preprocess_poolsize_set,
                           gst_nvquery_preprocess_poolsize_parse) == 0);
    /* the answer does not replace the request's gie id */
    CHECK(gst_nvquery_preprocess_poolsize_gieid_parse(pool, &gie));
    CHECK(gie == 12);
    gst_query_unref(pool);
    return 0;
}

static int check_nppstream(void)
{
    GstQuery *q = gst_nvquery_nppstream_new();
    gpointer stream = NULL;
    gint token;
    CHECK(!gst_nvquery_nppstream_parse(q, &stream));
    gst_nvquery_nppstream_set(q, &token);
    CHECK(gst_nvquery_nppstream_parse(q, &stream));
    CHECK(stream == &token);
    CHECK(!gst_nvquery_nppstream_parse(q, NULL));
    CHECK(!gst_nvquery_nppstream_parse(NULL, &stream));

    GstQuery *other = gst_nvquery_sourceid_new();
    gst_nvquery_nppstream_set(other, &token);
    stream = NULL;
    CHECK(!gst_nvquery_nppstream_parse(other, &stream));
    CHECK(stream == NULL);
    gst_query_unref(other);
    gst_query_unref(q);
    return 0;
}

static int check_resolution(void)
{
    GstQuery *q = gst_nvquery_resolution_new();
    guint w = 1, h = 1;
    CHECK(!gst_nvquery_resolution_parse(q, &w, &h));
    gst_nvquery_resolution_set(q, 1920, 1080);
    CHECK(gst_nvquery_resolution_parse(q, &w, &h));
    CHECK(w == 1920 && h == 1080);
    CHECK(!gst_nvquery_resolution_parse(q, NULL, &h));
    CHECK(!gst_nvquery_resolution_parse(q, &w, NULL));
    CHECK(!gst_nvquery_resolution_parse(NULL, &w, &h));

    GstQuery *other = gst_nvquery_batch_size_new();
    gst_nvquery_resolution_set(other, 640, 480);
    CHECK(!gst_nvquery_resolution_parse(other, &w, &h));
    gst_query_unref(other);
    gst_query_unref(q);
    return 0;
}

static int check_stream_caps(void)
{
    GstQuery *q = gst_nvquery_stream_caps_new(5);
    guint id = 0;
    GstStructure *s = NULL;
    CHECK(gst_nvquery_stream_caps_parse_streamid(q, &id));
    CHECK(id == 5);
    CHECK(!gst_nvquery_stream_caps_parse_streamid(q, NULL));
    CHECK(!gst_nvquery_stream_caps_parse(q, &s)); /* unanswered */
    gst_nvquery_stream_caps_set(q, NULL);
    CHECK(!gst_nvquery_stream_caps_parse(q, &s));

    GstCaps *caps = gst_caps_from_string("video/x-raw,width=320,height=240");
    gst_nvquery_stream_caps_set(q, caps);
    CHECK(gst_nvquery_stream_caps_parse(q, &s));
    CHECK(s != NULL);
    /* the parsed structure carries the caps that were set */
    const GValue *v = NULL;
    for (guint i = 0; s && i < (guint)gst_structure_n_fields(s); i++) {
        const GValue *f = gst_structure_get_value(s, gst_structure_nth_field_name(s, i));
        if (G_VALUE_HOLDS(f, GST_TYPE_CAPS))
            v = f;
    }
    CHECK(v != NULL);
    CHECK(gst_caps_is_equal(gst_value_get_caps(v), caps));
    CHECK(gst_nvquery_stream_caps_parse_streamid(q, &id));
    CHECK(id == 5);
    CHECK(!gst_nvquery_stream_caps_parse(q, NULL));
    CHECK(!gst_nvquery_stream_caps_parse(NULL, &s));

    GstQuery *other = gst_nvquery_uri_from_streamid_new(5);
    gst_nvquery_stream_caps_set(other, caps);
    CHECK(!gst_nvquery_stream_caps_parse(other, &s));
    CHECK(!gst_nvquery_stream_caps_parse_streamid(other, &id));
    gst_query_unref(other);
    gst_caps_unref(caps);
    gst_query_unref(q);
    return 0;
}

static int check_uri_from_streamid(void)
{
    GstQuery *q = gst_nvquery_uri_from_streamid_new(3);
    guint id = 0;
    const gchar *uri = "untouched";
    CHECK(gst_nvquery_uri_from_streamid_parse_streamid(q, &id));
    CHECK(id == 3);
    CHECK(!gst_nvquery_uri_from_streamid_parse_streamid(q, NULL));
    CHECK(!gst_nvquery_uri_from_streamid_parse(q, &uri));
    gst_nvquery_uri_from_streamid_set(q, "rtsp://camera/3");
    CHECK(gst_nvquery_uri_from_streamid_parse(q, &uri));
    CHECK(uri && strcmp(uri, "rtsp://camera/3") == 0);
    CHECK(!gst_nvquery_uri_from_streamid_parse(q, NULL));
    CHECK(!gst_nvquery_uri_from_streamid_parse(NULL, &uri));

    GstQuery *other = gst_nvquery_stream_caps_new(3);
    gst_nvquery_uri_from_streamid_set(other, "file:///x");
    CHECK(!gst_nvquery_uri_from_streamid_parse(other, &uri));
    CHECK(!gst_nvquery_uri_from_streamid_parse_streamid(other, &id));
    gst_query_unref(other);
    gst_query_unref(q);
    return 0;
}

static int check_text_embedding(void)
{
    GstQuery *q = gst_nvquery_text_embedding_new("a red car", "clip");
    const gchar *input = NULL, *model = NULL, *id = NULL;
    guint64 created = 0;
    const GValue *data = NULL;
    CHECK(gst_nvquery_text_embedding_parse_request(q, &input, &model));
    CHECK(input && strcmp(input, "a red car") == 0);
    CHECK(model && strcmp(model, "clip") == 0);
    CHECK(!gst_nvquery_text_embedding_parse_request(q, NULL, &model));
    CHECK(!gst_nvquery_text_embedding_parse_request(q, &input, NULL));
    CHECK(!gst_nvquery_text_embedding_parse(q, &id, &created, &model, &data)); /* unanswered */

    /* the nvmultiurisrcbin consumer reads the data as a JSON string */
    GValue json = G_VALUE_INIT;
    g_value_init(&json, G_TYPE_STRING);
    g_value_set_string(&json, "[0.25,0.5]");
    gst_nvquery_text_embedding_set(q, "emb-1", 1700000000ULL, "clip-v2", NULL);
    CHECK(!gst_nvquery_text_embedding_parse(q, &id, &created, &model, &data));
    gst_nvquery_text_embedding_set(q, "emb-1", 1700000000ULL, "clip-v2", &json);
    CHECK(gst_nvquery_text_embedding_parse(q, &id, &created, &model, &data));
    CHECK(id && strcmp(id, "emb-1") == 0);
    CHECK(created == 1700000000ULL);
    CHECK(model && strcmp(model, "clip-v2") == 0);
    CHECK(data && G_VALUE_HOLDS_STRING(data) &&
          strcmp(g_value_get_string(data), "[0.25,0.5]") == 0);
    CHECK(!gst_nvquery_text_embedding_parse(q, NULL, &created, &model, &data));
    CHECK(!gst_nvquery_text_embedding_parse(q, &id, NULL, &model, &data));
    CHECK(!gst_nvquery_text_embedding_parse(q, &id, &created, NULL, &data));
    CHECK(!gst_nvquery_text_embedding_parse(q, &id, &created, &model, NULL));
    CHECK(!gst_nvquery_text_embedding_parse(NULL, &id, &created, &model, &data));
    CHECK(!gst_nvquery_text_embedding_parse_request(NULL, &input, &model));

    GstQuery *other = gst_nvquery_image_embedding_new("/a.jpg", "m", FALSE, 0, 0, 0, 0);
    gst_nvquery_text_embedding_set(other, "x", 1, "m", &json);
    CHECK(!gst_nvquery_text_embedding_parse(other, &id, &created, &model, &data));
    CHECK(!gst_nvquery_text_embedding_parse_request(other, &input, &model));
    gst_query_unref(other);

    /* The nvmultiurisrcbin call site stores `id ? id : ""` after a successful
     * parse: a responder that leaves the id unset still answered. */
    GstQuery *no_id = gst_nvquery_text_embedding_new("t", "m");
    gst_nvquery_text_embedding_set(no_id, NULL, 5ULL, "m2", &json);
    id = "stale";
    CHECK(gst_nvquery_text_embedding_parse(no_id, &id, &created, &model, &data));
    CHECK(id == NULL && created == 5ULL && data != NULL);
    gst_nvquery_text_embedding_set(no_id, NULL, 6ULL, NULL, &json);
    CHECK(gst_nvquery_text_embedding_parse(no_id, &id, &created, &model, &data));
    CHECK(id == NULL && model == NULL && created == 6ULL);
    gst_query_unref(no_id);
    g_value_unset(&json);
    gst_query_unref(q);
    return 0;
}

static int check_image_embedding(void)
{
    GstQuery *q =
        gst_nvquery_image_embedding_new("/data/cat.png", "siglip", TRUE, 1.5, 2.5, 30.0, 40.0);
    const gchar *path = NULL, *model = NULL, *id = NULL;
    gboolean bbox = FALSE;
    gdouble l = 0, t = 0, w = 0, h = 0;
    guint64 created = 0;
    const GValue *data = NULL;
    CHECK(gst_nvquery_image_embedding_parse_request(q, &path, &model, &bbox, &l, &t, &w, &h));
    CHECK(path && strcmp(path, "/data/cat.png") == 0);
    CHECK(model && strcmp(model, "siglip") == 0);
    CHECK(bbox && l == 1.5 && t == 2.5 && w == 30.0 && h == 40.0);
    CHECK(!gst_nvquery_image_embedding_parse_request(q, NULL, &model, &bbox, &l, &t, &w, &h));
    CHECK(!gst_nvquery_image_embedding_parse_request(q, &path, &model, &bbox, &l, &t, &w, NULL));
    CHECK(!gst_nvquery_image_embedding_parse(q, &id, &created, &model, &data)); /* unanswered */

    GValue json = G_VALUE_INIT;
    g_value_init(&json, G_TYPE_STRING);
    g_value_set_string(&json, "[1.0]");
    gst_nvquery_image_embedding_set(q, "img-9", 42ULL, "siglip-2", NULL);
    CHECK(!gst_nvquery_image_embedding_parse(q, &id, &created, &model, &data));
    gst_nvquery_image_embedding_set(q, "img-9", 42ULL, "siglip-2", &json);
    CHECK(gst_nvquery_image_embedding_parse(q, &id, &created, &model, &data));
    CHECK(id && strcmp(id, "img-9") == 0);
    CHECK(created == 42ULL);
    CHECK(model && strcmp(model, "siglip-2") == 0);
    CHECK(data && G_VALUE_HOLDS_STRING(data) && strcmp(g_value_get_string(data), "[1.0]") == 0);
    CHECK(!gst_nvquery_image_embedding_parse(q, &id, &created, &model, NULL));
    CHECK(!gst_nvquery_image_embedding_parse(NULL, &id, &created, &model, &data));
    gst_query_unref(q);

    /* without a box the request still parses and reports has_bbox FALSE */
    q = gst_nvquery_image_embedding_new("/data/dog.png", "siglip", FALSE, 0, 0, 0, 0);
    bbox = TRUE;
    CHECK(gst_nvquery_image_embedding_parse_request(q, &path, &model, &bbox, &l, &t, &w, &h));
    CHECK(!bbox);
    CHECK(path && strcmp(path, "/data/dog.png") == 0);
    gst_query_unref(q);

    GstQuery *other = gst_nvquery_text_embedding_new("t", "m");
    gst_nvquery_image_embedding_set(other, "x", 1, "m", &json);
    CHECK(!gst_nvquery_image_embedding_parse(other, &id, &created, &model, &data));
    CHECK(!gst_nvquery_image_embedding_parse_request(other, &path, &model, &bbox, &l, &t, &w, &h));
    gst_query_unref(other);

    GstQuery *no_id = gst_nvquery_image_embedding_new("/p", "m", FALSE, 0, 0, 0, 0);
    gst_nvquery_image_embedding_set(no_id, NULL, 7ULL, "m2", &json);
    id = "stale";
    CHECK(gst_nvquery_image_embedding_parse(no_id, &id, &created, &model, &data));
    CHECK(id == NULL && created == 7ULL && data != NULL);
    gst_query_unref(no_id);
    g_value_unset(&json);
    return 0;
}

/* --- update-caps: nvdsvideotemplate answers it by forwarding a new
 * "update-caps" structure to its source pad's peer. --- */
static guint g_peer_stream_id;
static gint g_peer_width;
static gboolean g_peer_seen;

static gboolean peer_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    (void)pad;
    (void)parent;
    if (!gst_nvquery_is_update_caps(query))
        return FALSE;
    g_peer_seen = TRUE;
    g_peer_stream_id = 999;
    gst_nvquery_parse_update_caps(query, &g_peer_stream_id, NULL);
    gst_structure_get_int(gst_query_get_structure(query), "width-val", &g_peer_width);
    return TRUE;
}

static int check_update_caps(void)
{
    GstQuery *q = gst_query_new_custom(
        GST_QUERY_CUSTOM, gst_structure_new("update-caps", "stream-id", G_TYPE_UINT, 7, NULL));
    guint index = 0;
    gst_nvquery_parse_update_caps(q, &index, NULL);
    CHECK(index == 7);
    gst_nvquery_parse_update_caps(q, NULL, NULL); /* outputs are optional */
    gst_query_unref(q);

    /* not an update-caps query: the index is left alone */
    q = gst_nvquery_batch_size_new();
    index = 31;
    gst_nvquery_parse_update_caps(q, &index, NULL);
    CHECK(index == 31);
    gst_query_unref(q);
    gst_nvquery_parse_update_caps(NULL, &index, NULL);
    CHECK(index == 31);

    /* No structure or no pad: nothing is pushed. */
    CHECK(!gst_nvquery_update_caps_peer_query(NULL, NULL));
    CHECK(!gst_nvquery_update_caps_peer_query(
        NULL, gst_structure_new("update-caps", "stream-id", G_TYPE_UINT, 1, NULL)));

    GstPad *src = gst_pad_new("src", GST_PAD_SRC);
    CHECK(!gst_nvquery_update_caps_peer_query(
        src, gst_structure_new("update-caps", "stream-id", G_TYPE_UINT, 1, NULL)));

    GstPad *sink = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_query_function(sink, peer_query);
    CHECK(gst_pad_link(src, sink) == GST_PAD_LINK_OK);
    gst_pad_set_active(src, TRUE);
    gst_pad_set_active(sink, TRUE);
    g_peer_seen = FALSE;
    CHECK(gst_nvquery_update_caps_peer_query(src, gst_structure_new("update-caps", "stream-id",
                                                                    G_TYPE_UINT, 4, "width-val",
                                                                    G_TYPE_INT, 1280, NULL)));
    CHECK(g_peer_seen);
    CHECK(g_peer_stream_id == 4);
    CHECK(g_peer_width == 1280);

    /* the peer's answer is the result */
    g_peer_seen = FALSE;
    CHECK(!gst_nvquery_update_caps_peer_query(src, gst_structure_new_empty("not-update-caps")));
    CHECK(!g_peer_seen);
    gst_object_unref(src);
    gst_object_unref(sink);
    return 0;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(check_predicates() == 0);
    CHECK(check_batch_size() == 0);
    CHECK(check_ntp_sync() == 0);
    CHECK(check_uint_family(gst_nvquery_numStreams_size_new(), gst_nvquery_numStreams_size_set,
                            gst_nvquery_numStreams_size_parse) == 0);
    CHECK(check_uint_family(gst_nvquery_num_surfaces_per_buffer_new(),
                            gst_nvquery_num_surfaces_per_buffer_set,
                            gst_nvquery_num_surfaces_per_buffer_parse) == 0);
    CHECK(check_uint_family(gst_nvquery_sourceid_new(), gst_nvquery_sourceid_set,
                            gst_nvquery_sourceid_parse) == 0);
    CHECK(check_preprocess_poolsize() == 0);
    CHECK(check_nppstream() == 0);
    CHECK(check_resolution() == 0);
    CHECK(check_stream_caps() == 0);
    CHECK(check_uri_from_streamid() == 0);
    CHECK(check_text_embedding() == 0);
    CHECK(check_image_embedding() == 0);
    CHECK(check_update_caps() == 0);
    g_print("nvquery contract tests passed\n");
    return 0;
}
