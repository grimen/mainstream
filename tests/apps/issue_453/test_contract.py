# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""App contract from the shipped preprocess/infer config and issue #453."""
import hashlib
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
FIXTURE = ROOT / "tests/fixtures/issue_453"


class Contract(unittest.TestCase):
    def test_manifest_pins_shipped_config_and_roi_shape(self):
        manifest = json.loads((FIXTURE / "manifest.json").read_text())
        app = ROOT / "src/apps/sample_apps/deepstream-preprocess-test"
        self.assertEqual(manifest["preprocess_sha256"], hashlib.sha256(
            (app / "config_preprocess.txt").read_bytes()).hexdigest())
        self.assertEqual(manifest["infer_sha256"], hashlib.sha256(
            (app / "config_infer.txt").read_bytes()).hexdigest())
        for name, expected_hash in manifest["input_sha256"].items():
            self.assertEqual(hashlib.sha256((FIXTURE / name).read_bytes()).hexdigest(), expected_hash)
        self.assertEqual(manifest["tensor_shape"], [8, 3, 544, 960])
        self.assertEqual(manifest["tensor_name"], "input_1:0")
        self.assertEqual(manifest["preprocess_unique_id"], 5)
        self.assertEqual(manifest["target_gie_id"], 1)
        self.assertEqual(manifest["source_roi_counts"], [2, 2, 3, 1])
        self.assertEqual(manifest["max_outside_detections"], 0)
        self.assertGreater(manifest["minimum_inside_detections"], 0)
        self.assertEqual(manifest["required_infer_mode"], "input-tensor-meta")
        self.assertRegex(manifest["model_sha256"], r"^[0-9a-f]{64}$")
        self.assertEqual(
            manifest["model_sha256"],
            hashlib.sha256((FIXTURE / "detector.onnx").read_bytes()).hexdigest(),
        )

    def test_eos_only_and_normal_infer_path_fail(self):
        with tempfile.TemporaryDirectory() as tmp:
            evidence = Path(tmp) / "evidence.json"
            evidence.write_text(json.dumps({"eos": True, "app_exit_code": 0,
                "tensor_shape": [8, 3, 544, 960], "tensor_name": "input_1:0",
                "tensor_meta_seen": True,
                "infer_input_tensor_meta": False,
                "inside_detections": 3, "outside_detections": 0}))
            result = subprocess.run([sys.executable, str(HERE / "verify.py"),
                                     str(FIXTURE / "manifest.json"), str(evidence)],
                                    capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("input-tensor-meta", result.stderr)

    def test_amd_opt_in_rejects_missing_real_dependencies(self):
        result = subprocess.run([sys.executable, str(HERE / "run_acceptance.py"), str(ROOT)],
                                env={"MAINSTREAM_RUN_AMD_453": "1"},
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("before AMD launch", result.stderr)

    def _base_evidence(self, manifest):
        return {
            "eos": True,
            "app_exit_code": 0,
            "tensor_shape": list(manifest["tensor_shape"]),
            "tensor_name": manifest["tensor_name"],
            "tensor_meta_seen": True,
            "infer_input_tensor_meta": True,
            "infer_consumed_preprocess_meta": True,
            "inside_detections": manifest["minimum_inside_detections"],
            "outside_detections": manifest["max_outside_detections"],
            "input_sha256": dict(manifest["input_sha256"]),
            "model_sha256": manifest["model_sha256"],
        }

    def _reject(self, evidence, needle, manifest=None):
        manifest = manifest if manifest is not None else json.loads((FIXTURE / "manifest.json").read_text())
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "evidence.json"
            man_path = Path(tmp) / "manifest.json"
            path.write_text(json.dumps(evidence))
            man_path.write_text(json.dumps(manifest))
            result = subprocess.run(
                [sys.executable, str(HERE / "verify.py"), str(man_path), str(path)],
                capture_output=True,
                text=True,
            )
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(needle, result.stderr)
        print(f"ORACLE_REJECT {needle}: {result.stderr.strip()}")

    def test_oracle_rejects_bad_cases(self):
        manifest = json.loads((FIXTURE / "manifest.json").read_text())
        base = self._base_evidence(manifest)
        missing = dict(base, tensor_meta_seen=False)
        self._reject(missing, "preprocess tensor metadata missing")
        wrong_shape = dict(base, tensor_shape=[1, 3, 640, 640])
        self._reject(wrong_shape, "preprocess tensor shape mismatch")
        wrong_name = dict(base, tensor_name="images")
        self._reject(wrong_name, "preprocess tensor name mismatch")
        no_consume = dict(base, infer_consumed_preprocess_meta=False)
        self._reject(no_consume, "nvinfer did not consume input-tensor-meta")
        below = dict(base, inside_detections=manifest["minimum_inside_detections"] - 1)
        self._reject(below, "inside ROI detections below minimum")
        outside = dict(base, outside_detections=manifest["max_outside_detections"] + 1)
        self._reject(outside, "outside ROI detections present")
        bad_inputs = dict(base)
        bad_inputs["input_sha256"] = dict(base["input_sha256"])
        bad_inputs["input_sha256"]["roi_source_0.mp4"] = "0" * 64
        self._reject(bad_inputs, "fixture input hashes mismatch")
        changed_model = dict(base, model_sha256="ab" * 32)
        self._reject(changed_model, "required model hash missing or changed")
        unpinned = json.loads(json.dumps(manifest))
        unpinned["model_sha256"] = None
        unpinned_evidence = dict(base, model_sha256=None)
        self._reject(unpinned_evidence, "required model hash missing or changed", unpinned)
        no_eos = dict(base, eos=False)
        self._reject(no_eos, "unmodified sample did not reach clean EOS")
        bad_exit = dict(base, app_exit_code=1)
        self._reject(bad_exit, "unmodified sample did not reach clean EOS")

    def test_missing_detections_fail(self):
        with tempfile.TemporaryDirectory() as tmp:
            evidence = Path(tmp) / "evidence.json"
            evidence.write_text(json.dumps({"eos": True, "app_exit_code": 0,
                "tensor_shape": [8, 3, 544, 960], "tensor_name": "input_1:0",
                "tensor_meta_seen": True,
                "infer_input_tensor_meta": True, "infer_consumed_preprocess_meta": True,
                "inside_detections": 0, "outside_detections": 0}))
            result = subprocess.run([sys.executable, str(HERE / "verify.py"),
                                     str(FIXTURE / "manifest.json"), str(evidence)],
                                    capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("inside", result.stderr)


if __name__ == "__main__":
    unittest.main()
