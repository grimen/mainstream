/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gst-nvquery-internal.h"
#include "gst-nvquery.h"

/* Structure and field names of the custom queries, by key. */
enum QueryKey {
    KEY_BATCH_SIZE,
    KEY_NV_BATCH_SIZE,
    KEY_NV_NTP_SYNC,
    KEY_NTP_TIME_EPOCH_NS,
    KEY_FRAME_TIMESTAMP,
    KEY_AVG_FRAME_TIME,
    KEY_NV_NUM_STREAMS,
    KEY_NUM_STREAMS,
    KEY_NV_PREPROCESS_POOLSIZE,
    KEY_GIE_ID,
    KEY_POOL_SIZE,
    KEY_NV_NPPSTREAM,
    KEY_NPPSTREAM,
    KEY_NV_NUM_SURFACES_PER_BUFFER,
    KEY_NUM_SURFACES_PER_BUFFER,
    KEY_NV_SOURCE_ID,
    KEY_SOURCE_ID,
    KEY_NV_RESOLUTION,
    KEY_WIDTH,
    KEY_HEIGHT,
    KEY_NV_STREAM_CAPS,
    KEY_STREAM_ID,
    KEY_CAPS,
    KEY_NV_URI_FROM_STREAMID,
    KEY_URI,
    KEY_NV_TEXT_EMBEDDING,
    KEY_TEXT_INPUT,
    KEY_MODEL,
    KEY_ID,
    KEY_CREATED,
    KEY_DATA,
    KEY_NV_IMAGE_EMBEDDING,
    KEY_IMAGE_PATH,
    KEY_HAS_BBOX,
    KEY_BBOX_LEFT,
    KEY_BBOX_TOP,
    KEY_BBOX_WIDTH,
    KEY_BBOX_HEIGHT,
    KEY_UPDATE_CAPS,
    KEY_COUNT
};
static const char *const query_names[KEY_COUNT] = {
    "batch-size",
    "nv-batch-size",
    "nv-ntp-sync",
    "ntp-time-epoch-ns",
    "frame-timestamp",
    "avg-frame-time",
    "nv-num-streams",
    "num-streams",
    "nv-preprocess-poolsize",
    "gie-id",
    "pool-size",
    "nv-nppstream",
    "nppstream",
    "nv-num-surfaces-per-buffer",
    "num-surfaces-per-buffer",
    "nv-source-id",
    "source-id",
    "nv-resolution",
    "width",
    "height",
    "nv-stream-caps",
    "stream-id",
    "caps",
    "nv-uri-from-streamid",
    "uri",
    "nv-text-embedding",
    "text-input",
    "model",
    "id",
    "created",
    "data",
    "nv-image-embedding",
    "image-path",
    "has-bbox",
    "bbox-left",
    "bbox-top",
    "bbox-width",
    "bbox-height",
    "update-caps",
};

/* GStreamer 1.26 stores structure and field names as GstIdStr and deprecates
 * the GQuark entry points, which there convert every quark back through the
 * process-wide quark table. From 1.26 on the names are passed directly; older
 * releases keep the interned-quark calls, which avoid hashing fixed names on
 * the streaming path. Both sets take the same arguments. */
