/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * DS 9.1 parity for nvdynamicsrcbin (issue #340). Written from the contract
 * BEFORE the implementation:
 *
 *   - public DS_plugin_gst-nvdsdynamicsrcbin.html: "Custom Metadata —
 *     attaches source ID and frame ID to each buffer" (chunk_id / frame_id);
 *     "custom-stream-start-event ... notifies downstream elements when a new
 *     source begins processing"; "custom-eos-event ... notifies when a source
 *     completes processing"; remove-source "sends EOS for active sources,
 *     removes from tracking for queued sources ... posts file change message".
 *   - Apache gstnvdsdynamicsrcbin.c call sites: NvDsMeta of type
 *     nvds_get_user_meta_type("NVIDIA.DECODER.GST_SOURCE") whose payload
 *     starts with gint chunk_id, gst_to_nvds_meta_transform_func set (so
 *     nvds_copy_gst_meta_to_frame_meta carries it into frame user meta);
 *     one custom-stream-start-event per stream-start; custom-eos-event
 *     followed by gst_event_new_gap(0, 1); remove-source on the active
 *     source goes through the same EOS path (custom-eos-event).
 *
 * Downstream token stream per source N is therefore exactly
 *   S(N) B(N)+ E(N) G
 * where every B(N) carries a source meta with chunk_id == N.
 *
 *   - DS docs: "Thread-safe source queue management", "concurrent signal
 *     handling support": add-source / remove-source from several threads
 *     at once never runs two sources, never touches a freed source.
 *
 * CPU only. Load-robust: every wait is condition-based with a generous
 * deadline; nothing depends on timing between sources.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#define SOURCE_META_DESC "NVIDIA.DECODER.GST_SOURCE"
#define CLIP_FRAMES 10
#define MAX_TOKENS 64
#define MAX_HELD 8

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* Payload layout per the Apache call site: first member is gint chunk_id.
 * DS docs add frame_id; it follows chunk_id so Apache consumers that only
 * read chunk_id keep working. */
typedef struct {
    gint chunk_id;
    gint frame_id;
} SourcePayload;

typedef enum { TOK_START = 'S', TOK_BUF = 'B', TOK_EOS = 'E', TOK_GAP = 'G' } TokKind;

typedef struct {
    TokKind kind;
    gint id;          /* source-id for S/E, chunk_id for B, -1 for G */
    guint count;      /* B: buffers in this run */
    gint first_frame; /* B: frame_id of first buffer in run */
    gboolean frames_consecutive;
    gint last_frame;
} Token;

typedef struct {
    GMutex lock;
    GCond cond;
    Token tok[MAX_TOKENS];
    guint ntok;
    gboolean overflow;
    guint bad_meta;  /* buffers without exactly one source meta */
    guint total_buf; /* all buffers */
    GstBuffer *held[MAX_HELD];
    gint held_id[MAX_HELD];
    guint nheld;
    gint src_meta_type;
    gint file_change[16]; /* dynamic-src-bin-file-change per source-id */
    guint errors;
} Rec;

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static Token *push_tok(Rec *r, TokKind k, gint id)
{
    Token *t;
    if (r->ntok >= MAX_TOKENS) {
        r->overflow = TRUE;
        return NULL;
    }
    t = &r->tok[r->ntok++];
    memset(t, 0, sizeof(*t));
    t->kind = k;
    t->id = id;
    return t;
}

/* Returns the number of NvDsMeta source metas; *payload = the last one. */
static guint find_source_meta(GstBuffer *buf, gint type, const SourcePayload **payload)
{
    gpointer state = NULL;
    GstMeta *gm;
    guint n = 0;

    *payload = NULL;
    while ((gm = gst_buffer_iterate_meta(buf, &state)) != NULL) {
        NvDsMeta *m;
        if (gm->info != nvds_meta_get_info())
            continue;
        m = (NvDsMeta *)gm;
        if (m->meta_type != type)
            continue;
        n++;
        *payload = m->meta_data;
    }
    return n;
}

static GstPadProbeReturn sink_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Rec *r = user;
    (void)pad;

    g_mutex_lock(&r->lock);
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
        const SourcePayload *p = NULL;
        guint n = find_source_meta(buf, r->src_meta_type, &p);
        gint id = (n == 1 && p) ? p->chunk_id : G_MININT;
        gint fr = (n == 1 && p) ? p->frame_id : G_MININT;
        Token *last = r->ntok ? &r->tok[r->ntok - 1] : NULL;

        r->total_buf++;
        if (n != 1 || !p)
            r->bad_meta++;
        if (last && last->kind == TOK_BUF && last->id == id) {
            if (fr != last->last_frame + 1)
                last->frames_consecutive = FALSE;
            last->last_frame = fr;
            last->count++;
        }
        else {
            Token *t = push_tok(r, TOK_BUF, id);
            if (t) {
                t->count = 1;
                t->first_frame = fr;
                t->last_frame = fr;
                t->frames_consecutive = TRUE;
            }
            if (r->nheld < MAX_HELD) {
                r->held[r->nheld] = gst_buffer_ref(buf);
                r->held_id[r->nheld] = id;
                r->nheld++;
            }
        }
    }
    else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        const GstStructure *s = gst_event_get_structure(ev);
        gint id = G_MININT;

        if (GST_EVENT_TYPE(ev) == GST_EVENT_CUSTOM_DOWNSTREAM && s) {
            gst_structure_get_int(s, "source-id", &id);
            if (gst_structure_has_name(s, "custom-stream-start-event"))
                push_tok(r, TOK_START, id);
            else if (gst_structure_has_name(s, "custom-eos-event"))
                push_tok(r, TOK_EOS, id);
        }
        else if (GST_EVENT_TYPE(ev) == GST_EVENT_GAP) {
            push_tok(r, TOK_GAP, -1);
        }
    }
    g_cond_broadcast(&r->cond);
    g_mutex_unlock(&r->lock);
    return GST_PAD_PROBE_OK;
}

