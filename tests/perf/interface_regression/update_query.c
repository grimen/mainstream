/* SPDX-License-Identifier: Apache-2.0 */
/* Apache videotemplate uses update-caps with stream-id and no frame-rate. */
#include "gst-nvquery.h"
#include <assert.h>
#include <dlfcn.h>
#include <string.h>
static __typeof__(&gst_nvquery_is_update_caps) is;
static __typeof__(&gst_nvquery_parse_update_caps) parse;
static __typeof__(&gst_nvquery_update_caps_peer_query) peer;
static const char *perf_names[] = {"gst_nvquery_is_update_caps", "gst_nvquery_parse_update_caps",
                                   "gst_nvquery_update_caps_peer_query"};
static const int perf_serial = 0;
struct perf_fixture {
    GstQuery *q;
    GstPad *src, *sink;
    guint id, seen;
    gboolean ok;
};
static gboolean receive(GstPad *p, GstObject *parent, GstQuery *q)
{
    (void)parent;
    struct perf_fixture *f = gst_pad_get_element_private(p);
    const GstStructure *s = gst_query_get_structure(q);
    guint id = 0;
    assert(gst_structure_get_uint(s, "stream-id", &id) && id == 7);
    ++f->seen;
    return TRUE;
}
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
    is = dlsym(RTLD_DEFAULT, perf_names[0]);
    parse = dlsym(RTLD_DEFAULT, perf_names[1]);
    peer = dlsym(RTLD_DEFAULT, perf_names[2]);
}
static void perf_setup(struct perf_fixture *f, size_t w)
{
    assert(dlsym(RTLD_DEFAULT, perf_names[w]));
    memset(f, 0, sizeof(*f));
    f->q = gst_query_new_custom(
        GST_QUERY_CUSTOM, gst_structure_new("update-caps", "stream-id", G_TYPE_UINT, 7, NULL));
    if (w == 2) {
        f->src = gst_pad_new("src", GST_PAD_SRC);
        f->sink = gst_pad_new("sink", GST_PAD_SINK);
        gst_pad_set_element_private(f->sink, f);
        assert(gst_pad_link(f->src, f->sink) == GST_PAD_LINK_OK);
        gst_pad_set_query_function(f->sink, receive);
    }
}
static void perf_invoke(struct perf_fixture *f, size_t w)
{
    if (w == 0)
        f->ok = is(f->q);
    else if (w == 1)
        parse(f->q, &f->id, NULL);
    else {
        GstStructure *s = gst_structure_copy(gst_query_get_structure(f->q));
        f->ok = peer(f->src, s);
    }
}
static void perf_check(struct perf_fixture *f, size_t w)
{
    if (w == 0)
        assert(f->ok);
    else if (w == 1)
        assert(f->id == 7);
    else
        assert(f->ok && f->seen == 1);
}
static void perf_cleanup(struct perf_fixture *f, size_t w)
{
    (void)w;
    if (f->src) {
        gst_pad_unlink(f->src, f->sink);
        gst_object_unref(f->src);
        gst_object_unref(f->sink);
    }
    gst_query_unref(f->q);
}
/* Keep dispatch outside short read-only observation loops. */
static void perf_repeat(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    switch (which) {
        case 0:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = is(f->q);
            break;
        default:
            assert(!"not a declared read-only call");
    }
}
#define PERF_REPEAT_INVOKE perf_repeat
#include "bench_driver.h"
