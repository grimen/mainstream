/* SPDX-License-Identifier: Apache-2.0 */
/* Public CPU control-plane contracts; no pads are activated and no GPU is used. */
#include "gst-nvevent.h"
#include "gst-nvquery.h"
#include "gst-nvquery-internal.h"
#include <assert.h>
#include <stdint.h>
#include <dlfcn.h>
#include <string.h>
/* Resolve public entry points so absent candidate APIs become explicit errors. */
static void *required(const char *name)
{
    void *p = dlsym(RTLD_DEFAULT, name);
    if (!p)
        g_printerr("missing public API: %s\n", name);
    assert(p);
    return p;
}
#define F(name) p_##name
__typeof__(&gst_nvevent_new_pad_added) p_gst_nvevent_new_pad_added;
__typeof__(&gst_nvevent_new_pad_deleted) p_gst_nvevent_new_pad_deleted;
__typeof__(&gst_nvevent_new_stream_eos) p_gst_nvevent_new_stream_eos;
__typeof__(&gst_nvevent_new_stream_reset) p_gst_nvevent_new_stream_reset;
__typeof__(&gst_nvevent_new_stream_segment) p_gst_nvevent_new_stream_segment;
__typeof__(&gst_nvevent_new_stream_start) p_gst_nvevent_new_stream_start;
__typeof__(&gst_nvevent_parse_pad_added) p_gst_nvevent_parse_pad_added;
__typeof__(&gst_nvevent_parse_pad_deleted) p_gst_nvevent_parse_pad_deleted;
__typeof__(&gst_nvevent_parse_stream_eos) p_gst_nvevent_parse_stream_eos;
__typeof__(&gst_nvevent_parse_stream_reset) p_gst_nvevent_parse_stream_reset;
__typeof__(&gst_nvevent_parse_stream_segment) p_gst_nvevent_parse_stream_segment;
__typeof__(&gst_nvevent_parse_stream_start) p_gst_nvevent_parse_stream_start;
__typeof__(&gst_nvquery_batch_size_new) p_gst_nvquery_batch_size_new;
__typeof__(&gst_nvquery_batch_size_parse) p_gst_nvquery_batch_size_parse;
__typeof__(&gst_nvquery_batch_size_set) p_gst_nvquery_batch_size_set;
__typeof__(&gst_nvquery_is_batch_size) p_gst_nvquery_is_batch_size;
__typeof__(&gst_nvquery_is_numStreams_size) p_gst_nvquery_is_numStreams_size;
__typeof__(&gst_nvquery_is_preprocess_poolsize) p_gst_nvquery_is_preprocess_poolsize;
__typeof__(&gst_nvquery_numStreams_size_new) p_gst_nvquery_numStreams_size_new;
__typeof__(&gst_nvquery_numStreams_size_parse) p_gst_nvquery_numStreams_size_parse;
__typeof__(&gst_nvquery_numStreams_size_set) p_gst_nvquery_numStreams_size_set;
__typeof__(&gst_nvquery_preprocess_poolsize_gieid_parse)
    p_gst_nvquery_preprocess_poolsize_gieid_parse;
__typeof__(&gst_nvquery_preprocess_poolsize_new) p_gst_nvquery_preprocess_poolsize_new;
__typeof__(&gst_nvquery_preprocess_poolsize_parse) p_gst_nvquery_preprocess_poolsize_parse;
__typeof__(&gst_nvquery_preprocess_poolsize_set) p_gst_nvquery_preprocess_poolsize_set;
static const char *perf_names[] = {"gst_nvevent_new_pad_added",
                                   "gst_nvevent_parse_pad_added",
                                   "gst_nvevent_new_pad_deleted",
                                   "gst_nvevent_parse_pad_deleted",
                                   "gst_nvevent_new_stream_eos",
                                   "gst_nvevent_parse_stream_eos",
                                   "gst_nvevent_new_stream_reset",
                                   "gst_nvevent_parse_stream_reset",
                                   "gst_nvevent_new_stream_segment",
                                   "gst_nvevent_parse_stream_segment",
                                   "gst_nvevent_new_stream_start",
                                   "gst_nvevent_parse_stream_start",
                                   "gst_nvquery_batch_size_new",
                                   "gst_nvquery_is_batch_size",
                                   "gst_nvquery_batch_size_set",
                                   "gst_nvquery_batch_size_parse",
                                   "gst_nvquery_numStreams_size_new",
                                   "gst_nvquery_is_numStreams_size",
                                   "gst_nvquery_numStreams_size_set",
                                   "gst_nvquery_numStreams_size_parse",
                                   "gst_nvquery_preprocess_poolsize_new",
                                   "gst_nvquery_is_preprocess_poolsize",
                                   "gst_nvquery_preprocess_poolsize_set",
                                   "gst_nvquery_preprocess_poolsize_parse",
                                   "gst_nvquery_preprocess_poolsize_gieid_parse",
                                   "gst_nvquery_ntp_sync_new",
                                   "gst_nvquery_is_ntp_sync",
                                   "gst_nvquery_ntp_sync_set",
                                   "gst_nvquery_ntp_sync_parse"};
