"""Unmodified app contract: stable IDs, in-bbox masks, SAM2 updates, EOS."""

import copy
import unittest

from validate_capture import validate_capture as oracle_validate_capture

OPEN_TRACKER_SHA = "a" * 64
OPEN_TRACKER_PATH = "/opt/mainstream/lib/libnvmot_sam2.so"


def validate_capture(capture):
    oracle_validate_capture(
        capture,
        expected_tracker_sha256=OPEN_TRACKER_SHA,
        expected_tracker_path=OPEN_TRACKER_PATH,
    )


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
    "backend": "MaskTracker/SAM2",
    "loaded_tracker": {
        "resolved_path": OPEN_TRACKER_PATH,
        "sha256": OPEN_TRACKER_SHA,
    },
    "sam2_memory_updates": 2,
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

    def test_rejects_wrong_loaded_tracker_hash(self):
        bad = copy.deepcopy(GOOD)
        bad["loaded_tracker"]["sha256"] = "b" * 64
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_closed_tracker_resolution(self):
        bad = copy.deepcopy(GOOD)
        bad["loaded_tracker"]["resolved_path"] = (
            "/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so"
        )
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_detector_only(self):
        bad = copy.deepcopy(GOOD)
        bad["backend"] = "detector-only"
        bad["sam2_memory_updates"] = 0
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_missing_sam2_memory_update(self):
        bad = copy.deepcopy(GOOD)
        bad["sam2_memory_updates"] = 0
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_empty_mask(self):
        bad = copy.deepcopy(GOOD)
        bad["frames"][1]["objects"][0]["mask"]["positive_pixels"] = 0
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


if __name__ == "__main__":
    unittest.main()
