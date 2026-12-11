/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public gst-nvevent.h contract. Stream-segment is used the way the Apache
 * stream demux uses it: parse, hand the segment to gst_event_new_segment(),
 * never free it. Run under LeakSanitizer to see a segment handed out as an
 * owned copy. The source-id events round-trip through their parse function,
 * and update-caps carries the fields the Apache nvstreamdemux reads. */
#include "gst-nvevent.h"

#include <stdio.h>
#include <string.h>

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                          \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef GstEvent *(*NewSourceEvent)(guint);
typedef void (*ParseSourceEvent)(GstEvent *, guint *);

/* Each source-id event has its header type, is a serialized downstream
 * event, and parses back the source id it was made with. */
static void check_source_event(const char *what, NewSourceEvent make, ParseSourceEvent parse,
                               GstNvEventType type)
{
    static const guint ids[] = {0, 1, 63, G_MAXUINT};
    for (guint i = 0; i < G_N_ELEMENTS(ids); i++) {
        GstEvent *event = make(ids[i]);
        CHECK(event != NULL, what);
        if (!event)
            continue;
        CHECK(GST_EVENT_TYPE(event) == (GstEventType)type, what);
        CHECK(GST_EVENT_IS_DOWNSTREAM(event) && GST_EVENT_IS_SERIALIZED(event), what);
        guint source = ids[i] + 1;
        parse(event, &source);
        CHECK(source == ids[i], what);
        parse(event, NULL); /* the output may be omitted */
        gst_event_unref(event);
    }
}

static void check_source_events(void)
{
    check_source_event("pad-added", gst_nvevent_new_pad_added, gst_nvevent_parse_pad_added,
                       GST_NVEVENT_PAD_ADDED);
    check_source_event("pad-deleted", gst_nvevent_new_pad_deleted, gst_nvevent_parse_pad_deleted,
                       GST_NVEVENT_PAD_DELETED);
    check_source_event("stream-eos", gst_nvevent_new_stream_eos, gst_nvevent_parse_stream_eos,
                       GST_NVEVENT_STREAM_EOS);
    check_source_event("stream-reset", gst_nvevent_new_stream_reset, gst_nvevent_parse_stream_reset,
                       GST_NVEVENT_STREAM_RESET);
}

static guint sticky_count(GstPad *pad, GstNvEventType type)
{
    guint kept = 0;
    for (guint i = 0; i < 8; i++) {
        GstEvent *e = gst_pad_get_sticky_event(pad, (GstEventType)type, i);
        if (e) {
            kept++;
            gst_event_unref(e);
        }
    }
    return kept;
}

static GstEvent *segment_for(guint source_id)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    return gst_nvevent_new_stream_segment(source_id, &seg);
}

static GstEvent *start_for(guint source_id)
{
    gchar id[] = "s";
    return gst_nvevent_new_stream_start(source_id, id);
}

/* gst-nvevent.h: every per-source event is STICKY | STICKY_MULTI "to ensure that
 * events are not dropped in case of leaky queue". A pad's sticky store keeps one
 * STICKY_MULTI event per structure name, so a second source's event must not
 * replace the first source's event; a repeat for the same source replaces it. */
static void check_sticky_per_source(const char *what, NewSourceEvent make, GstNvEventType type)
{
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_active(pad, TRUE);
    GstEvent *a = make(0), *b = make(1), *a2 = make(0);
    CHECK(GST_EVENT_IS_STICKY(a), what);
    gst_pad_store_sticky_event(pad, a);
    gst_pad_store_sticky_event(pad, b);
    CHECK(sticky_count(pad, type) == 2, what);
    gst_pad_store_sticky_event(pad, a2);
    CHECK(sticky_count(pad, type) == 2, what);
    guint ids = 0;
    for (guint i = 0; i < 2; i++) {
        GstEvent *e = gst_pad_get_sticky_event(pad, (GstEventType)type, i);
        guint id = 99;
        if (e) {
            const GstStructure *s = gst_event_get_structure(e);
            gst_structure_get_uint(s, "source-id", &id);
            gst_event_unref(e);
        }
        ids |= 1u << (id < 31 ? id : 31);
    }
    CHECK(ids == 3u, what);
    gst_event_unref(a);
    gst_event_unref(b);
    gst_event_unref(a2);
    gst_object_unref(pad);
}