static const int perf_serial = 0;
static __typeof__(&gst_nvquery_ntp_sync_new) p_gst_nvquery_ntp_sync_new;
static __typeof__(&gst_nvquery_is_ntp_sync) p_gst_nvquery_is_ntp_sync;
static __typeof__(&gst_nvquery_ntp_sync_set) p_gst_nvquery_ntp_sync_set;
static __typeof__(&gst_nvquery_ntp_sync_parse) p_gst_nvquery_ntp_sync_parse;
struct perf_fixture {
    _NtpData ntp, parsed_ntp;
    GstEvent *event;
    GstQuery *query;
    GstSegment segment;
    GstSegment *parsed_segment;
    gchar *stream;
    guint source, value;
    gboolean ok;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
    p_gst_nvquery_ntp_sync_new = dlsym(RTLD_DEFAULT, "gst_nvquery_ntp_sync_new");
    p_gst_nvquery_is_ntp_sync = dlsym(RTLD_DEFAULT, "gst_nvquery_is_ntp_sync");
    p_gst_nvquery_ntp_sync_set = dlsym(RTLD_DEFAULT, "gst_nvquery_ntp_sync_set");
    p_gst_nvquery_ntp_sync_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_ntp_sync_parse");
    p_gst_nvevent_new_pad_added = dlsym(RTLD_DEFAULT, "gst_nvevent_new_pad_added");
    p_gst_nvevent_new_pad_deleted = dlsym(RTLD_DEFAULT, "gst_nvevent_new_pad_deleted");
    p_gst_nvevent_new_stream_eos = dlsym(RTLD_DEFAULT, "gst_nvevent_new_stream_eos");
    p_gst_nvevent_new_stream_reset = dlsym(RTLD_DEFAULT, "gst_nvevent_new_stream_reset");
    p_gst_nvevent_new_stream_segment = dlsym(RTLD_DEFAULT, "gst_nvevent_new_stream_segment");
    p_gst_nvevent_new_stream_start = dlsym(RTLD_DEFAULT, "gst_nvevent_new_stream_start");
    p_gst_nvevent_parse_pad_added = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_pad_added");
    p_gst_nvevent_parse_pad_deleted = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_pad_deleted");
    p_gst_nvevent_parse_stream_eos = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_stream_eos");
    p_gst_nvevent_parse_stream_reset = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_stream_reset");
    p_gst_nvevent_parse_stream_segment = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_stream_segment");
    p_gst_nvevent_parse_stream_start = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_stream_start");
    p_gst_nvquery_batch_size_new = dlsym(RTLD_DEFAULT, "gst_nvquery_batch_size_new");
    p_gst_nvquery_batch_size_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_batch_size_parse");
    p_gst_nvquery_batch_size_set = dlsym(RTLD_DEFAULT, "gst_nvquery_batch_size_set");
    p_gst_nvquery_is_batch_size = dlsym(RTLD_DEFAULT, "gst_nvquery_is_batch_size");
    p_gst_nvquery_is_numStreams_size = dlsym(RTLD_DEFAULT, "gst_nvquery_is_numStreams_size");
    p_gst_nvquery_is_preprocess_poolsize =
        dlsym(RTLD_DEFAULT, "gst_nvquery_is_preprocess_poolsize");
    p_gst_nvquery_numStreams_size_new = dlsym(RTLD_DEFAULT, "gst_nvquery_numStreams_size_new");
    p_gst_nvquery_numStreams_size_parse = dlsym(RTLD_DEFAULT, "gst_nvquery_numStreams_size_parse");
    p_gst_nvquery_numStreams_size_set = dlsym(RTLD_DEFAULT, "gst_nvquery_numStreams_size_set");
    p_gst_nvquery_preprocess_poolsize_gieid_parse =
        dlsym(RTLD_DEFAULT, "gst_nvquery_preprocess_poolsize_gieid_parse");
    p_gst_nvquery_preprocess_poolsize_new =
        dlsym(RTLD_DEFAULT, "gst_nvquery_preprocess_poolsize_new");
    p_gst_nvquery_preprocess_poolsize_parse =
        dlsym(RTLD_DEFAULT, "gst_nvquery_preprocess_poolsize_parse");
    p_gst_nvquery_preprocess_poolsize_set =
        dlsym(RTLD_DEFAULT, "gst_nvquery_preprocess_poolsize_set");
}
static GstEvent *new_event(struct perf_fixture *f, size_t kind)
{
    switch (kind) {
        case 0:
            return F(gst_nvevent_new_pad_added)(7);
        case 1:
            return F(gst_nvevent_new_pad_deleted)(7);
        case 2:
            return F(gst_nvevent_new_stream_eos)(7);
        case 3:
            return F(gst_nvevent_new_stream_reset)(7);
        case 4:
            return F(gst_nvevent_new_stream_segment)(7, &f->segment);
        default:
            return F(gst_nvevent_new_stream_start)(7, "cpu-stream-7");
    }
}
static GstQuery *new_query(size_t kind)
{
    switch (kind) {
        case 0:
            return F(gst_nvquery_batch_size_new)();
        case 1:
            return F(gst_nvquery_numStreams_size_new)();
        default:
            return F(gst_nvquery_preprocess_poolsize_new)(17);
    }
}
static void set_query(GstQuery *query, size_t kind)
{
    switch (kind) {
        case 0:
            F(gst_nvquery_batch_size_set)(query, 4);
            break;
        case 1:
            F(gst_nvquery_numStreams_size_set)(query, 4);
            break;
        default:
            F(gst_nvquery_preprocess_poolsize_set)(query, 4);
            break;
    }
}
static gboolean parse_query(GstQuery *query, size_t kind, guint *out)
{
    switch (kind) {
        case 0:
            return F(gst_nvquery_batch_size_parse)(query, out);
        case 1:
            return F(gst_nvquery_numStreams_size_parse)(query, out);
        default:
            return F(gst_nvquery_preprocess_poolsize_parse)(query, out);
    }
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    required(perf_names[which]);
    memset(f, 0, sizeof(*f));
    if (which >= 25) {
        f->ntp.ntp_time_epoch_ns = UINT64_C(1700000000000000000);
        f->ntp.frame_timestamp = 42 * GST_SECOND;
        f->ntp.avg_frame_time = GST_SECOND / 30;
        if (which != 25) {
            f->query = F(gst_nvquery_ntp_sync_new)();
            F(gst_nvquery_ntp_sync_set)(f->query, &f->ntp);
        }
        return;
    }
    gst_segment_init(&f->segment, GST_FORMAT_TIME);
    f->segment.start = GST_SECOND;
    f->segment.stop = 9 * GST_SECOND;
    f->segment.position = 2 * GST_SECOND;
    if (which < 12) {
        if (which % 2)
            f->event = new_event(f, which / 2);
    }
    else {
        size_t local = which - 12;
        if (local % 4 || local == 12) {
            f->query = new_query(local / 4);
            set_query(f->query, local / 4);
        }
    }
}
static void parse_event(struct perf_fixture *f, size_t kind)
{
    switch (kind) {
        case 0:
            F(gst_nvevent_parse_pad_added)(f->event, &f->source);
            break;
        case 1:
            F(gst_nvevent_parse_pad_deleted)(f->event, &f->source);
            break;
        case 2:
            F(gst_nvevent_parse_stream_eos)(f->event, &f->source);
            break;
        case 3:
            F(gst_nvevent_parse_stream_reset)(f->event, &f->source);
            break;
        case 4:
            F(gst_nvevent_parse_stream_segment)(f->event, &f->source, &f->parsed_segment);
            break;
        default:
            F(gst_nvevent_parse_stream_start)(f->event, &f->source, &f->stream);
            break;
    }
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    if (which >= 25) {
        switch (which) {
            case 25:
                f->query = F(gst_nvquery_ntp_sync_new)();
                break;
            case 26:
                f->ok = F(gst_nvquery_is_ntp_sync)(f->query);
                break;
            case 27:
                F(gst_nvquery_ntp_sync_set)(f->query, &f->ntp);
                break;
            case 28:
                f->ok = F(gst_nvquery_ntp_sync_parse)(f->query, &f->parsed_ntp);
                break;
        }
        return;
    }
    if (which < 12) {
        if (which % 2)
            parse_event(f, which / 2);
        else
            f->event = new_event(f, which / 2);
        return;
    }
    size_t local = which - 12, kind = local / 4;
    if (local == 12) {
        f->ok = F(gst_nvquery_preprocess_poolsize_gieid_parse)(f->query, &f->value);
        return;
    }
    switch (local % 4) {
        case 0:
            f->query = new_query(kind);
            break;
        case 1:
            f->ok = kind == 0   ? F(gst_nvquery_is_batch_size)(f->query)
                    : kind == 1 ? F(gst_nvquery_is_numStreams_size)(f->query)
                                : F(gst_nvquery_is_preprocess_poolsize)(f->query);
            break;
        case 2:
            set_query(f->query, kind);
            break;
        case 3:
            f->ok = parse_query(f->query, kind, &f->value);
            break;
    }
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    if (which >= 25) {
        assert(f->query);
        if (which == 26) {
            assert(f->ok);
            return;
        }
        if (which == 25)
            F(gst_nvquery_ntp_sync_set)(f->query, &f->ntp);
        if (which != 28)
            f->ok = F(gst_nvquery_ntp_sync_parse)(f->query, &f->parsed_ntp);
        assert(f->ok && f->parsed_ntp.ntp_time_epoch_ns == f->ntp.ntp_time_epoch_ns);
        assert(f->parsed_ntp.frame_timestamp == f->ntp.frame_timestamp);
        assert(f->parsed_ntp.avg_frame_time == f->ntp.avg_frame_time);
        return;
    }
    if (which < 12) {
        assert(f->event);
        if (!(which % 2))
            parse_event(f, which / 2);
        assert(f->source == 7);
        if (which / 2 == 4) {
            assert(f->parsed_segment);
            assert(f->parsed_segment->format == GST_FORMAT_TIME);
            assert(f->parsed_segment->start == f->segment.start);
            assert(f->parsed_segment->stop == f->segment.stop);
            assert(f->parsed_segment->position == f->segment.position);
        }
        if (which / 2 == 5)
            assert(f->stream && !strcmp(f->stream, "cpu-stream-7"));
        return;
    }
    assert(f->query);
    size_t local = which - 12, kind = local / 4;
    if (local == 12) {
        assert(f->ok && f->value == 17);
        return;
    }
    switch (local % 4) {
        case 0:
            set_query(f->query, kind);
            assert(parse_query(f->query, kind, &f->value));
            assert(f->value == 4);
            break;
        case 1:
            assert(f->ok);
            break;
        case 2:
            assert(parse_query(f->query, kind, &f->value) && f->value == 4);
            break;
        case 3:
            assert(f->ok && f->value == 4);
            break;
    }
}
/* A parsed segment is either the event's own boxed value or a copy handed to
 * the caller. Only a copy is released here; the event releases its own. */
