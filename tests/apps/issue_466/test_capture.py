"""Unmodified app contract: stable IDs, rendered in-bbox masks, and EOS."""

import copy
import tempfile
import unittest
from pathlib import Path

from trace_observer import read_tracks
from validate_capture import validate_capture


def obj(frame, x):
    return {
        "id": 17,
        "bbox": [x, 20.0, 10.0, 12.0],
        "mask": {
            "width": 10,
            "height": 12,
            "positive_pixels": 28,
            "active_bounds": [2, 1, 7, 10],
        },
    }


GOOD = {
    "origin": "deepstream-app:deepstream-masktracker",
    "observation": "kitti+rendered-video",
    "frames": [
        {"frame": 0, "objects": [obj(0, 10.0)]},
        {"frame": 1, "objects": [obj(1, 11.0)]},
        {"frame": 2, "objects": [obj(2, 13.0)]},
    ],
    "eos": True,
}


class CaptureContract(unittest.TestCase):
    def test_accepts_moving_masked_track(self):
        validate_capture(GOOD)

    def test_rejects_missing_native_observation(self):
        bad = copy.deepcopy(GOOD)
        bad["observation"] = "injected-metadata-probe"
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_detector_only(self):
        bad = copy.deepcopy(GOOD)
        bad["frames"][1]["objects"][0]["mask"]["positive_pixels"] = 0
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_overlay_with_too_little_coverage(self):
        bad = copy.deepcopy(GOOD)
        bad["frames"][1]["objects"][0]["mask"]["positive_pixels"] = 6
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_mask_outside_bbox(self):
        bad = copy.deepcopy(GOOD)
        bad["frames"][1]["objects"][0]["mask"]["width"] = 100
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_active_pixels_outside_mask(self):
        bad = copy.deepcopy(GOOD)
        bad["frames"][1]["objects"][0]["mask"]["active_bounds"][2] = 20
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_reassigned_ids(self):
        bad = copy.deepcopy(GOOD)
        bad["frames"][1]["objects"][0]["id"] = 18
        bad["frames"][2]["objects"][0]["id"] = 19
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_static_track(self):
        bad = copy.deepcopy(GOOD)
        for frame in bad["frames"]:
            frame["objects"][0]["bbox"][0] = 10.0
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_missing_eos(self):
        bad = copy.deepcopy(GOOD)
        bad["eos"] = False
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_reads_tracked_kitti_coordinates_after_object_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            row = "person 1 0.0 0 0.0 64.0 307.0 170.0 412.0 0 0 0 0 0 0 0 0.95\n"
            path = Path(tmp) / "00_000_000000.txt"
            path.write_text(row)
            frame = read_tracks(Path(tmp))[0]
            self.assertEqual(frame["objects"][0]["bbox"], [64.0, 307.0, 106.0, 105.0])


if __name__ == "__main__":
    unittest.main()
