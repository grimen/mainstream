/* SPDX-License-Identifier: Apache-2.0 */
#include "gstnvdsbufferpool.h"
#include <assert.h>
#include <dlfcn.h>
#include <string.h>
static __typeof__(&gst_nvds_buffer_pool_new) make;
static __typeof__(&gst_nvds_buffer_pool_get_type) type;
static const char *perf_names[] = {"gst_nvds_buffer_pool_new", "gst_nvds_buffer_pool_get_type"};
/* Holding a full batch of pools at once exhausts GstPoll sets and aborts both
 * runtimes under fatal criticals. Time pool creation one live pool at a time.
 * The type getter stays batched. */
static int perf_serial;
struct perf_fixture {
    GstBufferPool *pool;
    GType type;
};
static void perf_prepare(int argc, char **argv)
{
    gst_init(NULL, NULL);
    perf_serial = argc > 1 && !strcmp(argv[1], perf_names[0]);
    make = dlsym(RTLD_DEFAULT, perf_names[0]);
    type = dlsym(RTLD_DEFAULT, perf_names[1]);
}
static void perf_setup(struct perf_fixture *f, size_t w)
{
    (void)w;
    assert(make && type);
    memset(f, 0, sizeof(*f));
}
static void perf_invoke(struct perf_fixture *f, size_t w)
{
    if (w)
        f->type = type();
    else
        f->pool = make();
}
static void perf_check(struct perf_fixture *f, size_t w)
{
    if (w) {
        assert(f->type && g_type_is_a(f->type, GST_TYPE_BUFFER_POOL));
    }
    else {
        assert(f->pool && G_TYPE_CHECK_INSTANCE_TYPE(f->pool, type()));
        assert(gst_buffer_pool_has_option(f->pool, GST_BUFFER_POOL_OPTION_NVDS_META));
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t w)
{
    (void)w;
    if (f->pool)
        gst_object_unref(f->pool);
}
static void perf_repeat_invoke(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    assert(which == 1);
    GType (*fn)(void) = type;
    for (unsigned long j = 0; j < repeats; ++j)
        f->type = fn();
}
#define PERF_REPEAT_INVOKE perf_repeat_invoke
#include "bench_driver.h"
