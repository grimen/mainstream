/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public gst-nvmessage.h contract. Does not name the wire structure. */
#include "gst-nvmessage.h"

#include <stdio.h>
#include <stdlib.h>

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s\n", msg);                                                     \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void round_trip(guint id)
{
    GstObject *obj = g_object_new(GST_TYPE_BIN, NULL);
    GstMessage *msg = gst_nvmessage_new_stream_eos(obj, id);
    guint got = 99;
    CHECK(msg != NULL, "new message");
    CHECK(gst_nvmessage_is_stream_eos(msg), "recognises its own message");
    CHECK(gst_nvmessage_parse_stream_eos(msg, &got), "parse");
    CHECK(got == id, "stream id");
    gst_message_unref(msg);
    gst_object_unref(obj);
}

int main(void)
{
    guint scratch = 1;
    GstMessage *eos;
    GstMessage *other;
    GstStructure *foreign;

    gst_init(NULL, NULL);
    round_trip(0);
    round_trip(7);

    CHECK(!gst_nvmessage_is_stream_eos(NULL), "null is not stream eos");
    CHECK(!gst_nvmessage_parse_stream_eos(NULL, &scratch), "parse null message");

    eos = gst_message_new_eos(NULL);
    CHECK(!gst_nvmessage_is_stream_eos(eos), "pipeline eos is not stream eos");
    CHECK(!gst_nvmessage_parse_stream_eos(eos, &scratch), "parse pipeline eos");
    gst_message_unref(eos);

    foreign = gst_structure_new("not-stream-eos", "stream-id", G_TYPE_UINT, 3, NULL);
    other = gst_message_new_element(NULL, foreign);
    CHECK(!gst_nvmessage_is_stream_eos(other), "foreign element message");
    CHECK(!gst_nvmessage_parse_stream_eos(other, &scratch), "parse foreign");
    gst_message_unref(other);

    {
        GstObject *obj = g_object_new(GST_TYPE_BIN, NULL);
        GstMessage *msg = gst_nvmessage_new_stream_eos(obj, 4);
        CHECK(!gst_nvmessage_parse_stream_eos(msg, NULL), "null out pointer");
        GstStructure *s = gst_message_writable_structure(msg);
        const gchar *field = gst_structure_nth_field_name(s, 0);
        CHECK(field != NULL, "constructor supplies stream field");
        if (field) {
            gst_structure_set(s, field, G_TYPE_STRING, "wrong type", NULL);
            scratch = 123;
            CHECK(!gst_nvmessage_parse_stream_eos(msg, &scratch), "reject wrong field type");
            CHECK(scratch == 123, "invalid field preserves output");
        }
        gst_structure_remove_all_fields(s);
        CHECK(!gst_nvmessage_parse_stream_eos(msg, &scratch), "reject missing field");
        CHECK(scratch == 123, "missing field preserves output");
        gst_message_unref(msg);
        gst_object_unref(obj);
    }

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmessage_contract: ok\n");
    return 0;
}