static gboolean segment_owned_by_event(GstEvent *event, const GstSegment *segment)
{
    const GstStructure *s = event ? gst_event_get_structure(event) : NULL;
    for (gint i = 0; s && i < gst_structure_n_fields(s); i++) {
        const GValue *v = gst_structure_get_value(s, gst_structure_nth_field_name(s, i));
        if (v && G_VALUE_HOLDS(v, GST_TYPE_SEGMENT) && g_value_get_boxed(v) == segment)
            return TRUE;
    }
    return FALSE;
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
    g_free(f->stream);
    if (f->parsed_segment && !segment_owned_by_event(f->event, f->parsed_segment))
        gst_segment_free(f->parsed_segment);
    if (f->event)
        gst_event_unref(f->event);
    if (f->query)
        gst_query_unref(f->query);
}
/* Keep dispatch outside short read-only observation loops. */
static void perf_repeat(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    switch (which) {
        case 13:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = F(gst_nvquery_is_batch_size)(f->query);
            break;
        case 17:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = F(gst_nvquery_is_numStreams_size)(f->query);
            break;
        case 21:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = F(gst_nvquery_is_preprocess_poolsize)(f->query);
            break;
        case 26:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = F(gst_nvquery_is_ntp_sync)(f->query);
            break;
        default:
            assert(!"not a declared read-only call");
    }
}
#define PERF_REPEAT_INVOKE perf_repeat
#include "bench_driver.h"
