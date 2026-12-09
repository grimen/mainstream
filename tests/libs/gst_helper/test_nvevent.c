/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public gst-nvevent.h stream-segment contract, used the way the Apache
 * stream demux uses it: parse, hand the segment to gst_event_new_segment(),
 * never free it. Run under LeakSanitizer to see a segment handed out as an
 * owned copy. */
#include "gst-nvevent.h"

#include <stdio.h>

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                          \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

int main(void)
{
    gst_init(NULL, NULL);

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

    gst_event_unref(event);
    if (g_fail) {
        fprintf(stderr, "%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvevent stream-segment tests passed\n");
    return 0;
}