static void rec_init(Rec *r)
{
    memset(r, 0, sizeof(*r));
    g_mutex_init(&r->lock);
    g_cond_init(&r->cond);
    r->src_meta_type = (gint)nvds_get_user_meta_type((gchar *)SOURCE_META_DESC);
}

static void rec_clear(Rec *r)
{
    guint i;
    for (i = 0; i < r->nheld; i++)
        gst_buffer_unref(r->held[i]);
    r->nheld = 0;
    g_mutex_clear(&r->lock);
    g_cond_clear(&r->cond);
}

/* Buffers seen with chunk_id == id (sum over runs). Lock held. */
static guint bufs_for(Rec *r, gint id)
{
    guint i, n = 0;
    for (i = 0; i < r->ntok; i++)
        if (r->tok[i].kind == TOK_BUF && r->tok[i].id == id)
            n += r->tok[i].count;
    return n;
}

static gboolean has_tok(Rec *r, TokKind k, gint id)
{
    guint i;
    for (i = 0; i < r->ntok; i++)
        if (r->tok[i].kind == k && r->tok[i].id == id)
            return TRUE;
    return FALSE;
}

typedef gboolean (*Pred)(Rec *r, gint id, guint n);

static gboolean pred_bufs(Rec *r, gint id, guint n)
{
    return bufs_for(r, id) >= n;
}

static gboolean pred_eos_gap(Rec *r, gint id, guint n)
{
    guint i;
    (void)n;
    for (i = 0; i + 1 < r->ntok; i++)
        if (r->tok[i].kind == TOK_EOS && r->tok[i].id == id && r->tok[i + 1].kind == TOK_GAP)
            return TRUE;
    /* E(id) seen but G not yet: keep waiting; E never seen: keep waiting. */
    return FALSE;
}