#if GST_CHECK_VERSION(1, 26, 0)
typedef const gchar *NvQueryKey;
#define NVQ_NEW_EMPTY gst_structure_new_empty
#define NVQ_NEW gst_structure_new
#define NVQ_SET gst_structure_set
#define NVQ_SET_VALUE gst_structure_set_value
#define NVQ_GET gst_structure_get
#define NVQ_GET_VALUE gst_structure_get_value
#define NVQ_HAS_NAME(s, key) gst_structure_has_name((s), (key))
static inline NvQueryKey query_key(enum QueryKey index)
{
    return query_names[index];
}
#else
typedef GQuark NvQueryKey;
#define NVQ_NEW_EMPTY gst_structure_new_id_empty
#define NVQ_NEW gst_structure_new_id
#define NVQ_SET gst_structure_id_set
#define NVQ_SET_VALUE gst_structure_id_set_value
#define NVQ_GET gst_structure_id_get
#define NVQ_GET_VALUE gst_structure_id_get_value
#define NVQ_HAS_NAME(s, key) (gst_structure_get_name_id(s) == (key))
/* Intern names once; the strings are static, so the quarks never dangle. */
static gint query_ids[KEY_COUNT];
#if defined(__GNUC__)
__attribute__((noinline, cold))
#endif
static void query_keys_initialize(void)
{
    static gsize ready;
    if (g_once_init_enter(&ready)) {
        for (guint i = 0; i < KEY_COUNT; ++i)
            g_atomic_int_set(&query_ids[i], (gint)g_quark_from_string(query_names[i]));
        g_once_init_leave(&ready, 1);
    }
}
static inline NvQueryKey query_key(enum QueryKey index)
{
    GQuark value = (GQuark)g_atomic_int_get(&query_ids[index]);
    if (G_LIKELY(value))
        return value;
    query_keys_initialize();
    return (GQuark)g_atomic_int_get(&query_ids[index]);
}
#endif
static const gchar *query_string(const GstStructure *s, NvQueryKey key)
{
    const GValue *v = NVQ_GET_VALUE(s, key);
    return v && G_VALUE_HOLDS_STRING(v) ? g_value_get_string(v) : NULL;
}
static gboolean query_uint(const GstStructure *s, NvQueryKey key, guint *out)
{
    const GValue *v = NVQ_GET_VALUE(s, key);
    if (!v || !G_VALUE_HOLDS_UINT(v))
        return FALSE;
    *out = g_value_get_uint(v);
    return TRUE;
}
static gboolean query_uint64(const GstStructure *s, NvQueryKey key, guint64 *out)
{
    const GValue *v = NVQ_GET_VALUE(s, key);
    if (!v || !G_VALUE_HOLDS_UINT64(v))
        return FALSE;
    *out = g_value_get_uint64(v);
    return TRUE;
}

static gboolean custom_query_is(GstQuery *query, NvQueryKey name)
{
    return query && GST_QUERY_TYPE(query) == GST_QUERY_CUSTOM &&
           NVQ_HAS_NAME(gst_query_get_structure(query), name);
}

GstQuery *gst_nvquery_batch_size_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM, NVQ_NEW_EMPTY(query_key(KEY_NV_BATCH_SIZE)));
}

gboolean gst_nvquery_is_batch_size(GstQuery *query)
{
    return custom_query_is(query, query_key(KEY_NV_BATCH_SIZE));
}

static void batch_quarks(NvQueryKey *name, NvQueryKey *field)
{
    *name = query_key(KEY_NV_BATCH_SIZE);
    *field = query_key(KEY_BATCH_SIZE);
}

void gst_nvquery_batch_size_set(GstQuery *query, guint batch_size)
{
    if (!query || GST_QUERY_TYPE(query) != GST_QUERY_CUSTOM)
        return;
    NvQueryKey name, field;
    batch_quarks(&name, &field);
    /* Check the name read-only first: another element's custom query may be
     * shared (not writable) or carry no structure, and must be left alone. */
    const GstStructure *current = gst_query_get_structure(query);
    if (!current || !NVQ_HAS_NAME(current, name))
        return;
    NVQ_SET(gst_query_writable_structure(query), field, G_TYPE_UINT, batch_size, NULL);
}

gboolean gst_nvquery_batch_size_parse(GstQuery *query, guint *batch_size)
{
    if (!batch_size || !query || GST_QUERY_TYPE(query) != GST_QUERY_CUSTOM)
        return FALSE;
    NvQueryKey name, field;
    batch_quarks(&name, &field);
    const GstStructure *s = gst_query_get_structure(query);
    if (!s || !NVQ_HAS_NAME(s, name))
        return FALSE;
    const GValue *value = NVQ_GET_VALUE(s, field);
    if (!value || !G_VALUE_HOLDS_UINT(value))
        return FALSE;
    *batch_size = g_value_get_uint(value);
    return TRUE;
}

GstQuery *gst_nvquery_ntp_sync_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM, NVQ_NEW_EMPTY(query_key(KEY_NV_NTP_SYNC)));
}

gboolean gst_nvquery_is_ntp_sync(GstQuery *query)
{
    return custom_query_is(query, query_key(KEY_NV_NTP_SYNC));
}

