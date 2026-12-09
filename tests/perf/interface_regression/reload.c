/* SPDX-License-Identifier: Apache-2.0 */
/* Public reload-event contract: construct/parse an active stream configuration. */
#include "gst-nvdscustomevent.h"
#include <assert.h>
#include <string.h>
static const char *perf_names[] = {"gst_nvevent_infer_interval_update",
                                   "gst_nvevent_parse_infer_interval_update",
                                   "gst_nvevent_nvtracker_config_update",
                                   "gst_nvevent_parse_nvtracker_config_update",
                                   "gst_nvevent_analytics_reload_config_update",
                                   "gst_nvevent_parse_analytics_reload_config_update"};
static const int perf_serial = 0;
struct perf_fixture {
    GstEvent *event;
    gchar *stream, *config;
    guint interval;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
}
static GstEvent *make_event(size_t kind)
{
    if (kind == 0)
        return gst_nvevent_infer_interval_update("7", 7);
    if (kind == 1)
        return gst_nvevent_nvtracker_config_update("7", "/tmp/tracker.yml");
    return gst_nvevent_analytics_reload_config_update("/tmp/analytics.yml");
}
static void parse_event(struct perf_fixture *f, size_t kind)
{
    if (kind == 0)
        gst_nvevent_parse_infer_interval_update(f->event, &f->stream, &f->interval);
    else if (kind == 1)
        gst_nvevent_parse_nvtracker_config_update(f->event, &f->stream, &f->config);
    else
        gst_nvevent_parse_analytics_reload_config_update(f->event, &f->config);
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    memset(f, 0, sizeof(*f));
    if (which % 2) {
        f->event = make_event(which / 2);
        assert(f->event);
    }
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    if (which % 2)
        parse_event(f, which / 2);
    else
        f->event = make_event(which / 2);
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    assert(f->event);
    if (!(which % 2))
        parse_event(f, which / 2);
    if (which < 4)
        assert(f->stream && !strcmp(f->stream, "7"));
    if (which < 2)
        assert(f->interval == 7);
    else
        assert(f->config &&
               !strcmp(f->config, which < 4 ? "/tmp/tracker.yml" : "/tmp/analytics.yml"));
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
    g_free(f->stream);
    g_free(f->config);
    gst_event_unref(f->event);
}
#include "bench_driver.h"
