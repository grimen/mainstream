/* SPDX-License-Identifier: Apache-2.0 */
/* CPU fixtures from the public message and latency metadata contracts. */
#include "gst-nvmessage.h"
#include "gstnvdsmeta.h"
#include "nvds_latency_meta.h"
#include "nvds_latency_meta_internal.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static const char *perf_names[] = {"gst_nvmessage_new_stream_eos",
                                   "gst_nvmessage_is_stream_eos",
                                   "gst_nvmessage_parse_stream_eos",
                                   "nvds_add_reference_timestamp_meta",
                                   "nvds_copy_latency_meta",
                                   "nvds_get_current_system_timestamp",
                                   "nvds_get_enable_latency_measurement",
                                   "nvds_get_enable_per_component_latency_measurement",
                                   "nvds_get_latency_measurement_silent",
                                   "nvds_measure_buffer_latency",
                                   "nvds_release_latency_meta",
                                   "nvds_set_input_system_timestamp",
                                   "nvds_set_latency_metadata_ptr",
                                   "nvds_set_output_system_timestamp"};
static const int perf_serial = 0;
struct perf_fixture {
    GstElement *owner;
    GstMessage *message;
    GstBuffer *buffer;
    NvDsBatchMeta *batch;
    NvDsUserMeta user;
    NvDsMetaCompLatency payload;
    NvDsMetaCompLatency *out;
    NvDsUserMeta *stamp;
    NvDsFrameLatencyInfo info;
    guint stream, count;
    gboolean ok;
    gdouble time;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    memset(f, 0, sizeof(*f));
    if (which < 3) {
        /* Any GstObject can own an element message. A bin needs no unused
         * pipeline bus/poll descriptors for each prepared CPU fixture. */
        f->owner = gst_bin_new("cpu-message-owner");
        assert(f->owner);
        if (which != 0)
            f->message = gst_nvmessage_new_stream_eos(GST_OBJECT(f->owner), 7);
        return;
    }
    strcpy(f->payload.component_name, "cpu-component");
    f->payload.in_system_timestamp = 11.5;
    f->payload.out_system_timestamp = 12.5;
    f->payload.source_id = 7;
    f->payload.frame_num = 42;
    f->user.base_meta.meta_type = NVDS_LATENCY_MEASUREMENT_META;
    f->user.user_meta_data = &f->payload;
    if (which == 10) {
        /* Release accepts the public heap-owned payload. Use identical input
         * allocation in both roles, independently of their factory policies. */
        f->user.user_meta_data = g_malloc0(sizeof(NvDsMetaCompLatency));
        assert(f->user.user_meta_data);
    }
    if (which == 3 || (which >= 6 && which <= 9) || which == 11 || which == 13) {
        f->buffer = gst_buffer_new();
        f->batch = nvds_create_batch_meta(1);
        assert(f->buffer && f->batch);
        f->batch->max_frames_in_batch = 1;
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(f->batch);
        assert(frame);
        frame->source_id = 7;
        frame->frame_num = 42;
        frame->num_surfaces_per_frame = 1;
        nvds_add_frame_meta_to_batch(f->batch, frame);
        NvDsMeta *meta = gst_buffer_add_nvds_meta(
            f->buffer, f->batch, NULL, nvds_batch_meta_copy_func, nvds_batch_meta_release_func);
        assert(meta);
        meta->meta_type = NVDS_BATCH_GST_META;
        if (which == 9) {
            nvds_add_reference_timestamp_meta(f->buffer, "nvv4l2decoder", 42);
            f->stamp = nvds_set_input_system_timestamp(f->buffer, "nvv4l2decoder");
            assert(f->stamp);
            NvDsMetaCompLatency *p = f->stamp->user_meta_data;
            p->source_id = 7;
            p->frame_num = 42;
            assert(nvds_set_output_system_timestamp(f->buffer, "nvv4l2decoder"));
            NvDsUserMeta *mux = nvds_set_input_system_timestamp(f->buffer, "nvstreammux-cpu");
            assert(mux);
            NvDsMetaCompLatency *mp = mux->user_meta_data;
            mp->source_id = 7;
            mp->frame_num = 42;
            mp->pad_index = 0;
            assert(nvds_set_output_system_timestamp(f->buffer, "nvstreammux-cpu"));
        }
        if (which == 13 || (which >= 6 && which <= 8)) {
            f->stamp = nvds_set_input_system_timestamp(f->buffer, "cpu-component");
            assert(f->stamp);
        }
    }
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            f->message = gst_nvmessage_new_stream_eos(GST_OBJECT(f->owner), 7);
            break;
        case 1:
            f->ok = gst_nvmessage_is_stream_eos(f->message);
            break;
        case 2:
            f->ok = gst_nvmessage_parse_stream_eos(f->message, &f->stream);
            break;
        case 3:
            nvds_add_reference_timestamp_meta(f->buffer, "nvv4l2decoder", 42);
            break;
        case 4:
            f->out = nvds_copy_latency_meta(&f->user, NULL);
            break;
        case 5:
            f->time = nvds_get_current_system_timestamp();
            break;
        case 6:
            f->ok = nvds_get_enable_latency_measurement();
            break;
        case 7:
            f->ok = nvds_get_enable_per_component_latency_measurement();
            break;
        case 8:
            f->ok = nvds_get_latency_measurement_silent();
            break;
        case 9:
            f->count = nvds_measure_buffer_latency(f->buffer, &f->info);
            break;
        case 10:
            nvds_release_latency_meta(&f->user, NULL);
            break;
        case 11:
            f->stamp = nvds_set_input_system_timestamp(f->buffer, "cpu-component");
            break;
        case 12:
            f->out = nvds_set_latency_metadata_ptr();
            break;
        case 13:
            f->ok = nvds_set_output_system_timestamp(f->buffer, "cpu-component");
            break;
    }
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            assert(f->message && gst_nvmessage_parse_stream_eos(f->message, &f->stream));
            assert(f->stream == 7);
            break;
        case 1:
        case 6:
        case 7:
        case 8:
        case 13:
            assert(f->ok);
            break;
        case 2:
            assert(f->ok && f->stream == 7);
            break;
        case 3:
            assert(gst_buffer_get_n_meta(f->buffer, GST_REFERENCE_TIMESTAMP_META_API_TYPE) > 0);
            break;
        case 4:
            assert(f->out && f->out != &f->payload);
            assert(!memcmp(f->out, &f->payload, sizeof(f->payload)));
            break;
        case 5:
            assert(f->time > 0);
            break;
        case 9:
            fprintf(stderr, "latency count=%u source=%u frame=%u in=%f delta=%f\n", f->count,
                    f->info.source_id, f->info.frame_num, f->info.comp_in_timestamp,
                    f->info.latency);
            assert(f->count == 1 && f->info.source_id == 7 && f->info.frame_num == 42);
            assert(f->info.comp_in_timestamp > 0 && f->info.latency >= 0);
            break;
        case 10:
            break; /* Contract is ownership release, not clearing caller pointer. */
        case 11:
            assert(f->stamp && f->stamp->user_meta_data);
            assert(!strcmp(((NvDsMetaCompLatency *)f->stamp->user_meta_data)->component_name,
                           "cpu-component"));
            break;
        case 12:
            assert(f->out);
            break;
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
    if (f->out) {
        NvDsUserMeta user = {0};
        user.user_meta_data = f->out;
        nvds_release_latency_meta(&user, NULL);
    }
    if (f->buffer)
        gst_buffer_unref(f->buffer);
    if (f->message)
        gst_message_unref(f->message);
    if (f->owner)
        gst_object_unref(f->owner);
}
/* Use one call site for the three equal-signature switches. Keep the final
 * return in a register so fixture writes do not become part of each API call. */
static void perf_repeat(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    if (which == 1) {
        gboolean last = FALSE;
        GstMessage *message = f->message;
        for (unsigned long r = 0; r < repeats; ++r)
            last = gst_nvmessage_is_stream_eos(message);
        f->ok = last;
        return;
    }
    if (which == 2) {
        gboolean last = FALSE;
        guint stream = 0;
        for (unsigned long r = 0; r < repeats; ++r)
            last = gst_nvmessage_parse_stream_eos(f->message, &stream);
        f->ok = last;
        f->stream = stream;
        return;
    }
    gboolean (*getter)(void) = NULL;
    switch (which) {
        case 6:
            getter = nvds_get_enable_latency_measurement;
            break;
        case 7:
            getter = nvds_get_enable_per_component_latency_measurement;
            break;
        case 8:
            getter = nvds_get_latency_measurement_silent;
            break;
        default:
            assert(!"not a declared read-only call");
            return;
    }
    gboolean last = FALSE;
    for (unsigned long r = 0; r < repeats; ++r)
        last = getter();
    f->ok = last;
}
#define PERF_REPEAT_INVOKE perf_repeat
#include "bench_driver.h"
