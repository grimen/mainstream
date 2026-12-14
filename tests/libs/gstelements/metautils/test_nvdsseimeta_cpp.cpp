/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract test for the C++ ABI of gst_buffer_add_video_sei_meta /
 * gst_buffer_get_video_sei_meta in frozen includes/gstnvdsseimeta.h.
 */
#include "gstnvdsseimeta.h"

#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    CHECK(gst_buffer_add_video_sei_meta(NULL) == NULL, "add_video_sei_meta(NULL) returns NULL");
    CHECK(gst_buffer_get_video_sei_meta(NULL) == NULL, "get_video_sei_meta(NULL) returns NULL");

    GstBuffer *buf = gst_buffer_new_allocate(NULL, 64, NULL);
    CHECK(buf != NULL, "allocate GstBuffer");
    CHECK(gst_buffer_get_video_sei_meta(buf) == NULL, "no SEI meta initially");

    GstVideoSEIMeta *m1 = gst_buffer_add_video_sei_meta(buf);
    CHECK(m1 != NULL, "add_video_sei_meta attaches metadata");
    if (m1) {
        static const guint8 payload[4] = {0xde, 0xad, 0xbe, 0xef};
        m1->sei_metadata_type = 5;
        m1->sei_metadata_size = sizeof(payload);
        m1->sei_metadata_ptr = g_memdup2(payload, sizeof(payload));
    }

    GstVideoSEIMeta *m2 = gst_buffer_get_video_sei_meta(buf);
    CHECK(m2 == m1 && m2->sei_metadata_type == 5 && m2->sei_metadata_size == 4,
          "get_video_sei_meta retrieves attached SEI meta");

    /* Second attach exercises the cached GstMetaInfo fast path. */
    GstBuffer *buf2 = gst_buffer_copy_deep(buf);
    CHECK(buf2 != NULL, "deep copy preserves SEI meta");
    if (buf2) {
        GstVideoSEIMeta *mc = gst_buffer_get_video_sei_meta(buf2);
        CHECK(mc != NULL && mc->sei_metadata_size == 4 &&
                  memcmp(mc->sei_metadata_ptr, m1->sei_metadata_ptr, 4) == 0,
              "copied SEI payload matches");
        gst_buffer_unref(buf2);
    }

    GstBuffer *buf3 = gst_buffer_new_allocate(NULL, 16, NULL);
    GstVideoSEIMeta *m3 = gst_buffer_add_video_sei_meta(buf3);
    CHECK(m3 != NULL, "second add_video_sei_meta uses cached info");
    gst_buffer_unref(buf3);
    gst_buffer_unref(buf);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsseimeta_cpp: ok\n");
    return 0;
}