void gst_nvquery_ntp_sync_set(GstQuery *query, _NtpData *ntp_data)
{
    if (!ntp_data || !gst_nvquery_is_ntp_sync(query))
        return;
    NVQ_SET(gst_query_writable_structure(query), query_key(KEY_NTP_TIME_EPOCH_NS), G_TYPE_UINT64,
            ntp_data->ntp_time_epoch_ns, query_key(KEY_FRAME_TIMESTAMP), G_TYPE_UINT64,
            ntp_data->frame_timestamp, query_key(KEY_AVG_FRAME_TIME), G_TYPE_UINT64,
            ntp_data->avg_frame_time, NULL);
}

gboolean gst_nvquery_ntp_sync_parse(GstQuery *query, _NtpData *ntp_data)
{
    if (!ntp_data || !gst_nvquery_is_ntp_sync(query))
        return FALSE;
    const GstStructure *structure = gst_query_get_structure(query);
    return query_uint64(structure, query_key(KEY_NTP_TIME_EPOCH_NS),
                        &ntp_data->ntp_time_epoch_ns) &&
           query_uint64(structure, query_key(KEY_FRAME_TIMESTAMP), &ntp_data->frame_timestamp) &&
           query_uint64(structure, query_key(KEY_AVG_FRAME_TIME), &ntp_data->avg_frame_time);
}

GstQuery *gst_nvquery_numStreams_size_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM, NVQ_NEW_EMPTY(query_key(KEY_NV_NUM_STREAMS)));
}
gboolean gst_nvquery_is_numStreams_size(GstQuery *query)
{
    return custom_query_is(query, query_key(KEY_NV_NUM_STREAMS));
}
void gst_nvquery_numStreams_size_set(GstQuery *query, guint count)
{
    if (gst_nvquery_is_numStreams_size(query))
        NVQ_SET(gst_query_writable_structure(query), query_key(KEY_NUM_STREAMS), G_TYPE_UINT, count,
                NULL);
}
gboolean gst_nvquery_numStreams_size_parse(GstQuery *query, guint *count)
{
    return count && gst_nvquery_is_numStreams_size(query) &&
           query_uint(gst_query_get_structure(query), query_key(KEY_NUM_STREAMS), count);
}
GstQuery *gst_nvquery_preprocess_poolsize_new(guint gieid)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM,
                                NVQ_NEW(query_key(KEY_NV_PREPROCESS_POOLSIZE),
                                        query_key(KEY_GIE_ID), G_TYPE_UINT, gieid, NULL));
}
gboolean gst_nvquery_is_preprocess_poolsize(GstQuery *query)
{
    return custom_query_is(query, query_key(KEY_NV_PREPROCESS_POOLSIZE));
}
void gst_nvquery_preprocess_poolsize_set(GstQuery *query, guint size)
{
    if (gst_nvquery_is_preprocess_poolsize(query))
        NVQ_SET(gst_query_writable_structure(query), query_key(KEY_POOL_SIZE), G_TYPE_UINT, size,
                NULL);
}
gboolean gst_nvquery_preprocess_poolsize_parse(GstQuery *query, guint *size)
{
    return size && gst_nvquery_is_preprocess_poolsize(query) &&
           query_uint(gst_query_get_structure(query), query_key(KEY_POOL_SIZE), size);
}
gboolean gst_nvquery_preprocess_poolsize_gieid_parse(GstQuery *query, guint *gieid)
{
    return gieid && gst_nvquery_is_preprocess_poolsize(query) &&
           query_uint(gst_query_get_structure(query), query_key(KEY_GIE_ID), gieid);
}

