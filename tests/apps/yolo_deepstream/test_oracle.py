# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import tempfile
import unittest
from pathlib import Path

from run_acceptance import validate_result

VIDEO = {
    "codec_type": "video",
    "width": 1280,
    "height": 720,
    "nb_read_frames": "32",
}


def kitti_line(label="person", left=10, top=20, right=100, bottom=200, confidence=0.9):
    return (
        f"{label} 0.0 0 0.0 {left} {top} {right} {bottom} "
        f"0.0 0.0 0.0 0.0 0.0 0.0 0.0 {confidence}\n"
    )


class OutputOracle(unittest.TestCase):
    def write_frames(self, root, count=3, line=None):
        kitti = Path(root) / "kitti"
        kitti.mkdir()
        for frame in range(count):
            (kitti / f"00_000_{frame:06d}.txt").write_text(line or kitti_line())
        return kitti

    def test_accepts_detections_and_decoded_video(self):
        with tempfile.TemporaryDirectory() as tmp:
            kitti = self.write_frames(tmp)
            self.assertEqual(
                validate_result(kitti, "App run successful\n", VIDEO),
                (3, 3, 32),
            )

    def test_rejects_eos_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            kitti = Path(tmp) / "kitti"
            kitti.mkdir()
            with self.assertRaisesRegex(AssertionError, "three frames"):
                validate_result(kitti, "Received EOS\nApp run successful\n", VIDEO)

    def test_rejects_failed_app_with_stale_outputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            kitti = self.write_frames(tmp)
            with self.assertRaisesRegex(AssertionError, "successfully"):
                validate_result(kitti, "App run failed\n", VIDEO)

    def test_rejects_unknown_detections(self):
        with tempfile.TemporaryDirectory() as tmp:
            kitti = self.write_frames(tmp, line=kitti_line(label="background"))
            with self.assertRaisesRegex(AssertionError, "person or car"):
                validate_result(kitti, "App run successful\n", VIDEO)

    def test_rejects_invalid_rectangle(self):
        with tempfile.TemporaryDirectory() as tmp:
            kitti = self.write_frames(tmp, line=kitti_line(right=5))
            with self.assertRaisesRegex(AssertionError, "rectangle"):
                validate_result(kitti, "App run successful\n", VIDEO)

    def test_rejects_undecodable_video(self):
        with tempfile.TemporaryDirectory() as tmp:
            kitti = self.write_frames(tmp)
            metadata = dict(VIDEO, nb_read_frames="0")
            with self.assertRaisesRegex(AssertionError, "decodable"):
                validate_result(kitti, "App run successful\n", metadata)


if __name__ == "__main__":
    unittest.main()
