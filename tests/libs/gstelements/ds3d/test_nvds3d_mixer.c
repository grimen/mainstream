/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvds3dmixer request pads, events, queries and state, plus nvds3dfilter
 * multi-document YAML. Contract: GStreamer request-pad and aggregator
 * conventions (sink_%u template, one stream-start/caps/segment downstream,
 * READY drops queued data), the DS3D YAML component format used by the
 * sample configs (several `---` documents, one per component, selected by
 * `type:`), and config_body transform/scale/mem_type/force_sync keys.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvds3dfilter.h"

#ifndef DS3D_FIXTURE_DIR
#define DS3D_FIXTURE_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    GQueue bufs;
    guint stream_start;
    guint caps;
    guint segment;
    guint custom;
} Recv;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    Recv *r = gst_pad_get_element_private(pad);
    (void)parent;
    g_queue_push_tail(&r->bufs, buf);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    Recv *r = gst_pad_get_element_private(pad);
    (void)parent;
    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_STREAM_START:
            r->stream_start++;
            break;
        case GST_EVENT_CAPS:
            r->caps++;
            break;
        case GST_EVENT_SEGMENT:
            r->segment++;
            break;
        case GST_EVENT_CUSTOM_DOWNSTREAM:
            r->custom++;
            break;
        default:
            break;
    }
    gst_event_unref(event);
    return TRUE;
}

static GstPad *make_recv(Recv *r)
{
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    memset(r, 0, sizeof *r);
    g_queue_init(&r->bufs);
    gst_pad_set_element_private(pad, r);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static void drain(Recv *r)
{
    GstBuffer *b;
    while ((b = g_queue_pop_head(&r->bufs)) != NULL)
        gst_buffer_unref(b);
}

static GstPad *make_push(void)
{
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static void preamble(GstPad *push, const char *sid)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(push, gst_event_new_stream_start(sid));
    gst_pad_push_event(push, gst_event_new_caps(gst_caps_new_empty_simple("ds3d/datamap")));
    gst_pad_push_event(push, gst_event_new_segment(&seg));
}

static GstBuffer *xyz(const float *v, guint npoints)
{
    gsize bytes = (gsize)npoints * 3u * sizeof(float);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, bytes, NULL);
    if (bytes)
        gst_buffer_fill(buf, 0, v, bytes);
    GST_BUFFER_PTS(buf) = 0;
    return buf;
}

static int same_xyz(GstBuffer *buf, const float *expect, guint npoints)
{
    GstMapInfo map;
    int ok = 1;
    guint i;
    if (!buf || !gst_buffer_map(buf, &map, GST_MAP_READ))
        return 0;
    if (map.size != (gsize)npoints * 3u * sizeof(float))
        ok = 0;
    for (i = 0; ok && i < npoints * 3u; i++) {
        float d = ((const float *)map.data)[i] - expect[i];
        if (d > 1e-5f || d < -1e-5f)
            ok = 0;
    }
    gst_buffer_unmap(buf, &map);
    return ok;
}

static GstPad *request(GstElement *e, const char *name, GstCaps *caps)
{
    GstPadTemplate *templ = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(e), "sink_%u");
    return gst_element_request_pad(e, templ, name, caps);
}

static int pad_named(GstPad *pad, const char *name)
{
    gchar *n;
    int ok;
    if (!pad)
        return 0;
    n = gst_pad_get_name(pad);
    ok = strcmp(n, name) == 0;
    g_free(n);
    return ok;
}

