# SPDX-License-Identifier: Apache-2.0
"""GPU_MAX_HW_QUEUES is recorded with every run and must match across a
provider/pipeline comparison.

HIP's documented default is four hardware queues per device and process, with
further streams assigned round-robin onto them
(https://rocm.docs.amd.com/projects/HIP/en/docs-7.2.0/reference/env_variables.html).
A different queue limit changes stream overlap, so runs that differ in it are
not comparable. The harness records the value but never sets it.
"""

import os
import unittest
from unittest.mock import patch

from compare_results import direct_series_errors
from run_benchmark import runtime_controls


def manifest(controls):
    return {
        "model": "model.onnx",
        "environment": {"model_sha256": "digest", "performance_controls": controls},
    }


def series(controls):
    return {
        "model": "model.onnx",
        "model_sha256": "digest",
        "performance_controls": {"amd": controls},
    }


class QueueControlTests(unittest.TestCase):
    def test_unset_limit_is_recorded_distinctly_without_override(self):
        with patch.dict(os.environ):
            os.environ.pop("GPU_MAX_HW_QUEUES", None)
            controls = runtime_controls()
            self.assertIn("GPU_MAX_HW_QUEUES", controls)
            self.assertIsNone(controls["GPU_MAX_HW_QUEUES"])
            self.assertNotIn("GPU_MAX_HW_QUEUES", os.environ)

    def test_explicit_limit_is_recorded_without_override(self):
        with patch.dict(os.environ, {"GPU_MAX_HW_QUEUES": "8"}):
            self.assertEqual(runtime_controls()["GPU_MAX_HW_QUEUES"], "8")
            self.assertEqual(os.environ["GPU_MAX_HW_QUEUES"], "8")

    def test_direct_reference_must_use_the_same_queue_limit(self):
        pipeline = manifest({"GPU_MAX_HW_QUEUES": "8"})
        for value in (None, "4"):
            with self.subTest(value=value):
                self.assertIn(
                    "direct_queue_control_mismatch",
                    direct_series_errors(pipeline, series({"GPU_MAX_HW_QUEUES": value})),
                )
        self.assertEqual(direct_series_errors(pipeline, series({"GPU_MAX_HW_QUEUES": "8"})), [])

    def test_recorded_unset_limit_differs_from_missing_provenance(self):
        pipeline = manifest({"GPU_MAX_HW_QUEUES": None})
        self.assertIn("direct_queue_control_mismatch", direct_series_errors(pipeline, series({})))
        self.assertEqual(direct_series_errors(pipeline, series({"GPU_MAX_HW_QUEUES": None})), [])
        # Evidence recorded before the field existed stays comparable.
        self.assertEqual(direct_series_errors(manifest({}), series({})), [])


if __name__ == "__main__":
    unittest.main()
