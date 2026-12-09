# SPDX-License-Identifier: Apache-2.0
import json
import unittest

from direct_metrics import provider_metrics, trt_metrics


def record():
    return dict(
        status="complete",
        batch=4,
        warmup_calls=10,
        completed_calls=100,
        measured_seconds=1,
        infer_fps=400,
        graph_requested=True,
        input_device=True,
        output_device=True,
    )


def text(value):
    return (
        "PROVIDER_RESULT "
        + json.dumps(value)
        + "\nmainstream-migraphx-graph: captures=1 replays=108 ordinary=2 fallbacks=0 disabled=0\n"
    )


class ProviderMetricsTests(unittest.TestCase):
    def test_trt_requires_success_full_host_window_shape_and_device_only_mode(self):
        log = "Input inference shape : images=4x3x640x640\nData transfers: Disabled\nCUDA Graph: Disabled\nThroughput: 100 qps\nTotal Host Walltime: 300.004 s\n&&&& PASSED TensorRT.trtexec\n"
        self.assertEqual(trt_metrics(log, 4, 300)["infer_fps"], 400)
        for old, new in (
            ("300.004", "299"),
            ("Throughput: 100", "Throughput: 0"),
            ("4x3", "1x3"),
            ("Data transfers: Disabled", "Data transfers: Enabled"),
            ("PASSED", "FAILED"),
        ):
            with self.subTest(field=old):
                self.assertIsNone(trt_metrics(log.replace(old, new), 4, 300)["infer_fps"])

    def test_requires_full_time_device_io_shape_and_real_replay(self):
        good = record()
        self.assertEqual(provider_metrics(text(good), 4, 1, True)["infer_fps"], 400)
        for field, value in [
            ("batch", 1),
            ("warmup_calls", 0),
            ("completed_calls", 0),
            ("measured_seconds", 0.5),
            ("infer_fps", 500),
            ("input_device", False),
            ("output_device", False),
        ]:
            bad = good | {field: value}
            with self.subTest(field=field):
                self.assertIsNone(provider_metrics(text(bad), 4, 1, True)["infer_fps"])
        self.assertIsNone(
            provider_metrics(text(good).replace("fallbacks=0", "fallbacks=1"), 4, 1, True)[
                "infer_fps"
            ]
        )
        self.assertIsNone(
            provider_metrics("PROVIDER_RESULT " + json.dumps(good), 4, 1, True)["infer_fps"]
        )
        self.assertIsNone(provider_metrics("PROVIDER_RESULT bad", 4, 1, True)["infer_fps"])
        plain = good | {"graph_requested": False}
        self.assertEqual(
            provider_metrics("PROVIDER_RESULT " + json.dumps(plain), 4, 1, False)["infer_fps"], 400
        )


if __name__ == "__main__":
    unittest.main()