static void test_request_pad_names(void)
{
    GstElement *e = gst_element_factory_make("nvds3dmixer", NULL);
    GstCaps *ds3d = gst_caps_new_empty_simple("ds3d/datamap");
    GstCaps *video = gst_caps_new_empty_simple("video/x-raw");
    GstPad *a, *b, *c, *d, *dup, *bad;
    if (!e) {
        CHECK(0, "nvds3dmixer");
        return;
    }
    a = request(e, NULL, NULL);
    CHECK(pad_named(a, "sink_0"), "first unnamed request is sink_0");
    b = request(e, "sink_%u", NULL);
    CHECK(pad_named(b, "sink_1"), "template-name request takes the next index");
    c = request(e, "sink_5", ds3d);
    CHECK(pad_named(c, "sink_5"), "explicit sink_5 with ds3d caps");
    dup = request(e, "sink_5", NULL);
    CHECK(dup == NULL, "an index already in use is refused");
    bad = request(e, "bogus", NULL);
    CHECK(bad == NULL, "a name outside sink_%u is refused");
    bad = request(e, "sink_x", NULL);
    CHECK(bad == NULL, "a non-numeric index is refused");
    bad = request(e, NULL, video);
    CHECK(bad == NULL, "caps the template cannot accept are refused");
    d = request(e, NULL, NULL);
    CHECK(d && !pad_named(d, "sink_0") && !pad_named(d, "sink_1") && !pad_named(d, "sink_5"),
          "unnamed request never reuses a live index");
    CHECK(e->numsinkpads == 4, "four sink pads");

    if (a) {
        gst_element_release_request_pad(e, a);
        CHECK(e->numsinkpads == 3, "release removes the pad");
        gst_object_unref(a);
        a = request(e, "sink_0", NULL);
        CHECK(pad_named(a, "sink_0"), "a released index can be requested again");
    }
    if (a)
        gst_object_unref(a);
    if (b)
        gst_object_unref(b);
    if (c)
        gst_object_unref(c);
    if (d)
        gst_object_unref(d);
    gst_caps_unref(ds3d);
    gst_caps_unref(video);
    /* Unref with request pads still attached. */
    gst_object_unref(e);
}

static void test_queries(void)
{
    GstElement *e = gst_element_factory_make("nvds3dmixer", NULL);
    GstPad *s, *src;
    GstCaps *video = gst_caps_new_empty_simple("video/x-raw");
    GstCaps *ds3d = gst_caps_new_empty_simple("ds3d/datamap");
    GstCaps *got;
    if (!e) {
        CHECK(0, "nvds3dmixer");
        return;
    }
    s = request(e, NULL, NULL);
    src = gst_element_get_static_pad(e, "src");
    CHECK(s && src, "pads");
    if (s && src) {
        got = gst_pad_query_caps(s, video);
        CHECK(gst_caps_is_empty(got), "sink caps filtered by video/x-raw is empty");
        gst_caps_unref(got);
        got = gst_pad_query_caps(s, ds3d);
        CHECK(!gst_caps_is_empty(got), "sink caps filtered by ds3d/datamap");
        gst_caps_unref(got);
        got = gst_pad_query_caps(src, NULL);
        CHECK(gst_caps_can_intersect(got, ds3d), "src caps ds3d/datamap");
        gst_caps_unref(got);
        CHECK(gst_pad_query_accept_caps(s, ds3d), "sink accepts ds3d/datamap");
        CHECK(!gst_pad_query_accept_caps(s, video), "sink refuses video/x-raw");
        {
            GstQuery *q = gst_query_new_latency();
            /* Other queries take the default handling; must not crash. */
            gst_pad_query(s, q);
            gst_query_unref(q);
        }
    }
    if (s)
        gst_object_unref(s);
    if (src)
        gst_object_unref(src);
    gst_caps_unref(video);
    gst_caps_unref(ds3d);
    gst_object_unref(e);
}

typedef struct {
    GstElement *e;
    GstPad *sink[2];
    GstPad *push[2];
    GstPad *src;
    GstPad *recv;
    Recv r;
} Mix2;