static void check_sticky_events(void)
{
    check_sticky_per_source("sticky pad-added per source", gst_nvevent_new_pad_added,
                            GST_NVEVENT_PAD_ADDED);
    check_sticky_per_source("sticky pad-deleted per source", gst_nvevent_new_pad_deleted,
                            GST_NVEVENT_PAD_DELETED);
    check_sticky_per_source("sticky stream-eos per source", gst_nvevent_new_stream_eos,
                            GST_NVEVENT_STREAM_EOS);
    check_sticky_per_source("sticky stream-reset per source", gst_nvevent_new_stream_reset,
                            GST_NVEVENT_STREAM_RESET);
    check_sticky_per_source("sticky stream-segment per source", segment_for,
                            GST_NVEVENT_STREAM_SEGMENT);
    check_sticky_per_source("sticky stream-start per source", start_for, GST_NVEVENT_STREAM_START);
}

static void check_stream_start(void)
{
    gchar name[] = "stream-7";
    GstEvent *event = gst_nvevent_new_stream_start(7, name);
    CHECK(event && GST_EVENT_TYPE(event) == (GstEventType)GST_NVEVENT_STREAM_START,
          "stream-start type");
    guint source = 0;
    gchar *stream_id = NULL;
    gst_nvevent_parse_stream_start(event, &source, &stream_id);
    CHECK(source == 7, "stream-start source");
    CHECK(stream_id && strcmp(stream_id, name) == 0 && stream_id != name,
          "stream-start stream id is a copy");
    g_free(stream_id);
    source = 0;
    gst_nvevent_parse_stream_start(event, &source, NULL);
    CHECK(source == 7, "stream-start source without stream id output");
    stream_id = NULL;
    gst_nvevent_parse_stream_start(event, NULL, &stream_id);
    CHECK(stream_id && strcmp(stream_id, name) == 0, "stream-start stream id without source");
    g_free(stream_id);
    gst_event_unref(event);

    /* no stream id given: none parsed back */
    event = gst_nvevent_new_stream_start(8, NULL);
    stream_id = name;
    gst_nvevent_parse_stream_start(event, &source, &stream_id);
    CHECK(source == 8 && stream_id == NULL, "stream-start without a stream id");
    gst_event_unref(event);
}

/* Fields read by gstnvstreamdemux.cpp on GST_NVEVENT_UPDATE_CAPS. */
static void check_update_caps(void)
{
    GstStructure *caps =
        gst_structure_new("video/x-raw", "framerate", GST_TYPE_FRACTION, 30000, 1001, NULL);
    gchar sid[] = "video-stream-3";
    GstEvent *event = gst_nvevent_new_update_caps(3, 1920, 1080, caps, sid, FALSE);
    CHECK(event && GST_EVENT_TYPE(event) == (GstEventType)GST_NVEVENT_UPDATE_CAPS,
          "update-caps type");
    const GstStructure *s = event ? gst_event_get_structure(event) : NULL;
    guint stream = 0, width = 0, height = 0;
    CHECK(s && gst_structure_get_uint(s, "stream-id", &stream) && stream == 3,
          "update-caps stream-id");
    CHECK(s && g_strcmp0(gst_structure_get_string(s, "stream-id-str"), sid) == 0,
          "update-caps stream-id-str");
    CHECK(s && gst_structure_get_uint(s, "width-val", &width) && width == 1920,
          "update-caps width-val");
    CHECK(s && gst_structure_get_uint(s, "height-val", &height) && height == 1080,
          "update-caps height-val");
    gint num = 0, den = 0;
    CHECK(s && gst_structure_get_fraction(s, "frame-rate", &num, &den) && num == 30000 &&
              den == 1001,
          "update-caps frame-rate from the caps");
    /* the caller keeps ownership of the caps structure */
    CHECK(gst_structure_has_field(caps, "framerate"), "caller caps untouched");

    /* video without a frame rate in the caps, or no caps at all */
    GstStructure *bare = gst_structure_new_empty("video/x-raw");
    GstEvent *no_rate = gst_nvevent_new_update_caps(4, 640, 480, bare, sid, FALSE);
    s = gst_event_get_structure(no_rate);
    CHECK(!gst_structure_has_field(s, "frame-rate"), "no frame-rate without one in caps");
    CHECK(gst_structure_get_uint(s, "width-val", &width) && width == 640, "bare caps width");
    gst_event_unref(no_rate);
    gst_structure_free(bare);
    GstEvent *no_caps = gst_nvevent_new_update_caps(5, 320, 240, NULL, sid, FALSE);
    s = gst_event_get_structure(no_caps);
    CHECK(gst_structure_get_uint(s, "height-val", &height) && height == 240, "NULL caps height");
    CHECK(!gst_structure_has_field(s, "frame-rate"), "no frame-rate without caps");
    gst_event_unref(no_caps);

    /* audio: stream identity only */
    gchar aid[] = "audio-stream-3";
    GstEvent *audio = gst_nvevent_new_update_caps(3, 0, 0, caps, aid, TRUE);
    s = gst_event_get_structure(audio);
    CHECK(GST_EVENT_TYPE(audio) == (GstEventType)GST_NVEVENT_UPDATE_CAPS, "audio type");
    CHECK(gst_structure_get_uint(s, "stream-id", &stream) && stream == 3, "audio stream-id");
    CHECK(g_strcmp0(gst_structure_get_string(s, "stream-id-str"), aid) == 0, "audio stream-id-str");

    /* Per-stream update-caps are separate sticky events (STICKY_MULTI): the
     * audio and video update for pad 3 and the one for pad 4 all stay. */
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_active(pad, TRUE);
    GstEvent *other_pad = gst_nvevent_new_update_caps(4, 640, 480, NULL, sid, FALSE);
    gst_pad_store_sticky_event(pad, event);
    gst_pad_store_sticky_event(pad, audio);
    gst_pad_store_sticky_event(pad, other_pad);
    guint kept = 0;
    for (guint i = 0; i < 4; i++) {
        GstEvent *e = gst_pad_get_sticky_event(pad, (GstEventType)GST_NVEVENT_UPDATE_CAPS, i);
        if (e) {
            kept++;
            gst_event_unref(e);
        }
    }
    CHECK(kept == 3, "update-caps for distinct streams and media do not replace each other");
    gst_object_unref(pad);
    gst_event_unref(other_pad);
    gst_event_unref(audio);
    gst_event_unref(event);
    gst_structure_free(caps);
}

