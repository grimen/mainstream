/* SPDX-License-Identifier: Apache-2.0 */
/* Public query outputs: wrapper identity, optional pointer tokens and typed values. */
#include <assert.h>
#include <gst/gst.h>
#include "gst-nvquery.h"
#include "gst-nvquery-internal.h"
int main(void)
{
    gst_init(NULL, NULL);
    GstQuery *q = gst_nvquery_stream_caps_new(7);
    GstStructure *s = NULL;
    /* No caps yet (a mux answering for a stream without caps sets none):
     * parse fails and leaves the output alone, like the other parses. */
    assert(!gst_nvquery_stream_caps_parse(q, &s) && !s);
    gst_nvquery_stream_caps_set(q, NULL);
    assert(!gst_nvquery_stream_caps_parse(q, &s) && !s);
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=RGBA,width=320,height=240");
    gst_nvquery_stream_caps_set(q, caps);
    assert(gst_nvquery_stream_caps_parse(q, &s));
    assert(s == gst_query_get_structure(q));
    const GValue *got = gst_structure_get_value(s, "caps");
    assert(got && G_VALUE_HOLDS(got, GST_TYPE_CAPS) &&
           gst_caps_is_equal(gst_value_get_caps(got), caps));
    gst_caps_unref(caps);
    gst_query_unref(q);
    q = gst_nvquery_nppstream_new();
    gst_nvquery_nppstream_set(q, NULL);
    gpointer token = q;
    assert(gst_nvquery_nppstream_parse(q, &token) && !token);
    gst_query_unref(q);
    q = gst_nvquery_resolution_new();
    guint width = 0, height = 0;
    assert(!gst_nvquery_resolution_parse(q, &width, &height));
    gst_nvquery_resolution_set(q, 320, 240);
    assert(gst_nvquery_resolution_parse(q, &width, &height));
    assert(width == 320 && height == 240);
    gst_query_unref(q);
    return 0;
}
