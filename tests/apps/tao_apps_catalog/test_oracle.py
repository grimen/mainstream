# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import struct
import tempfile
import unittest
from pathlib import Path

from output_oracle import validate_result

VIDEO = {"codec_type": "video", "width": 1280, "height": 720, "nb_read_frames": "8"}


class OutputOracle(unittest.TestCase):
    def test_video_requires_functional_output_not_eos(self):
        spec = {"oracle": "video", "ssim_min": 0.9}
        with self.assertRaisesRegex(AssertionError, "video stream"):
            validate_result(spec, True, "End of stream", {})
        with self.assertRaisesRegex(AssertionError, "golden"):
            validate_result(spec, True, "End of stream", {"video": VIDEO, "ssim": 0.2})
        self.assertEqual(
            validate_result(spec, True, "End of stream", {"video": VIDEO, "ssim": 0.99})["frames"],
            8,
        )

    def test_failed_app_rejects_stale_output(self):
        spec = {"oracle": "video"}
        with self.assertRaisesRegex(AssertionError, "stale output"):
            validate_result(spec, False, "failed", {"video": VIDEO, "ssim": 1.0})

    def test_plate_requires_text_and_frames(self):
        spec = {"oracle": "plate", "expected": "ABC123"}
        output = (
            "Plate License ABC123\n" + "Frame Number = 1 Vehicle Count = 1 Person Count = 0\n" * 8
        )
        self.assertEqual(validate_result(spec, True, output, {})["plates"], 1)
        with self.assertRaisesRegex(AssertionError, "expected plate"):
            validate_result(spec, True, output.replace("ABC123", "XYZ789"), {})
        with self.assertRaisesRegex(AssertionError, "eight LPR frames"):
            validate_result(spec, True, "Plate License ABC123\n", {})

    def test_kitti_requires_expected_label_and_geometry(self):
        spec = {"oracle": "kitti", "expected": "Vehicle"}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "00_000_000000.txt"
            path.write_text("Vehicle 0 0 0 10 20 30 40\n" * 8)
            self.assertEqual(validate_result(spec, True, "", {"kitti_dir": tmp})["detections"], 8)
            path.write_text("Vehicle 0 0 0 30 20 10 40\n" * 8)
            with self.assertRaisesRegex(AssertionError, "rectangle"):
                validate_result(spec, True, "", {"kitti_dir": tmp})

    def test_tensor_requires_expected_values_and_class(self):
        spec = {
            "oracle": "tensor",
            "expected_values": [0.05, 0.95],
            "labels": ["other", "vehicle"],
            "expected": "vehicle",
        }
        with tempfile.TemporaryDirectory() as tmp:
            for batch in range(8):
                path = (
                    Path(tmp)
                    / f"gstnvdsinfer_uid-01_layer-scores_batch-{batch:010d}_batchsize-01.bin"
                )
                path.write_bytes(struct.pack("<2f", 0.05, 0.95))
            self.assertEqual(
                validate_result(spec, True, "", {"tensor_dir": tmp})["label"], "vehicle"
            )
            with self.assertRaisesRegex(AssertionError, "values"):
                validate_result(
                    dict(spec, expected_values=[0.95, 0.05]), True, "", {"tensor_dir": tmp}
                )

    def test_mask_requires_independent_expected_coverage(self):
        spec = {"oracle": "mask", "expected": 0.5}
        self.assertEqual(
            validate_result(spec, True, "", {"mask_coverage": 0.5})["mask_coverage"], 0.5
        )
        with self.assertRaisesRegex(AssertionError, "coverage"):
            validate_result(spec, True, "", {"mask_coverage": 0.0})


if __name__ == "__main__":
    unittest.main()
