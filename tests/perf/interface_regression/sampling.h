/* SPDX-License-Identifier: Apache-2.0 */
#ifndef INTERFACE_SAMPLING_H
#define INTERFACE_SAMPLING_H
#include <string.h>
/* Read-only calls reuse inputs and overwrite only caller-owned scalar outputs. */
static unsigned long perf_sampling_repeats(const char *symbol)
{
    const char *names[] = {"gst_nvmessage_parse_stream_eos",
                           "gst_nvmessage_parse_stream_add",
                           "gst_nvmessage_parse_stream_remove",
                           "gst_nvmessage_parse_fps_stream_add",
                           "gst_nvmessage_parse_fps_stream_remove",
                           "gst_nvmessage_parse_reconnect_attempt_exceeded",
                           "nvds_meta_api_get_type",
                           "nvds_meta_get_info",
                           "gst_video_sei_meta_api_get_type",
                           "gst_video_sei_meta_get_info",
                           "gst_nvds_buffer_pool_get_type",
                           "gst_nvmessage_is_force_pipeline_eos",
                           "gst_nvmessage_is_reconnect_attempt_exceeded",
                           "gst_nvmessage_is_stream_add",
                           "gst_nvmessage_is_stream_eos",
                           "gst_nvmessage_is_stream_remove",
                           "gst_nvquery_is_batch_size",
                           "gst_nvquery_is_image_embedding",
                           "gst_nvquery_is_nppstream",
                           "gst_nvquery_is_ntp_sync",
                           "gst_nvquery_is_numStreams_size",
                           "gst_nvquery_is_num_surfaces_per_buffer",
                           "gst_nvquery_is_preprocess_poolsize",
                           "gst_nvquery_is_resolution",
                           "gst_nvquery_is_sourceid",
                           "gst_nvquery_is_stream_caps",
                           "gst_nvquery_is_text_embedding",
                           "gst_nvquery_is_update_caps",
                           "gst_nvquery_is_uri_from_streamid",
                           "nvds_version",
                           "nvds_get_nth_frame_meta",
                           "nvds_get_nth_audio_frame_meta",
                           "gst_nvmessage_parse_force_pipeline_eos",
                           "nvds_get_enable_latency_measurement",
                           "nvds_get_enable_per_component_latency_measurement",
                           "nvds_get_latency_measurement_silent"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (!strcmp(symbol, names[i]))
            return 256;
    return 1;
}
#endif