int main(void)
{
    gst_init(NULL, NULL);
    check_source_events();
    check_sticky_events();
    check_stream_start();
    check_update_caps();

    GstSegment in;
    gst_segment_init(&in, GST_FORMAT_TIME);
    in.start = GST_SECOND;
    in.stop = 9 * GST_SECOND;
    in.position = 2 * GST_SECOND;

    CHECK(gst_nvevent_new_stream_segment(3, NULL) == NULL, "no event without a segment");

    GstEvent *event = gst_nvevent_new_stream_segment(11, &in);
    CHECK(event != NULL, "new stream-segment event");
    CHECK(GST_EVENT_TYPE(event) == (GstEventType)GST_NVEVENT_STREAM_SEGMENT, "event type");
    in.start = 5 * GST_SECOND; /* the event does not alias the caller's segment */

    for (int round = 0; round < 3; round++) {
        GstSegment *out = NULL;
        guint source = 99;
        gst_nvevent_parse_stream_segment(event, &source, &out);
        CHECK(source == 11, "source id");
        CHECK(out != NULL && out != &in, "segment parsed");
        if (!out)
            break;
        CHECK(out->format == GST_FORMAT_TIME && out->start == GST_SECOND &&
                  out->stop == 9 * GST_SECOND && out->position == 2 * GST_SECOND,
              "segment fields");
        /* what the demux does with it; nothing here releases `out` */
        GstEvent *downstream = gst_event_new_segment(out);
        const GstSegment *sent = NULL;
        gst_event_parse_segment(downstream, &sent);
        CHECK(sent && sent->start == GST_SECOND && sent->stop == 9 * GST_SECOND,
              "segment usable for a downstream segment event");
        gst_event_unref(downstream);
    }

    /* either output may be omitted */
    guint only_source = 0;
    gst_nvevent_parse_stream_segment(event, &only_source, NULL);
    CHECK(only_source == 11, "source id without a segment output");
    GstSegment *only_segment = NULL;
    gst_nvevent_parse_stream_segment(event, NULL, &only_segment);
    CHECK(only_segment && only_segment->stop == 9 * GST_SECOND, "segment without a source output");

    /* a different event type leaves the outputs alone */
    GstEvent *eos = gst_nvevent_new_stream_eos(4);
    GstSegment *untouched = NULL;
    guint untouched_source = 77;
    gst_nvevent_parse_stream_segment(eos, &untouched_source, &untouched);
    CHECK(untouched == NULL && untouched_source == 77, "other events are not parsed as segments");
    gst_event_unref(eos);
    gst_nvevent_parse_stream_segment(NULL, &untouched_source, &untouched);
    CHECK(untouched == NULL && untouched_source == 77, "NULL event is not parsed");

    gst_event_unref(event);
    if (g_fail) {
        fprintf(stderr, "%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvevent contract tests passed\n");
    return 0;
}