static gboolean wait_for(Rec *r, Pred pred, gint id, guint n, gint64 timeout_us)
{
    gint64 end = g_get_monotonic_time() + timeout_us;
    gboolean ok;

    g_mutex_lock(&r->lock);
    while (!(ok = pred(r, id, n)) && !r->overflow)
        if (!g_cond_wait_until(&r->cond, &r->lock, end))
            break;
    ok = pred(r, id, n);
    g_mutex_unlock(&r->lock);
    return ok;
}

/* Collapses the recorded tokens to a string like "S5 B5 E5 G S6 B6 E6 G". */
static gchar *token_string(Rec *r)
{
    GString *s = g_string_new(NULL);
    guint i;
    g_mutex_lock(&r->lock);
    for (i = 0; i < r->ntok; i++) {
        Token *t = &r->tok[i];
        if (s->len)
            g_string_append_c(s, ' ');
        if (t->kind == TOK_GAP)
            g_string_append_c(s, 'G');
        else if (t->id == G_MININT)
            g_string_append_printf(s, "%c?", t->kind);
        else
            g_string_append_printf(s, "%c%d", t->kind, t->id);
    }
    if (r->overflow)
        g_string_append(s, " …overflow");
    g_mutex_unlock(&r->lock);
    return g_string_free(s, FALSE);
}

/* Bus sync handler: messages are counted as they are posted (the pipeline
 * bus flushes on READY->NULL, so popping afterwards would lose them). */
static GstBusSyncReply bus_sync(GstBus *bus, GstMessage *msg, gpointer user)
{
    Rec *r = user;
    (void)bus;

    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "bus ERROR: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_mutex_lock(&r->lock);
        r->errors++;
        g_cond_broadcast(&r->cond);
        g_mutex_unlock(&r->lock);
    }
    else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_APPLICATION) {
        const GstStructure *s = gst_message_get_structure(msg);
        gint id = -1;
        if (s && gst_structure_has_name(s, "dynamic-src-bin-file-change") &&
            gst_structure_get_int(s, "source-id", &id) && id >= 0 && id < 16) {
            g_mutex_lock(&r->lock);
            r->file_change[id]++;
            g_cond_broadcast(&r->cond);
            g_mutex_unlock(&r->lock);
        }
    }
    return GST_BUS_DROP;
}

static gboolean pred_file_change(Rec *r, gint id, guint n)
{
    return (guint)r->file_change[id] >= n;
}

static GstElement *make_pipe(GstElement **src_out, Rec *r)
{
    GstElement *pipe = gst_pipeline_new(NULL);
    GstElement *src = gst_element_factory_make("nvdynamicsrcbin", "dyn");
    GstElement *sink = gst_element_factory_make("fakesink", "sink");
    GstPad *pad;

    if (!pipe || !src || !sink) {
        CHECK(0, "pipeline elements");
        if (pipe)
            gst_object_unref(pipe);
        if (src)
            gst_object_unref(src);
        if (sink)
            gst_object_unref(sink);
        return NULL;
    }
    g_object_set(sink, "sync", FALSE, "qos", FALSE, "async", FALSE, NULL);
    gst_bin_add_many(GST_BIN(pipe), src, sink, NULL);
    if (!gst_element_link(src, sink)) {
        CHECK(0, "link nvdynamicsrcbin ! fakesink");
        gst_object_unref(pipe);
        return NULL;
    }
    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                      sink_probe, r, NULL);
    gst_object_unref(pad);
    {
        GstBus *bus = gst_element_get_bus(pipe);
        gst_bus_set_sync_handler(bus, bus_sync, r, NULL);
        gst_object_unref(bus);
    }
    *src_out = src;
    return pipe;
}

/* Frame ids restart for each source and advance by one per buffer. */
static void check_runs(Rec *r, const gint *ids, guint nids, guint exact_count)
{
    guint i, k;
    gint first_start = G_MININT;

    g_mutex_lock(&r->lock);
    for (k = 0; k < nids; k++) {
        guint runs = 0;
        for (i = 0; i < r->ntok; i++) {
            Token *t = &r->tok[i];
            if (t->kind != TOK_BUF || t->id != ids[k])
                continue;
            runs++;
            CHECK(t->frames_consecutive, "frame_id advances by 1 within a source");
            if (first_start == G_MININT)
                first_start = t->first_frame;
            else
                CHECK(t->first_frame == first_start, "frame_id restarts for each new source");
            if (exact_count)
                CHECK(t->count == exact_count, "every decoded frame of the clip carries meta");
        }
        CHECK(runs == 1, "one contiguous buffer run per source");
    }
    g_mutex_unlock(&r->lock);
}

