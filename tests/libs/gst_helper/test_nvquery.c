/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <gst/gst.h>

#include "gst-nvquery-internal.h"
#include "gst-nvquery.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            g_printerr("check failed at line %d: %s\n", __LINE__, #expr);                          \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    GstQuery *batch = gst_nvquery_batch_size_new();
    CHECK(batch != NULL);
    CHECK(gst_nvquery_is_batch_size(batch));
    gst_nvquery_batch_size_set(batch, 6);
    guint batch_size = 0;
    CHECK(gst_nvquery_batch_size_parse(batch, &batch_size));
    CHECK(batch_size == 6);
    CHECK(!gst_nvquery_is_ntp_sync(batch));
    gst_query_unref(batch);

    GstQuery *ntp = gst_nvquery_ntp_sync_new();
    CHECK(ntp != NULL);
    CHECK(gst_nvquery_is_ntp_sync(ntp));
    _NtpData input = {1700000000123456789ULL, 123456789ULL, 33333333ULL};
    _NtpData output = {0, 0, 0};
    gst_nvquery_ntp_sync_set(ntp, &input);
    CHECK(gst_nvquery_ntp_sync_parse(ntp, &output));
    CHECK(output.ntp_time_epoch_ns == input.ntp_time_epoch_ns);
    CHECK(output.frame_timestamp == input.frame_timestamp);
    CHECK(output.avg_frame_time == input.avg_frame_time);
    CHECK(!gst_nvquery_is_batch_size(ntp));
    gst_query_unref(ntp);
    return 0;
}