/* Remaining host control queries use GStreamer value ownership throughout. */
GstQuery *gst_nvquery_nppstream_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM, NVQ_NEW_EMPTY(query_key(KEY_NV_NPPSTREAM)));
}
gboolean gst_nvquery_is_nppstream(GstQuery *q)
{
    return custom_query_is(q, query_key(KEY_NV_NPPSTREAM));
}
void gst_nvquery_nppstream_set(GstQuery *q, gpointer v)
{
    if (gst_nvquery_is_nppstream(q))
        NVQ_SET(gst_query_writable_structure(q), query_key(KEY_NPPSTREAM), G_TYPE_POINTER, v, NULL);
}
gboolean gst_nvquery_nppstream_parse(GstQuery *q, gpointer out)
{
    return out && gst_nvquery_is_nppstream(q) &&
           NVQ_GET(gst_query_get_structure(q), query_key(KEY_NPPSTREAM), G_TYPE_POINTER, out, NULL);
}
GstQuery *gst_nvquery_num_surfaces_per_buffer_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM,
                                NVQ_NEW_EMPTY(query_key(KEY_NV_NUM_SURFACES_PER_BUFFER)));
}
gboolean gst_nvquery_is_num_surfaces_per_buffer(GstQuery *q)
{
    return custom_query_is(q, query_key(KEY_NV_NUM_SURFACES_PER_BUFFER));
}
void gst_nvquery_num_surfaces_per_buffer_set(GstQuery *q, guint v)
{
    if (gst_nvquery_is_num_surfaces_per_buffer(q))
        NVQ_SET(gst_query_writable_structure(q), query_key(KEY_NUM_SURFACES_PER_BUFFER),
                G_TYPE_UINT, v, NULL);
}
gboolean gst_nvquery_num_surfaces_per_buffer_parse(GstQuery *q, guint *out)
{
    return out && gst_nvquery_is_num_surfaces_per_buffer(q) &&
           query_uint(gst_query_get_structure(q), query_key(KEY_NUM_SURFACES_PER_BUFFER), out);
}
GstQuery *gst_nvquery_sourceid_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM, NVQ_NEW_EMPTY(query_key(KEY_NV_SOURCE_ID)));
}
gboolean gst_nvquery_is_sourceid(GstQuery *q)
{
    return custom_query_is(q, query_key(KEY_NV_SOURCE_ID));
}
void gst_nvquery_sourceid_set(GstQuery *q, guint v)
{
    if (gst_nvquery_is_sourceid(q))
        NVQ_SET(gst_query_writable_structure(q), query_key(KEY_SOURCE_ID), G_TYPE_UINT, v, NULL);
}
gboolean gst_nvquery_sourceid_parse(GstQuery *q, guint *out)
{
    return out && gst_nvquery_is_sourceid(q) &&
           query_uint(gst_query_get_structure(q), query_key(KEY_SOURCE_ID), out);
}
GstQuery *gst_nvquery_resolution_new(void)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM, NVQ_NEW_EMPTY(query_key(KEY_NV_RESOLUTION)));
}
gboolean gst_nvquery_is_resolution(GstQuery *q)
{
    return custom_query_is(q, query_key(KEY_NV_RESOLUTION));
}
void gst_nvquery_resolution_set(GstQuery *q, guint w, guint h)
{
    if (gst_nvquery_is_resolution(q))
        NVQ_SET(gst_query_writable_structure(q), query_key(KEY_WIDTH), G_TYPE_UINT, w,
                query_key(KEY_HEIGHT), G_TYPE_UINT, h, NULL);
}
gboolean gst_nvquery_resolution_parse(GstQuery *q, guint *w, guint *h)
{
    return w && h && gst_nvquery_is_resolution(q) &&
           (query_uint(gst_query_get_structure(q), query_key(KEY_WIDTH), w) &&
            query_uint(gst_query_get_structure(q), query_key(KEY_HEIGHT), h));
}
GstQuery *gst_nvquery_stream_caps_new(guint id)
{
    return gst_query_new_custom(
        GST_QUERY_CUSTOM,
        NVQ_NEW(query_key(KEY_NV_STREAM_CAPS), query_key(KEY_STREAM_ID), G_TYPE_UINT, id, NULL));
}
gboolean gst_nvquery_is_stream_caps(GstQuery *q)
{
    return custom_query_is(q, query_key(KEY_NV_STREAM_CAPS));
}
void gst_nvquery_stream_caps_set(GstQuery *q, GstCaps *c)
{
    if (c && gst_nvquery_is_stream_caps(q))
        NVQ_SET(gst_query_writable_structure(q), query_key(KEY_CAPS), GST_TYPE_CAPS, c, NULL);
}
gboolean gst_nvquery_stream_caps_parse_streamid(GstQuery *q, guint *id)
{
    return id && gst_nvquery_is_stream_caps(q) &&
           query_uint(gst_query_get_structure(q), query_key(KEY_STREAM_ID), id);
}
gboolean gst_nvquery_stream_caps_parse(GstQuery *q, GstStructure **out)
{
    if (!out || !gst_nvquery_is_stream_caps(q))
        return FALSE;
    const GstStructure *s = gst_query_get_structure(q);
    /* Like every other parse here, fail when the value was never set: a mux
     * answering for a stream without caps leaves the query unchanged. */
    const GValue *caps = s ? NVQ_GET_VALUE(s, query_key(KEY_CAPS)) : NULL;
    if (!caps || !G_VALUE_HOLDS(caps, GST_TYPE_CAPS))
        return FALSE;
    *out = (GstStructure *)s;
    return TRUE;
}
GstQuery *gst_nvquery_uri_from_streamid_new(guint id)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM,
                                NVQ_NEW(query_key(KEY_NV_URI_FROM_STREAMID),
                                        query_key(KEY_STREAM_ID), G_TYPE_UINT, id, NULL));
}
gboolean gst_nvquery_is_uri_from_streamid(GstQuery *q)
{
    return custom_query_is(q, query_key(KEY_NV_URI_FROM_STREAMID));
}
void gst_nvquery_uri_from_streamid_set(GstQuery *q, const gchar *uri)
{
    if (gst_nvquery_is_uri_from_streamid(q))
        NVQ_SET(gst_query_writable_structure(q), query_key(KEY_URI), G_TYPE_STRING, uri, NULL);
}
gboolean gst_nvquery_uri_from_streamid_parse(GstQuery *q, const gchar **uri)
{
    if (!uri || !gst_nvquery_is_uri_from_streamid(q))
        return FALSE;
    *uri = query_string(gst_query_get_structure(q), query_key(KEY_URI));
    return *uri != NULL;
}
gboolean gst_nvquery_uri_from_streamid_parse_streamid(GstQuery *q, guint *id)
{
    return id && gst_nvquery_is_uri_from_streamid(q) &&
           query_uint(gst_query_get_structure(q), query_key(KEY_STREAM_ID), id);
}
GstQuery *gst_nvquery_text_embedding_new(const gchar *input, const gchar *model)
{
    return gst_query_new_custom(GST_QUERY_CUSTOM,
                                NVQ_NEW(query_key(KEY_NV_TEXT_EMBEDDING), query_key(KEY_TEXT_INPUT),
                                        G_TYPE_STRING, input, query_key(KEY_MODEL), G_TYPE_STRING,
                                        model, NULL));
}
gboolean gst_nvquery_is_text_embedding(GstQuery *q)
{
    return custom_query_is(q, query_key(KEY_NV_TEXT_EMBEDDING));
}
void gst_nvquery_text_embedding_set(GstQuery *q, const gchar *id, guint64 created,
                                    const gchar *model, const GValue *data)
{
    if (!data || !gst_nvquery_is_text_embedding(q))
        return;
    GstStructure *s = gst_query_writable_structure(q);
    NVQ_SET(s, query_key(KEY_ID), G_TYPE_STRING, id, query_key(KEY_CREATED), G_TYPE_UINT64, created,
            query_key(KEY_MODEL), G_TYPE_STRING, model, NULL);
    NVQ_SET_VALUE(s, query_key(KEY_DATA), data);
}
gboolean gst_nvquery_text_embedding_parse(GstQuery *q, const gchar **id, guint64 *created,
                                          const gchar **model, const GValue **data)
{
    if (!id || !created || !model || !data || !gst_nvquery_is_text_embedding(q))
        return FALSE;
    const GstStructure *s = gst_query_get_structure(q);
    *id = query_string(s, query_key(KEY_ID));
    *model = query_string(s, query_key(KEY_MODEL));
    *data = NVQ_GET_VALUE(s, query_key(KEY_DATA));
    /* Answered once a responder stored the response (created is always set).
     * id, model and data may be NULL: the nvmultiurisrcbin call site stores
     * `id ? id : ""` and checks `data != NULL` after a successful parse. */
    return query_uint64(s, query_key(KEY_CREATED), created);
}
gboolean gst_nvquery_text_embedding_parse_request(GstQuery *q, const gchar **input,
                                                  const gchar **model)
{
    if (!input || !model || !gst_nvquery_is_text_embedding(q))
        return FALSE;
    const GstStructure *s = gst_query_get_structure(q);
    *input = query_string(s, query_key(KEY_TEXT_INPUT));
    *model = query_string(s, query_key(KEY_MODEL));
    return *input && *model;
}
GstQuery *gst_nvquery_image_embedding_new(const gchar *path, const gchar *model, gboolean bbox,
                                          gdouble left, gdouble top, gdouble width, gdouble height)
{
    return gst_query_new_custom(
        GST_QUERY_CUSTOM,
        NVQ_NEW(query_key(KEY_NV_IMAGE_EMBEDDING), query_key(KEY_IMAGE_PATH), G_TYPE_STRING, path,
                query_key(KEY_MODEL), G_TYPE_STRING, model, query_key(KEY_HAS_BBOX), G_TYPE_BOOLEAN,
                bbox, query_key(KEY_BBOX_LEFT), G_TYPE_DOUBLE, left, query_key(KEY_BBOX_TOP),
                G_TYPE_DOUBLE, top, query_key(KEY_BBOX_WIDTH), G_TYPE_DOUBLE, width,
                query_key(KEY_BBOX_HEIGHT), G_TYPE_DOUBLE, height, NULL));
}
gboolean gst_nvquery_is_image_embedding(GstQuery *q)
{
    return custom_query_is(q, query_key(KEY_NV_IMAGE_EMBEDDING));
}
void gst_nvquery_image_embedding_set(GstQuery *q, const gchar *id, guint64 created,
                                     const gchar *model, const GValue *data)
{
    if (!data || !gst_nvquery_is_image_embedding(q))
        return;
    GstStructure *s = gst_query_writable_structure(q);
    NVQ_SET(s, query_key(KEY_ID), G_TYPE_STRING, id, query_key(KEY_CREATED), G_TYPE_UINT64, created,
            query_key(KEY_MODEL), G_TYPE_STRING, model, NULL);
    NVQ_SET_VALUE(s, query_key(KEY_DATA), data);
}
gboolean gst_nvquery_image_embedding_parse(GstQuery *q, const gchar **id, guint64 *created,
                                           const gchar **model, const GValue **data)
{
    if (!id || !created || !model || !data || !gst_nvquery_is_image_embedding(q))
        return FALSE;
    const GstStructure *s = gst_query_get_structure(q);
    *id = query_string(s, query_key(KEY_ID));
    *model = query_string(s, query_key(KEY_MODEL));
    *data = NVQ_GET_VALUE(s, query_key(KEY_DATA));
    /* Answered once a responder stored the response (created is always set).
     * id, model and data may be NULL: the nvmultiurisrcbin call site stores
     * `id ? id : ""` and checks `data != NULL` after a successful parse. */
    return query_uint64(s, query_key(KEY_CREATED), created);
}
gboolean gst_nvquery_image_embedding_parse_request(GstQuery *q, const gchar **path,
                                                   const gchar **model, gboolean *bbox,
                                                   gdouble *left, gdouble *top, gdouble *width,
                                                   gdouble *height)
{
    if (!path || !model || !bbox || !left || !top || !width || !height ||
        !gst_nvquery_is_image_embedding(q))
        return FALSE;
    const GstStructure *s = gst_query_get_structure(q);
    *path = query_string(s, query_key(KEY_IMAGE_PATH));
    *model = query_string(s, query_key(KEY_MODEL));
    return *path && *model &&
           NVQ_GET(s, query_key(KEY_HAS_BBOX), G_TYPE_BOOLEAN, bbox, query_key(KEY_BBOX_LEFT),
                   G_TYPE_DOUBLE, left, query_key(KEY_BBOX_TOP), G_TYPE_DOUBLE, top,
                   query_key(KEY_BBOX_WIDTH), G_TYPE_DOUBLE, width, query_key(KEY_BBOX_HEIGHT),
                   G_TYPE_DOUBLE, height, NULL);
}

gboolean gst_nvquery_is_update_caps(GstQuery *query)
{
    return custom_query_is(query, query_key(KEY_UPDATE_CAPS));
}
void gst_nvquery_parse_update_caps(GstQuery *query, guint *index, const GValue *rate)
{
    if (!gst_nvquery_is_update_caps(query))
        return;
    const GstStructure *s = gst_query_get_structure(query);
    if (index)
        query_uint(s, query_key(KEY_STREAM_ID), index);
    /* The frozen signature declares rate const, and Apache callers pass NULL.
     * Preserve that path without writing through the const pointer. */
    (void)rate;
}
gboolean gst_nvquery_update_caps_peer_query(GstPad *srcpad, GstStructure *structure)
{
    if (!structure)
        return FALSE;
    GstQuery *query = gst_query_new_custom(GST_QUERY_CUSTOM, structure);
    gboolean result = srcpad && gst_pad_peer_query(srcpad, query);
    gst_query_unref(query);
    return result;
}