/* Source meta reaches NvDsFrameMeta user meta via the gstnvdsmeta.h API
 * (what nvstreammux does per input buffer). */
static void check_frame_user_meta(Rec *r)
{
    guint i;

    g_mutex_lock(&r->lock);
    CHECK(r->nheld >= 1, "held at least one buffer for frame-meta conversion");
    for (i = 0; i < r->nheld; i++) {
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame;
        NvDsUserMetaList *l;
        guint found = 0;

        if (!batch) {
            CHECK(0, "nvds_create_batch_meta");
            break;
        }
        frame = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, frame);
        nvds_copy_gst_meta_to_frame_meta(r->held[i], batch, frame);
        for (l = frame->frame_user_meta_list; l; l = l->next) {
            NvDsUserMeta *um = l->data;
            if (um && (gint)um->base_meta.meta_type == r->src_meta_type) {
                const SourcePayload *p = um->user_meta_data;
                found++;
                CHECK(p != NULL, "frame user meta payload present");
                CHECK(p && p->chunk_id == r->held_id[i], "frame user meta chunk_id == source id");
            }
        }
        CHECK(found == 1, "exactly one source user meta on the frame");
        nvds_destroy_batch_meta(batch);
    }
    g_mutex_unlock(&r->lock);
}

/* videotestsrc children never EOS on their own: every source ends through
 * remove-source (active) — the DS "sends EOS for active sources" path. */
static void test_remove_active_meta_and_events(void)
{
    Rec r;
    GstElement *pipe, *src = NULL;
    gchar *toks;
    static const gint ids[] = {5, 6};

    if (!have_factory("videotestsrc")) {
        printf("SKIP videotestsrc factory missing\n");
        return;
    }
    rec_init(&r);
    pipe = make_pipe(&src, &r);
    if (!pipe) {
        rec_clear(&r);
        return;
    }
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");

    g_signal_emit_by_name(src, "add-source", "videotestsrc", 5);
    g_signal_emit_by_name(src, "add-source", "videotestsrc", 6);
    g_signal_emit_by_name(src, "add-source", "videotestsrc", 7);
    /* Queued (not active) source: removed from tracking only. */
    g_signal_emit_by_name(src, "remove-source", 7);

    CHECK(wait_for(&r, pred_bufs, 5, 5, 20 * G_TIME_SPAN_SECOND), "≥5 buffers from source 5");
    g_signal_emit_by_name(src, "remove-source", 5);
    CHECK(wait_for(&r, pred_bufs, 6, 5, 20 * G_TIME_SPAN_SECOND), "≥5 buffers from source 6");
    g_signal_emit_by_name(src, "remove-source", 6);
    CHECK(wait_for(&r, pred_eos_gap, 6, 0, 20 * G_TIME_SPAN_SECOND),
          "custom-eos-event(6) + GAP after removing the last active source");
    CHECK(wait_for(&r, pred_file_change, 6, 1, 20 * G_TIME_SPAN_SECOND),
          "file-change message for source 6");

    gst_element_set_state(pipe, GST_STATE_NULL);

    toks = token_string(&r);
    printf("remove-active tokens: %s\n", toks);
    CHECK(strcmp(toks, "S5 B5 E5 G S6 B6 E6 G") == 0,
          "downstream sequence is S(N) B(N)+ E(N) GAP for each removed active source");
    g_free(toks);

    g_mutex_lock(&r.lock);
    CHECK(r.total_buf > 0, "buffers seen");
    CHECK(r.bad_meta == 0, "every buffer carries exactly one NVIDIA.DECODER.GST_SOURCE meta");
    CHECK(!has_tok(&r, TOK_START, 7) && !has_tok(&r, TOK_EOS, 7) && bufs_for(&r, 7) == 0,
          "queued-then-removed source 7 never streams");
    g_mutex_unlock(&r.lock);
    check_runs(&r, ids, G_N_ELEMENTS(ids), 0);
    check_frame_user_meta(&r);

    g_mutex_lock(&r.lock);
    CHECK(r.errors == 0, "no ERROR on the bus");
    CHECK(r.file_change[5] == 1, "one file-change message for removed active source 5");
    CHECK(r.file_change[6] == 1, "one file-change message for removed active source 6");
    CHECK(r.file_change[7] == 0, "no file-change message for a queued source");
    g_mutex_unlock(&r.lock);

    gst_object_unref(pipe);
    rec_clear(&r);
}

