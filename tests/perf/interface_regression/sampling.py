# SPDX-License-Identifier: Apache-2.0
"""Declared observation controls for short read-only APIs and expensive fixtures."""

READ_ONLY_REPEATS = {
    "gst_helper::gst_nvmessage_parse_stream_eos": 256,
    "gst_helper::gst_nvmessage_parse_stream_add": 256,
    "gst_helper::gst_nvmessage_parse_stream_remove": 256,
    "gst_helper::gst_nvmessage_parse_fps_stream_add": 256,
    "gst_helper::gst_nvmessage_parse_fps_stream_remove": 256,
    "gst_helper::gst_nvmessage_parse_reconnect_attempt_exceeded": 256,
    "gst_helper::gst_nvmessage_is_force_pipeline_eos": 256,
    "gst_helper::gst_nvmessage_is_reconnect_attempt_exceeded": 256,
    "gst_helper::gst_nvmessage_is_stream_add": 256,
    "gst_helper::gst_nvmessage_is_stream_eos": 256,
    "gst_helper::gst_nvmessage_is_stream_remove": 256,
    "gst_helper::gst_nvquery_is_batch_size": 256,
    "gst_helper::gst_nvquery_is_image_embedding": 256,
    "gst_helper::gst_nvquery_is_nppstream": 256,
    "gst_helper::gst_nvquery_is_ntp_sync": 256,
    "gst_helper::gst_nvquery_is_numStreams_size": 256,
    "gst_helper::gst_nvquery_is_num_surfaces_per_buffer": 256,
    "gst_helper::gst_nvquery_is_preprocess_poolsize": 256,
    "gst_helper::gst_nvquery_is_resolution": 256,
    "gst_helper::gst_nvquery_is_sourceid": 256,
    "gst_helper::gst_nvquery_is_stream_caps": 256,
    "gst_helper::gst_nvquery_is_text_embedding": 256,
    "gst_helper::gst_nvquery_is_update_caps": 256,
    "gst_helper::gst_nvquery_is_uri_from_streamid": 256,
    "nvds_meta::nvds_version": 256,
    "nvds_meta::nvds_get_nth_frame_meta": 256,
    "nvds_meta::nvds_get_nth_audio_frame_meta": 256,
    "gst_helper::gst_nvmessage_parse_force_pipeline_eos": 256,
    "gst_helper::nvds_get_enable_latency_measurement": 256,
    "gst_helper::nvds_get_enable_per_component_latency_measurement": 256,
    "gst_helper::nvds_get_latency_measurement_silent": 256,
    "nvdsgst_meta::nvds_meta_api_get_type": 256,
    "nvdsgst_meta::nvds_meta_get_info": 256,
    "gstnvdsseimeta::gst_video_sei_meta_api_get_type": 256,
    "gstnvdsseimeta::gst_video_sei_meta_get_info": 256,
    "gst_helper::gst_nvds_buffer_pool_get_type": 256,
}


def operation_count(identity, fixtures, repeats=None):
    repeats = READ_ONLY_REPEATS if repeats is None else repeats
    if any(READ_ONLY_REPEATS.get(k) != v for k, v in repeats.items()):
        raise ValueError("unexpected repeat controls")
    return fixtures * repeats.get(identity, 1)


# Longer windows for cold resource operations, including every owned-string
# REST event parser rather than only members that previously failed.
LONG_OBSERVATIONS = {
    "nvds_meta::nvds_destroy_audio_batch_meta": 201,
    "nvds_meta::nvds_clear_audio_frame_meta_list": 201,
    "gst_helper::nvds_get_enable_latency_measurement": 33,
    "gst_helper::nvds_get_enable_per_component_latency_measurement": 33,
    "gst_helper::nvds_get_latency_measurement_silent": 33,
    "gst_helper::gst_nvevent_parse_dec_drop_frame_interval_update": 201,
    "gst_helper::gst_nvevent_parse_dec_skip_frame_update": 201,
    "gst_helper::gst_nvevent_parse_dec_enable_low_latency_mode": 201,
    "gst_helper::gst_nvevent_parse_enc_bitrate_update": 201,
    "gst_helper::gst_nvevent_parse_enc_force_intra": 201,
    "gst_helper::gst_nvevent_parse_enc_iframeinterval_update": 201,
    "gst_helper::gst_nvevent_parse_osd_process_mode_update": 201,
    "gst_helper::gst_nvevent_parse_roi_update": 201,
    "nvds_meta::nvds_remove_display_meta_from_frame": 201,
    "gst_helper::nvds_release_latency_meta": 201,
    "gst_helper::nvds_copy_latency_meta": 201,
    "gstnvdsseimeta::gst_buffer_add_video_sei_meta": 201,
    "gst_helper::nvds_set_output_system_timestamp": 201,
    "gst_helper::gst_nvevent_parse_enc_force_idr": 201,
}


def observation_count(identity, minimum, declared=None):
    declared = LONG_OBSERVATIONS if declared is None else declared
    if any(LONG_OBSERVATIONS.get(k) != v for k, v in declared.items()):
        raise ValueError("unexpected observation controls")
    return max(minimum, declared.get(identity, minimum))


FAMILY_BATCH_LIMITS = {"nvmot_iou": 256}


def fixture_count(identity, requested, declared=None):
    declared = FAMILY_BATCH_LIMITS if declared is None else declared
    if any(FAMILY_BATCH_LIMITS.get(k) != v for k, v in declared.items()):
        raise ValueError("unexpected fixture controls")
    return min(requested, declared.get(identity.split("::", 1)[0], requested))
