"""Contract checks for every TAO app variant in the suite."""

import copy
import hashlib
import json
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str((HERE / "../../fixtures/tao_app_suite").resolve()))
from make_open_models import (  # noqa: E402
    CLASS_LABEL,
    CLASS_NAMES,
    CLASS_SCORES,
    MASK_COVERAGE,
    PLATE,
    PLATE_ALPHABET,
    PLATE_INDICES,
    POSE_CLASS,
    POSE_LOGITS,
    SEG_VALUES,
    class_label_from_scores,
    det_frame_box,
    mask_coverage_from_values,
    plate_from_indices,
    pose_class_from_logits,
)
from run_variant import verify_file  # noqa: E402
from validate_capture import validate_capture, validate_manifest  # noqa: E402

MANIFEST = json.loads((HERE / "../../fixtures/tao_app_suite/manifest.json").resolve().read_text())
EXPECTED = {
    "c_detection",
    "c_classifier",
    "c_segmentation",
    "c_mdx",
    "c_nvocdr",
    "c_pose",
    "c_preprocessing",
    "c_lpr",
    "py_detection",
    "py_instance_segmentation",
    "py_segmentation",
    "py_mdx",
    "py_nvocdr",
    "py_pose",
    "py_lpr",
}


class ContractTest(unittest.TestCase):
    def test_catalog_is_complete(self):
        self.assertEqual(set(MANIFEST["variants"]), EXPECTED)
        validate_manifest(MANIFEST)

    def test_each_variant_requires_eos_and_its_own_output(self):
        for name, variant in MANIFEST["variants"].items():
            if variant["status"] == "open_backend_absent":
                continue
            fixture = copy.deepcopy(MANIFEST)
            fixture["variants"][name]["expected"] = {
                "boxes": [[10, 20, 30, 40]],
                "class_label": "vehicle",
                "mask_coverage": 0.5,
                "plate_string": "ABC123",
                "ocr_text": "OPEN",
                "pose_class": "standing",
            }[variant["oracle"]]
            good = {
                "variant": name,
                "eos": True,
                "observations": {variant["oracle"]: fixture["variants"][name]["expected"]},
            }
            validate_capture(fixture, name, good)
            for bad in (
                {"variant": name, "eos": False, "observations": good["observations"]},
                {"variant": name, "eos": True, "observations": {}},
                {"variant": "other", "eos": True, "observations": good["observations"]},
            ):
                with self.subTest(name=name, bad=bad), self.assertRaises(ValueError):
                    validate_capture(fixture, name, bad)

    def test_wrong_values_are_rejected(self):
        for name, variant in MANIFEST["variants"].items():
            if variant["status"] == "open_backend_absent":
                continue
            fixture = copy.deepcopy(MANIFEST)
            fixture["variants"][name]["expected"] = {
                "boxes": [[10, 20, 30, 40]],
                "class_label": "vehicle",
                "mask_coverage": 0.5,
                "plate_string": "ABC123",
                "ocr_text": "OPEN",
                "pose_class": "standing",
            }[variant["oracle"]]
            bad = {"variant": name, "eos": True, "observations": {variant["oracle"]: "wrong"}}
            with self.subTest(name=name), self.assertRaises(ValueError):
                validate_capture(fixture, name, bad)

    def test_source_and_config_hash_mutation(self):
        source = (
            HERE / "../../../src/apps/tao_apps/apps/tao_detection/deepstream_det_app.c"
        ).resolve()
        actual = hashlib.sha256(source.read_bytes()).hexdigest()
        verify_file(source, actual)
        with self.assertRaises(ValueError):
            verify_file(source, "0" * 64 if actual != "0" * 64 else "1" * 64)
        with self.assertRaises(ValueError):
            verify_file(source.with_name("missing-tao-config.yml"), actual)
        self.assertEqual(MANIFEST["variants"]["c_detection"]["source_sha256"], actual)

    def test_missing_provenance_cannot_be_accepted(self):
        bad = copy.deepcopy(MANIFEST)
        bad["models"][0]["sha256"] = None
        with self.assertRaises(ValueError):
            validate_manifest(bad, require_shipped=True)

    def test_pinned_outputs_follow_parser_math(self):
        box_1080 = det_frame_box(1920, 1080)
        box_720 = det_frame_box(1280, 720)
        label = class_label_from_scores(CLASS_SCORES, CLASS_NAMES)
        coverage = mask_coverage_from_values(SEG_VALUES)
        plate = plate_from_indices(PLATE_INDICES, PLATE_ALPHABET)
        pose = pose_class_from_logits(POSE_LOGITS)
        self.assertEqual(label, CLASS_LABEL)
        self.assertEqual(coverage, MASK_COVERAGE)
        self.assertEqual(plate, PLATE)
        self.assertEqual(pose, POSE_CLASS)
        expected = {
            "c_detection": box_1080,
            "py_detection": box_1080,
            "c_mdx": box_1080,
            "c_preprocessing": box_1080,
            "py_mdx": box_720,
            "c_classifier": label,
            "c_segmentation": coverage,
            "py_segmentation": coverage,
            "py_instance_segmentation": coverage,
            "c_pose": pose,
            "py_pose": pose,
            "c_lpr": plate,
            "py_lpr": plate,
        }
        for name, value in expected.items():
            with self.subTest(name=name):
                self.assertEqual(MANIFEST["variants"][name]["expected"], value)
                self.assertEqual(MANIFEST["variants"][name]["status"], "pinned")

    def test_shipped_pins_except_nvocdr(self):
        validate_manifest(MANIFEST, require_shipped=True)
        for name in ("c_nvocdr", "py_nvocdr"):
            spec = MANIFEST["variants"][name]
            self.assertEqual(spec["status"], "open_backend_absent")
            self.assertIsNone(spec["expected"])
            self.assertIsNone(spec["command"])
        self.assertNotIn("c_nvocdr", {item["id"] for item in MANIFEST["models"]})
        self.assertNotIn("py_nvocdr", {item["id"] for item in MANIFEST["models"]})

    def test_preloaded_probe_carries_no_toolchain_runpath(self):
        # The observer LD_PRELOADs the probe into the host-built app, so the
        # probe must resolve GStreamer and libc from that process. A RUNPATH
        # into a Nix store or a build tree loads a second libc next to the
        # host one, and the app's plugin scan fails.
        probe = (HERE / "../../.." / MANIFEST["probe"]["path"]).resolve()
        data = probe.read_bytes()
        for prefix in (b"/nix/store/", b"/mnt/", b"/home/", b"/tmp/"):
            with self.subTest(prefix=prefix):
                self.assertFalse(prefix in data, f"{probe.name} embeds {prefix.decode()}")


if __name__ == "__main__":
    unittest.main()