static int mix2_open(Mix2 *m, const char *prop, const char *value)
{
    int i;
    memset(m, 0, sizeof *m);
    m->e = gst_element_factory_make("nvds3dmixer", NULL);
    if (!m->e)
        return 0;
    if (prop)
        g_object_set(m->e, prop, value, NULL);
    m->src = gst_element_get_static_pad(m->e, "src");
    m->recv = make_recv(&m->r);
    gst_pad_link(m->src, m->recv);
    for (i = 0; i < 2; i++) {
        m->sink[i] = request(m->e, i == 0 ? "sink_0" : "sink_1", NULL);
        m->push[i] = make_push();
        if (!m->sink[i] || gst_pad_link(m->push[i], m->sink[i]) != GST_PAD_LINK_OK)
            return 0;
    }
    return gst_element_set_state(m->e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
}

static void mix2_close(Mix2 *m)
{
    int i;
    if (m->e)
        gst_element_set_state(m->e, GST_STATE_NULL);
    for (i = 0; i < 2; i++) {
        if (m->push[i]) {
            gst_pad_set_active(m->push[i], FALSE);
            gst_object_unref(m->push[i]);
        }
        if (m->sink[i])
            gst_object_unref(m->sink[i]);
    }
    if (m->recv) {
        gst_pad_set_active(m->recv, FALSE);
        gst_object_unref(m->recv);
    }
    drain(&m->r);
    if (m->src)
        gst_object_unref(m->src);
    if (m->e)
        gst_object_unref(m->e);
}

static const float k_a[2 * 3] = {1.f, 2.f, 3.f, 4.f, 5.f, 6.f};
static const float k_b[1 * 3] = {7.f, 8.f, 9.f};

static void test_events_once_downstream(void)
{
    Mix2 m;
    GstStructure *st;
    if (!mix2_open(&m, NULL, NULL)) {
        CHECK(0, "mixer open");
        mix2_close(&m);
        return;
    }
    preamble(m.push[0], "mix-ev");
    preamble(m.push[1], "mix-ev");
    CHECK(m.r.stream_start == 1, "one stream-start downstream for two sinks");
    CHECK(m.r.caps == 1, "one caps downstream for two sinks");
    CHECK(m.r.segment == 1, "one segment downstream for two sinks");
    st = gst_structure_new_empty("ds3d-test");
    CHECK(gst_pad_push_event(m.push[0], gst_event_new_custom(GST_EVENT_CUSTOM_DOWNSTREAM, st)),
          "custom event");
    CHECK(m.r.custom == 1, "custom downstream event is forwarded");
    mix2_close(&m);
}

static void test_async_scale_each_sink(void)
{
    static const char *yml = "name: mixer\n"
                             "type: ds3d::datamixer\n"
                             "config_body:\n"
                             "  force_sync: false\n"
                             "  transform: scale\n"
                             "  scale: 2.0\n"
                             "  mem_type: gpu\n"
                             "  gpu_id: 0\n"
                             "  timeout: 40\n";
    static const float a2[2 * 3] = {2.f, 4.f, 6.f, 8.f, 10.f, 12.f};
    static const float b2[1 * 3] = {14.f, 16.f, 18.f};
    Mix2 m;
    GstBuffer *o;
    gchar *content = NULL;
    if (!mix2_open(&m, "config-content", yml)) {
        CHECK(0, "mixer open");
        mix2_close(&m);
        return;
    }
    g_object_get(m.e, "config-content", &content, NULL);
    CHECK(content && strcmp(content, yml) == 0, "config-content reads back");
    g_free(content);
    preamble(m.push[0], "mix-async");
    preamble(m.push[1], "mix-async");
    CHECK(gst_pad_push(m.push[1], xyz(k_b, 1)) == GST_FLOW_OK, "push sink_1");
    o = g_queue_pop_head(&m.r.bufs);
    CHECK(same_xyz(o, b2, 1), "without force_sync sink_1 is pushed and scaled on arrival");
    if (o)
        gst_buffer_unref(o);
    CHECK(gst_pad_push(m.push[0], xyz(k_a, 2)) == GST_FLOW_OK, "push sink_0");
    o = g_queue_pop_head(&m.r.bufs);
    CHECK(same_xyz(o, a2, 2), "sink_0 scaled on arrival (gpu or CPU fallback)");
    if (o)
        gst_buffer_unref(o);
    mix2_close(&m);
}

static void test_ready_drops_queued(void)
{
    static const char *yml = "name: mixer\n"
                             "type: ds3d::datamixer\n"
                             "config_body:\n"
                             "  force_sync: true\n";
    static const float k_c[1 * 3] = {0.5f, 0.25f, 0.125f};
    static const float expect[3 * 3] = {1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 0.5f, 0.25f, 0.125f};
    Mix2 m;
    GstBuffer *o;
    if (!mix2_open(&m, "config-content", yml)) {
        CHECK(0, "mixer open");
        mix2_close(&m);
        return;
    }
    preamble(m.push[0], "mix-ready");
    preamble(m.push[1], "mix-ready");
    CHECK(gst_pad_push(m.push[1], xyz(k_b, 1)) == GST_FLOW_OK, "queue sink_1");
    CHECK(g_queue_is_empty(&m.r.bufs), "waiting for sink_0");
    CHECK(gst_element_set_state(m.e, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS, "READY");
    CHECK(gst_element_set_state(m.e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    gst_pad_set_active(m.push[0], TRUE);
    gst_pad_set_active(m.push[1], TRUE);
    m.r.stream_start = 0;
    preamble(m.push[0], "mix-ready2");
    preamble(m.push[1], "mix-ready2");
    CHECK(m.r.stream_start == 1, "stream-start forwarded again after READY");
    CHECK(gst_pad_push(m.push[0], xyz(k_a, 2)) == GST_FLOW_OK, "push sink_0");
    CHECK(g_queue_is_empty(&m.r.bufs), "data queued before READY was dropped");
    CHECK(gst_pad_push(m.push[1], xyz(k_c, 1)) == GST_FLOW_OK, "push sink_1 again");
    o = g_queue_pop_head(&m.r.bufs);
    CHECK(same_xyz(o, expect, 3), "mix uses only data pushed after READY");
    if (o)
        gst_buffer_unref(o);
    mix2_close(&m);
}

static void test_force_sync_empty_clouds(void)
{
    char path[512];
    Mix2 m;
    GstBuffer *o;
    gchar *file = NULL;
    static const char *yml = "name: mixer\n"
                             "type: ds3d::datamixer\n"
                             "config_body:\n"
                             "  force_sync: true\n";
    snprintf(path, sizeof path, "%s/config_scale.yml", DS3D_FIXTURE_DIR);
    if (!mix2_open(&m, "config-file", path)) {
        CHECK(0, "mixer open");
        mix2_close(&m);
        return;
    }
    g_object_get(m.e, "config-file", &file, NULL);
    CHECK(file && strcmp(file, path) == 0, "config-file reads back");
    g_free(file);
    preamble(m.push[0], "mix-file");
    preamble(m.push[1], "mix-file");
    /* config_scale.yml: scale 2 without force_sync -> push on arrival. */
    CHECK(gst_pad_push(m.push[0], xyz(k_b, 1)) == GST_FLOW_OK, "push");
    o = g_queue_pop_head(&m.r.bufs);
    {
        static const float b2[3] = {14.f, 16.f, 18.f};
        CHECK(same_xyz(o, b2, 1), "config-file scale applies");
    }
    if (o)
        gst_buffer_unref(o);
    g_object_set(m.e, "config-content", yml, NULL);
    CHECK(gst_pad_push(m.push[0], xyz(NULL, 0)) == GST_FLOW_OK, "empty sink_0");
    CHECK(gst_pad_push(m.push[1], xyz(NULL, 0)) == GST_FLOW_OK, "empty sink_1");
    o = g_queue_pop_head(&m.r.bufs);
    CHECK(o && gst_buffer_get_size(o) == 0, "two empty clouds mix into one empty cloud");
    if (o)
        gst_buffer_unref(o);
    mix2_close(&m);
}

/* force_sync concatenates in sink-index order, not request order, and a
 * released sink no longer takes part in the mix. */
static void test_force_sync_order_and_release(void)
{
    static const char *yml = "name: mixer\n"
                             "type: ds3d::datamixer\n"
                             "config_body:\n"
                             "  force_sync: true\n";
    static const float k_c[1 * 3] = {0.5f, 0.25f, 0.125f};
    static const float ab[3 * 3] = {1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f, 9.f};
    GstElement *e = gst_element_factory_make("nvds3dmixer", NULL);
    GstPad *s1, *s0, *p0, *p1, *src, *recv;
    Recv r;
    GstBuffer *o;
    if (!e) {
        CHECK(0, "nvds3dmixer");
        return;
    }
    g_object_set(e, "config-content", yml, NULL);
    s1 = request(e, "sink_1", NULL);
    s0 = request(e, "sink_0", NULL);
    src = gst_element_get_static_pad(e, "src");
    recv = make_recv(&r);
    p0 = make_push();
    p1 = make_push();
    CHECK(s0 && s1, "request sink_1 then sink_0");
    if (!s0 || !s1)
        goto out;
    gst_pad_link(src, recv);
    gst_pad_link(p0, s0);
    gst_pad_link(p1, s1);
    gst_element_set_state(e, GST_STATE_PLAYING);
    preamble(p1, "mix-order");
    preamble(p0, "mix-order");
    CHECK(gst_pad_push(p1, xyz(k_b, 1)) == GST_FLOW_OK, "push sink_1");
    CHECK(gst_pad_push(p0, xyz(k_a, 2)) == GST_FLOW_OK, "push sink_0");
    o = g_queue_pop_head(&r.bufs);
    CHECK(same_xyz(o, ab, 3), "sink_0 data first although sink_1 was requested first");
    if (o)
        gst_buffer_unref(o);

    /* sink_1 holds a queued cloud when it is released. */
    CHECK(gst_pad_push(p1, xyz(k_c, 1)) == GST_FLOW_OK, "queue sink_1");
    CHECK(g_queue_is_empty(&r.bufs), "waiting for sink_0");
    gst_pad_unlink(p1, s1);
    gst_element_release_request_pad(e, s1);
    CHECK(gst_pad_push(p0, xyz(k_a, 2)) == GST_FLOW_OK, "push sink_0 alone");
    o = g_queue_pop_head(&r.bufs);
    CHECK(same_xyz(o, k_a, 2), "after release the mix holds only the remaining sink");
    if (o)
        gst_buffer_unref(o);
    gst_element_set_state(e, GST_STATE_NULL);
out:
    gst_pad_set_active(p0, FALSE);
    gst_pad_set_active(p1, FALSE);
    gst_pad_set_active(recv, FALSE);
    drain(&r);
    gst_object_unref(p0);
    gst_object_unref(p1);
    gst_object_unref(recv);
    if (src)
        gst_object_unref(src);
    if (s0)
        gst_object_unref(s0);
    if (s1)
        gst_object_unref(s1);
    gst_object_unref(e);
}

/* nvds3dfilter with a multi-document DS3D YAML, as the sample apps ship. */
static GstBuffer *filter_once(const char *yml, const float *in, guint npoints)
{
    GstElement *e = gst_element_factory_make("nvds3dfilter", NULL);
    GstPad *sink, *src, *push, *recv;
    Recv r;
    GstBuffer *out;
    if (!e)
        return NULL;
    g_object_set(e, "config-content", yml, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    push = make_push();
    recv = make_recv(&r);
    gst_pad_link(push, sink);
    gst_pad_link(src, recv);
    gst_element_set_state(e, GST_STATE_PLAYING);
    preamble(push, "filter-yaml");
    gst_pad_push(push, xyz(in, npoints));
    out = g_queue_pop_head(&r.bufs);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    drain(&r);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(e);
    return out;
}

static void test_filter_multi_document_yaml(void)
{
    static const char *yml = "---\n"
                             "name: lidarsource\n"
                             "type: ds3d::dataloader\n"
                             "config_body:\n"
                             "  transform: identity\n"
                             "---\n"
                             "name: pc_scale\n"
                             "type: ds3d::datafilter\n"
                             "in_caps: ds3d/datamap\n"
                             "out_caps: ds3d/datamap\n"
                             "config_body:\n"
                             "  transform: scale\n"
                             "  scale: 3.0\n"
                             "---\n"
                             "name: render\n"
                             "type: ds3d::datarender\n"
                             "config_body:\n"
                             "  transform: identity\n";
    static const char *bridge = "name: bridge\n"
                                "type: ds3d::databridge\n"
                                "config_body:\n"
                                "  transform: scale\n"
                                "  scale: 0.5\n";
    static const float a3[2 * 3] = {3.f, 6.f, 9.f, 12.f, 15.f, 18.f};
    static const float ah[2 * 3] = {0.5f, 1.f, 1.5f, 2.f, 2.5f, 3.f};
    GstBuffer *o = filter_once(yml, k_a, 2);
    CHECK(same_xyz(o, a3, 2), "the ds3d::datafilter document configures the filter");
    if (o)
        gst_buffer_unref(o);
    o = filter_once(bridge, k_a, 2);
    CHECK(same_xyz(o, ah, 2), "a ds3d::databridge document configures the element");
    if (o)
        gst_buffer_unref(o);
    o = filter_once(bridge, NULL, 0);
    CHECK(o && gst_buffer_get_size(o) == 0, "an empty cloud passes a scale filter empty");
    if (o)
        gst_buffer_unref(o);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds3d_register(NULL), "register nvds3d");
    test_request_pad_names();
    test_queries();
    test_events_once_downstream();
    test_async_scale_each_sink();
    test_ready_drops_queued();
    test_force_sync_empty_clouds();
    test_force_sync_order_and_release();
    test_filter_multi_document_yaml();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvds3d mixer: all checks passed\n");
    return 0;
}