static gboolean run_to_eos(const char *desc)
{
    GError *err = NULL;
    GstElement *p = gst_parse_launch(desc, &err);
    GstBus *bus;
    GstMessage *msg;
    gboolean ok;

    if (!p) {
        g_clear_error(&err);
        return FALSE;
    }
    bus = gst_element_get_bus(p);
    gst_element_set_state(p, GST_STATE_PLAYING);
    msg = gst_bus_timed_pop_filtered(bus, 60 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(p);
    return ok;
}

/* File children reach EOS on their own; the bin advances to the next one. */
static void test_natural_eos_meta_and_events(void)
{
    Rec r;
    GstElement *pipe, *src = NULL;
    char path[] = "/tmp/nvdynamicsrcbin-parity-XXXXXX.mp4";
    gchar *desc, *toks;
    int fd;
    static const gint ids[] = {1, 2};

    if (!have_factory("x264enc") || !have_factory("qtmux") || !have_factory("h264parse") ||
        !have_factory("videotestsrc")) {
        printf("SKIP natural-EOS: x264enc/qtmux/h264parse/videotestsrc missing\n");
        return;
    }
    fd = mkstemps(path, 4);
    if (fd < 0) {
        printf("SKIP natural-EOS: temp path\n");
        return;
    }
    close(fd);
    desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                           "video/x-raw,format=I420,width=128,height=96,framerate=30/1 ! "
                           "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 ! "
                           "h264parse ! qtmux ! filesink location=%s",
                           CLIP_FRAMES, path);
    if (!run_to_eos(desc)) {
        g_free(desc);
        unlink(path);
        printf("SKIP natural-EOS: cannot generate clip\n");
        return;
    }
    g_free(desc);

    rec_init(&r);
    pipe = make_pipe(&src, &r);
    if (!pipe) {
        rec_clear(&r);
        unlink(path);
        return;
    }
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    g_signal_emit_by_name(src, "add-source", path, 1);
    g_signal_emit_by_name(src, "add-source", path, 2);

    if (!wait_for(&r, pred_eos_gap, 2, 0, 30 * G_TIME_SPAN_SECOND)) {
        gchar *t = token_string(&r);
        g_mutex_lock(&r.lock);
        if (r.total_buf == 0 && !has_tok(&r, TOK_START, 1)) {
            /* No decoder path for H.264 on this box: nothing to compare. */
            g_mutex_unlock(&r.lock);
            printf("SKIP natural-EOS: file source produced nothing (%s)\n", t);
            g_free(t);
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(pipe);
            rec_clear(&r);
            unlink(path);
            return;
        }
        g_mutex_unlock(&r.lock);
        g_free(t);
        CHECK(0, "custom-eos-event(2) + GAP after the second clip finishes");
    }
    CHECK(wait_for(&r, pred_file_change, 2, 1, 20 * G_TIME_SPAN_SECOND),
          "file-change message for source 2");
    gst_element_set_state(pipe, GST_STATE_NULL);

    toks = token_string(&r);
    printf("natural-eos tokens: %s\n", toks);
    CHECK(strcmp(toks, "S1 B1 E1 G S2 B2 E2 G") == 0,
          "downstream sequence is S(N) B(N)+ E(N) GAP for each finished source");
    g_free(toks);

    g_mutex_lock(&r.lock);
    CHECK(r.bad_meta == 0, "every decoded buffer carries exactly one source meta");
    g_mutex_unlock(&r.lock);
    check_runs(&r, ids, G_N_ELEMENTS(ids), CLIP_FRAMES);
    check_frame_user_meta(&r);

    g_mutex_lock(&r.lock);
    CHECK(r.errors == 0, "no ERROR on the bus");
    CHECK(r.file_change[1] == 1, "one file-change message for finished source 1");
    CHECK(r.file_change[2] == 1, "one file-change message for finished source 2");
    g_mutex_unlock(&r.lock);

    gst_object_unref(pipe);
    rec_clear(&r);
    unlink(path);
}

