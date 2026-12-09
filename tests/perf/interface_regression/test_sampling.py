# SPDX-License-Identifier: Apache-2.0
import re
import unittest
from pathlib import Path

from sampling import operation_count


class SamplingTests(unittest.TestCase):
    def test_critical_runtime_output_is_not_timing_evidence(self):
        from evidence import reject_critical_output

        with self.assertRaisesRegex(ValueError, "critical"):
            reject_critical_output("GStreamer-CRITICAL **: gst_poll_get_read_gpollfd failed")
        reject_critical_output("ordinary diagnostic warning")

    def test_python_and_c_repeat_controls_agree(self):
        from sampling import READ_ONLY_REPEATS

        header = Path(__file__).with_name("sampling.h").read_text()
        symbols = set(re.findall(r'"([A-Za-z_][A-Za-z0-9_]*)"', header))
        self.assertEqual(symbols, {name.split("::", 1)[1] for name in READ_ONLY_REPEATS})

    def test_constant_type_and_info_getters_have_longer_observations(self):
        self.assertEqual(operation_count("nvdsgst_meta::nvds_meta_get_info", 1024), 262144)
        self.assertEqual(operation_count("gst_helper::gst_nvds_buffer_pool_get_type", 1024), 262144)

    def test_state_changing_and_other_calls_are_not_repeated(self):
        for name in (
            "nvds_meta::nvds_remove_display_meta_from_frame",
            "gst_helper::gst_nvquery_stream_caps_new",
            "unknown::fn",
        ):
            self.assertEqual(operation_count(name, 1024), 1024)

    def test_short_read_only_predicates_and_version_use_long_observations(self):
        for name in (
            "nvds_meta::nvds_version",
            "nvds_meta::nvds_get_nth_frame_meta",
            "nvds_meta::nvds_get_nth_audio_frame_meta",
            "gst_helper::gst_nvquery_is_text_embedding",
            "gst_helper::gst_nvquery_is_uri_from_streamid",
            "gst_helper::gst_nvmessage_is_stream_add",
            "gst_helper::gst_nvmessage_parse_force_pipeline_eos",
            "gst_helper::gst_nvmessage_parse_stream_eos",
            "gst_helper::gst_nvmessage_parse_stream_add",
            "gst_helper::gst_nvmessage_parse_stream_remove",
            "gst_helper::gst_nvmessage_parse_fps_stream_add",
            "gst_helper::gst_nvmessage_parse_fps_stream_remove",
            "gst_helper::gst_nvmessage_parse_reconnect_attempt_exceeded",
        ):
            self.assertEqual(operation_count(name, 1024), 262144)
        self.assertEqual(
            operation_count("gst_helper::gst_nvevent_parse_enc_force_intra", 1024), 1024
        )

    def test_expensive_tracker_fixtures_keep_at_least_256_calls_when_requested(self):
        from sampling import fixture_count

        self.assertEqual(fixture_count("nvmot_iou::NvMOT_Process", 1024), 256)
        self.assertEqual(fixture_count("nvmot_iou::NvMOT_Init", 100), 100)
        self.assertEqual(fixture_count("nvds_meta::nvds_create_batch_meta", 1024), 1024)
        self.assertEqual(fixture_count("nvmot_iou::NvMOT_Process", 1024, {}), 1024)
        with self.assertRaisesRegex(ValueError, "fixture controls"):
            fixture_count("nvmot_iou::NvMOT_Process", 1024, {"nvmot_iou": 1})

    def test_legacy_and_declared_count_controls(self):
        self.assertEqual(operation_count("nvdsgst_meta::nvds_meta_get_info", 256, {}), 256)
        with self.assertRaisesRegex(ValueError, "repeat controls"):
            operation_count(
                "nvds_meta::nvds_create_batch_meta", 256, {"nvds_meta::nvds_create_batch_meta": 256}
            )


class ObservationCountTests(unittest.TestCase):
    def test_high_variance_case_uses_more_observations_without_lowering_minimum(self):
        from sampling import observation_count

        self.assertEqual(
            observation_count("nvds_meta::nvds_remove_display_meta_from_frame", 11), 201
        )
        self.assertEqual(observation_count("nvds_meta::nvds_version_print", 11), 11)
        for name in (
            "nvds_get_enable_latency_measurement",
            "nvds_get_enable_per_component_latency_measurement",
            "nvds_get_latency_measurement_silent",
        ):
            self.assertEqual(observation_count("gst_helper::" + name, 11), 33)
        self.assertEqual(observation_count("gst_helper::nvds_release_latency_meta", 11), 201)
        self.assertEqual(observation_count("gst_helper::nvds_copy_latency_meta", 11), 201)
        self.assertEqual(
            observation_count("gstnvdsseimeta::gst_buffer_add_video_sei_meta", 11), 201
        )
        for name in ("nvds_destroy_audio_batch_meta", "nvds_clear_audio_frame_meta_list"):
            self.assertEqual(observation_count("nvds_meta::" + name, 11), 201)
        self.assertEqual(observation_count("gst_helper::nvds_set_output_system_timestamp", 11), 201)
        self.assertEqual(observation_count("gst_helper::gst_nvevent_parse_enc_force_idr", 11), 201)
        self.assertEqual(
            observation_count("gst_helper::gst_nvevent_parse_dec_drop_frame_interval_update", 11),
            201,
        )
        self.assertEqual(
            observation_count("gst_helper::gst_nvevent_parse_enc_bitrate_update", 11), 201
        )
        self.assertEqual(
            observation_count("nvds_meta::nvds_remove_display_meta_from_frame", 300), 300
        )

    def test_legacy_and_invalid_observation_controls(self):
        from sampling import observation_count

        self.assertEqual(
            observation_count("nvds_meta::nvds_remove_display_meta_from_frame", 33, {}), 33
        )
        with self.assertRaisesRegex(ValueError, "observation controls"):
            observation_count("any::method", 11, {"any::method": 2})
