/* SPDX-License-Identifier: Apache-2.0 */
/* Frozen MainStream exports; keep reference absence explicit, never substitute
 * an unrelated SDK static function with a different signature. */
#include <assert.h>
#include <dlfcn.h>
#include <gst/gst.h>
#include <string.h>
static gint64 (*utc)(void);
static guint (*watch)(GstElement *, GMainLoop *);
static const char *perf_names[] = {"nvds_get_current_utc_time", "nvds_bin_bus_handler"};
/* A bus-handler fixture requires a real pipeline. Keep its descriptor-owning
 * lifetime sequential rather than retaining 1,024 pipelines at once. */
static const int perf_serial = 1;
struct perf_fixture {
    GstElement *pipeline;
    GMainLoop *loop;
    gint64 time;
    guint watch;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
    utc = dlsym(RTLD_DEFAULT, perf_names[0]);
    watch = dlsym(RTLD_DEFAULT, perf_names[1]);
}
static void perf_setup(struct perf_fixture *f, size_t w)
{
    assert(dlsym(RTLD_DEFAULT, perf_names[w]));
    memset(f, 0, sizeof(*f));
    if (w) {
        f->pipeline = gst_pipeline_new(NULL);
        f->loop = g_main_loop_new(NULL, FALSE);
    }
}
static void perf_invoke(struct perf_fixture *f, size_t w)
{
    if (w)
        f->watch = watch(f->pipeline, f->loop);
    else
        f->time = utc();
}
static void perf_check(struct perf_fixture *f, size_t w)
{
    if (w)
        assert(f->watch);
    else {
        gint64 now = g_get_real_time() / 1000;
        assert(f->time > now - 10000 && f->time <= now);
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t w)
{
    if (w) {
        assert(g_source_remove(f->watch));
        g_main_loop_unref(f->loop);
        gst_object_unref(f->pipeline);
    }
}
#include "bench_driver.h"