typedef struct {
    GstElement *src;
    gint base;
} Churn;

static gpointer churn_thread(gpointer data)
{
    Churn *c = data;
    gint i;

    for (i = 0; i < 150; i++) {
        gint id = c->base + i;
        g_signal_emit_by_name(c->src, "add-source", "videotestsrc", id);
        if (i % 3 == 0)
            g_usleep(g_random_int_range(0, 2000));
        g_signal_emit_by_name(c->src, "remove-source", id - 1);
        g_signal_emit_by_name(c->src, "remove-source", id - (i % 2));
    }
    return NULL;
}

/* Two app threads add and remove sources concurrently while the child EOS
 * path is idle (videotestsrc never ends). Any GLib CRITICAL aborts. */
static void test_concurrent_add_remove(void)
{
    Rec r;
    GstElement *pipe, *src = NULL;
    Churn a, b;
    GThread *ta, *tb;
    GstIterator *it;
    GValue item = G_VALUE_INIT;
    guint sources = 0;
    GLogLevelFlags old;

    if (!have_factory("videotestsrc")) {
        printf("SKIP videotestsrc factory missing\n");
        return;
    }
    rec_init(&r);
    pipe = make_pipe(&src, &r);
    if (!pipe) {
        rec_clear(&r);
        return;
    }
    old = g_log_set_always_fatal(G_LOG_FATAL_MASK | G_LOG_LEVEL_CRITICAL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");

    a.src = src;
    a.base = 1000;
    b.src = src;
    b.base = 5000;
    ta = g_thread_new("churn-a", churn_thread, &a);
    tb = g_thread_new("churn-b", churn_thread, &b);
    g_thread_join(ta);
    g_thread_join(tb);

    /* Every thread left at most its last id queued: never more than one
     * running child next to the bin's own queue. */
    it = gst_bin_iterate_elements(GST_BIN(src));
    while (gst_iterator_next(it, &item) == GST_ITERATOR_OK) {
        GstElement *e = g_value_get_object(&item);
        GstElementFactory *f = gst_element_get_factory(e);
        const gchar *fname = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : "";
        if (g_strcmp0(fname, "queue") != 0 && g_strcmp0(fname, "identity") != 0)
            sources++;
        g_value_reset(&item);
    }
    if (G_IS_VALUE(&item))
        g_value_unset(&item);
    gst_iterator_free(it);
    CHECK(sources <= 1, "at most one source child runs after concurrent add/remove");

    gst_element_set_state(pipe, GST_STATE_NULL);
    g_log_set_always_fatal(old);
    g_mutex_lock(&r.lock);
    CHECK(r.errors == 0, "no ERROR on the bus under concurrent add/remove");
    CHECK(r.bad_meta == 0, "source meta on every buffer under concurrent add/remove");
    g_mutex_unlock(&r.lock);
    gst_object_unref(pipe);
    rec_clear(&r);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!have_factory("nvdynamicsrcbin")) {
        printf("SKIP nvdynamicsrcbin factory missing\n");
        return 0;
    }
    test_remove_active_meta_and_events();
    test_natural_eos_meta_and_events();
    test_concurrent_add_remove();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdynamicsrcbin parity ok\n");
    return 0;
}
