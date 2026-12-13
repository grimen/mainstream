# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import json
import tempfile
import unittest
from pathlib import Path

import run_acceptance
from output_oracle import dimensions_available, load_frames, validate_result


def frame(source="camera", label="person", attributes=None, width=1280, height=720):
    objects = []
    if label is not None:
        objects.append({"label": label, "attributes": attributes or []})
    return {"source_id": source, "metadata": {"objects": objects}, "width": width, "height": height}


class TrackerSampleRoot(unittest.TestCase):
    def test_tracker_is_selected_per_sample(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / "build"
            libraries = build / "libs"
            libraries.mkdir(parents=True)
            for name in ("libnvds_nvdcf.so", "libnvds_nvmot_iou.so"):
                (libraries / name).touch()
            for backend, library in (
                ("nvdcf", "libnvds_nvdcf.so"),
                ("iou", "libnvds_nvmot_iou.so"),
            ):
                work = root / backend
                work.mkdir()
                sample_root = run_acceptance.tracker_sample_root(work, build, backend)
                alias = sample_root / "lib/libnvds_nvmultiobjecttracker.so"
                self.assertEqual(alias.resolve(strict=True), libraries / library)
            self.assertFalse((build / "lib").exists())

    def test_missing_open_tracker_fails_before_launch(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            with self.assertRaisesRegex(RuntimeError, "libnvds_nvdcf.so"):
                run_acceptance.tracker_sample_root(root, root / "build", "nvdcf")


class OutputOracle(unittest.TestCase):
    def test_live_metadata_counts_complete_lines_before_an_unflushed_record(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "metadata.json"
            first = frame()
            next_line = json.dumps(frame(source="second"), ensure_ascii=False).encode()
            path.write_bytes(json.dumps(first).encode() + b"\n" + next_line[:17])
            self.assertEqual(load_frames(path, growing=True), [first])
            with self.assertRaises(json.JSONDecodeError):
                load_frames(path)

    def test_eos_only_is_not_acceptance(self):
        with self.assertRaisesRegex(AssertionError, "at least 1 frames"):
            validate_result({}, True, "End of stream", {})

    def test_failed_process_rejects_stale_metadata(self):
        with self.assertRaisesRegex(AssertionError, "stale output"):
            validate_result({}, False, "failed", {"frames": [frame()]})

    def test_rejects_unexpected_critical_logs_only(self):
        known = "(python): GStreamer-CRITICAL **: The created element should be floating, this is probably caused by faulty bindings"
        self.assertEqual(validate_result({}, True, known, {"frames": [frame()]})["frames"], 1)
        with self.assertRaisesRegex(AssertionError, "reported an error"):
            validate_result({}, True, "GStreamer-CRITICAL **: invalid pad", {"frames": [frame()]})

    def test_requires_app_specific_objects_and_attributes(self):
        spec = {"labels": ["face"], "attributes": ["age", "gender"]}
        evidence = {"frames": [frame(label="face", attributes=[{"name": "age"}])]}
        with self.assertRaisesRegex(AssertionError, "attributes"):
            validate_result(spec, True, "", evidence)
        evidence["frames"][0]["metadata"]["objects"][0]["attributes"].append({"name": "gender"})
        self.assertEqual(validate_result(spec, True, "", evidence)["objects"], 1)
        with self.assertRaisesRegex(AssertionError, "objects"):
            validate_result(spec, True, "", {"frames": [frame(label="car")]})

    def test_requires_live_control_transitions(self):
        spec = {"control_required": ["off", "on"]}
        with self.assertRaisesRegex(AssertionError, "controls"):
            validate_result(spec, True, "", {"frames": [frame()], "control": ["off"]})
        summary = validate_result(spec, True, "", {"frames": [frame()], "control": ["off", "on"]})
        self.assertEqual(summary["objects"], 1)

    def test_requires_each_independent_source(self):
        spec = {"source_ids": ["left", "right"], "min_frames": 2}
        evidence = {"frames": [frame(source="left"), frame(source="left")]}
        with self.assertRaisesRegex(AssertionError, "right"):
            validate_result(spec, True, "", evidence)
        evidence["frames"].append(frame(source="right"))
        self.assertEqual(validate_result(spec, True, "", evidence)["frames"], 3)

    def test_requires_real_artifacts_and_dimensions(self):
        with tempfile.TemporaryDirectory() as tmp:
            spec = {"artifacts": ["result.mp4"], "dimensions": [[1920, 1080]]}
            evidence = {"frames": [frame(width=1920, height=1080)], "work": tmp}
            with self.assertRaisesRegex(AssertionError, "result.mp4"):
                validate_result(spec, True, "", evidence)
            Path(tmp, "result.mp4").write_bytes(b"video")
            self.assertEqual(validate_result(spec, True, "", evidence)["frames"], 1)

    def test_decoded_images_supply_output_dimensions(self):
        import cv2
        import numpy as np

        with tempfile.TemporaryDirectory() as tmp:
            image = Path(tmp) / "frame.jpeg"
            self.assertTrue(cv2.imwrite(str(image), np.zeros((360, 640, 3), dtype=np.uint8)))
            self.assertTrue(dimensions_available([[640, 360]], [], [image]))
            self.assertFalse(dimensions_available([[1280, 720]], [], [image]))
            image.write_bytes(b"partial")
            self.assertFalse(dimensions_available([[640, 360]], [], [image]))

    def test_metadata_loader_rejects_empty_and_non_json_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "meta.jsonl"
            with self.assertRaisesRegex(AssertionError, "no output"):
                load_frames(path)
            path.write_text("not-json\n")
            with self.assertRaises(json.JSONDecodeError):
                load_frames(path)
            path.write_text(json.dumps(frame()) + "\n")
            self.assertEqual(load_frames(path)[0]["source_id"], "camera")


if __name__ == "__main__":
    unittest.main()
