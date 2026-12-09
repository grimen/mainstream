/* SPDX-License-Identifier: Apache-2.0 */
/* Updated video caps consumed by the Apache streamdemux update-caps handler. */
#include "gst-nvevent.h"
#include <assert.h>
#include <dlfcn.h>
#include <string.h>
static __typeof__(&gst_nvevent_new_update_caps) make;
static const char *perf_names[] = {"gst_nvevent_new_update_caps"};
static const int perf_serial = 0;
struct perf_fixture {
    GstStructure *caps;
    GstEvent *event;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
    make = dlsym(RTLD_DEFAULT, perf_names[0]);
}
static void perf_setup(struct perf_fixture *f, size_t w)
{
    (void)w;
    assert(make);
    memset(f, 0, sizeof(*f));
    f->caps = gst_structure_new("video/x-raw", "format", G_TYPE_STRING, "RGBA", "framerate",
                                GST_TYPE_FRACTION, 30, 1, NULL);
}
static void perf_invoke(struct perf_fixture *f, size_t w)
{
    (void)w;
    f->event = make(7, 320, 240, f->caps, "cpu-stream", FALSE);
}
static void perf_check(struct perf_fixture *f, size_t w)
{
    (void)w;
    assert(f->event && GST_EVENT_TYPE(f->event) == GST_NVEVENT_UPDATE_CAPS);
    const GstStructure *s = gst_event_get_structure(f->event);
    guint id = 0, width = 0, height = 0;
    assert(gst_structure_get_uint(s, "stream-id", &id) && id == 7);
    assert(gst_structure_get_uint(s, "width-val", &width) && width == 320);
    assert(gst_structure_get_uint(s, "height-val", &height) && height == 240);
    assert(!g_strcmp0(gst_structure_get_string(s, "stream-id-str"), "cpu-stream"));
    const GValue *r = gst_structure_get_value(s, "frame-rate");
    assert(r && GST_VALUE_HOLDS_FRACTION(r) && gst_value_get_fraction_numerator(r) == 30 &&
           gst_value_get_fraction_denominator(r) == 1);
    /* Sticky-multi caps events must remain distinct for different streams and
     * audio/video identities when a mux stores them on the same pad. */
    GstStructure *audio = gst_structure_new("audio/x-raw", "rate", G_TYPE_INT, 48000, NULL);
    GstEvent *a = make(7, 0, 0, audio, "audio-stream", TRUE);
    GstEvent *b = make(8, 320, 240, f->caps, "other-stream", FALSE);
    assert(a && b);
    const GstStructure *as = gst_event_get_structure(a), *bs = gst_event_get_structure(b);
    assert(g_strcmp0(gst_structure_get_name(s), gst_structure_get_name(as)) != 0);
    assert(g_strcmp0(gst_structure_get_name(s), gst_structure_get_name(bs)) != 0);
    assert(gst_structure_get_uint(as, "stream-id", &id) && id == 7);
    assert(!g_strcmp0(gst_structure_get_string(as, "stream-id-str"), "audio-stream"));
    gst_event_unref(a);
    gst_event_unref(b);
    gst_structure_free(audio);
}
static void perf_cleanup(struct perf_fixture *f, size_t w)
{
    (void)w;
    gst_event_unref(f->event);
    gst_structure_free(f->caps);
}
#include "bench_driver.h"
