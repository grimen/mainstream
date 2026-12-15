# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract tests for the AMD/mainstream Inference Builder tool.

Derived from DeepStream 9.1 Inference Builder spec schema (ds_detect.yaml) and
mainstream's portable nvinfer key contract (src/libs/gstelements/nvinfer/CONFIG-KEY-AUDIT.md).
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
TOOL_DIR = REPO_ROOT / "tools" / "inference_builder_amd"
CLI = TOOL_DIR / "builder.py"
sys.path.insert(0, str(TOOL_DIR))


def _sample_spec(model_repo: str, onnx_path: str, labels_path: str) -> dict:
    return {
        "name": "amd-yolov8-detect",
        "model_repo": model_repo,
        "models": [
            {
                "name": "yolov8s",
                "backend": "deepstream/nvinfer",
                "max_batch_size": "$MAX_BATCH_SIZE|4",
                "parameters": {
                    "onnx_file": onnx_path,
                    "labelfile_path": labels_path,
                    "network_mode": 2,
                    "network_type": 0,
                    "num_detected_classes": 80,
                    "infer_dims": "3;640;640",
                    "cluster_mode": 2,
                    "pre_cluster_threshold": 0.25,
                    "nms_iou_threshold": 0.45,
                    "batch_timeout": 33333,
                    "tracker_config": {
                        "ll_lib_file": "libnvds_nvmultiobjecttracker.so",
                        "ll_config_file": "config_tracker_IOU.yml",
                        "width": 640,
                        "height": 384,
                    },
                    "kitti_output_path": {"infer": "/tmp/kitti-infer"},
                    "render_config": {
                        "enable_display": "$ENABLE_DISPLAY|false",
                        "enable_osd": True,
                    },
                },
            }
        ],
    }


class TestInferenceBuilderAMD(unittest.TestCase):
    def test_generates_portable_nvinfer_config_and_pipeline_bundle(self) -> None:
        import builder

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            onnx = tmp_path / "yolov8s.onnx"
            labels = tmp_path / "labels.txt"
            onnx.write_bytes(b"ONNX_PLACEHOLDER")
            labels.write_text("person\ncar\n", encoding="utf-8")
            out_dir = tmp_path / "out"

            spec = _sample_spec(str(tmp_path / "repo"), str(onnx), str(labels))
            result = builder.build_pipeline(spec, out_dir, env={"MAX_BATCH_SIZE": "8"})

            cfg_path = Path(result["nvinfer_config"])
            app_cfg_path = Path(result["app_config"])
            run_sh_path = Path(result["launcher_script"])
            self.assertTrue(cfg_path.exists())
            self.assertTrue(app_cfg_path.exists())
            self.assertTrue(run_sh_path.exists())

            cfg_text = cfg_path.read_text(encoding="utf-8")
            self.assertIn("[property]", cfg_text)
            self.assertIn(f"onnx-file={onnx}", cfg_text)
            self.assertIn("batch-size=8", cfg_text)
            self.assertIn("network-mode=2", cfg_text)
            self.assertIn("[class-attrs-all]", cfg_text)
            self.assertIn("pre-cluster-threshold=0.25", cfg_text)

            # Generated config must pass the portable CONFIG-KEY-AUDIT validator.
            audit = builder.validate_nvinfer_config(cfg_text)
            self.assertTrue(audit["valid"], audit)

            # App config includes KITTI output dir, tracker, and primary-gie reference.
            app_text = app_cfg_path.read_text(encoding="utf-8")
            self.assertIn("[primary-gie]", app_text)
            self.assertIn("[tracker]", app_text)
            self.assertIn("gie-kitti-output-dir=/tmp/kitti-infer", app_text)

            # ROCm launcher uses AMD devices, never nvidia runtime flags.
            sh_text = run_sh_path.read_text(encoding="utf-8")
            self.assertIn("GST_PLUGIN_PATH", sh_text)
            self.assertIn("MAINSTREAM_MXR_CACHE", sh_text)
            self.assertIn("/dev/kfd", result["rocm_docker_cmd"])
            self.assertIn("/dev/dri", result["rocm_docker_cmd"])
            self.assertNotIn("--gpus", result["rocm_docker_cmd"])

    def test_rejects_proprietary_tensorrt_models_and_unsupported_keys(self) -> None:
        import builder

        # TensorRT .engine without ONNX must be rejected.
        bad_cfg = "\n".join(
            [
                "[property]",
                "model-engine-file=/models/yolov8.engine",
                "network-mode=2",
            ]
        )
        audit = builder.validate_nvinfer_config(bad_cfg)
        self.assertFalse(audit["valid"])
        self.assertTrue(any("engine" in e.lower() or "onnx" in e.lower() for e in audit["errors"]))

        # Rejected keys from CONFIG-KEY-AUDIT.md and network-mode=3 (BEST).
        trt_keys_cfg = "\n".join(
            [
                "[property]",
                "onnx-file=/models/yolov8.onnx",
                "layer-device-precision=conv1:fp16",
                "tlt-encoded-model=/models/model.etlt",
                "network-mode=3",
            ]
        )
        audit2 = builder.validate_nvinfer_config(trt_keys_cfg)
        self.assertFalse(audit2["valid"])
        joined = " ".join(audit2["errors"])
        self.assertIn("layer-device-precision", joined)
        self.assertIn("tlt-encoded-model", joined)
        self.assertIn("network-mode", joined)

    def test_empty_layer_device_precision_is_accepted_per_audit(self) -> None:
        import builder

        cfg = "\n".join(
            [
                "[property]",
                "onnx-file=/models/model.onnx",
                "layer-device-precision=",
                "network-mode=0",
                "cluster-mode=2",
            ]
        )
        audit = builder.validate_nvinfer_config(cfg)
        self.assertTrue(audit["valid"], audit)

    def test_prepare_model_repository_blocks_path_traversal(self) -> None:
        import builder

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            repo = tmp_path / "repo"
            onnx = tmp_path / "det.onnx"
            onnx.write_bytes(b"ONNX_BYTES")

            staged = builder.prepare_model_repository(
                model_repo=repo,
                model_name="det_v1",
                onnx_file=onnx,
                labels=["person", "vehicle"],
            )
            self.assertTrue(Path(staged["model_dir"]).exists())
            self.assertTrue(Path(staged["onnx_path"]).exists())
            self.assertTrue(Path(staged["labels_path"]).exists())

            with self.assertRaises(ValueError):
                builder.prepare_model_repository(
                    model_repo=repo,
                    model_name="../../escape",
                    onnx_file=onnx,
                )

    def test_cli_build_and_validate_commands(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            onnx = tmp_path / "m.onnx"
            labels = tmp_path / "labels.txt"
            onnx.write_bytes(b"ONNX")
            labels.write_text("cat\ndog\n", encoding="utf-8")
            spec_file = tmp_path / "spec.json"
            out_dir = tmp_path / "bundle"
            spec_file.write_text(
                json.dumps(_sample_spec(str(tmp_path / "repo"), str(onnx), str(labels))),
                encoding="utf-8",
            )

            r_build = subprocess.run(
                [
                    sys.executable,
                    str(CLI),
                    "build",
                    "--spec",
                    str(spec_file),
                    "--output",
                    str(out_dir),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_build.returncode, 0, r_build.stderr)
            built = json.loads(r_build.stdout)

            r_val = subprocess.run(
                [sys.executable, str(CLI), "validate-config", "--config", built["nvinfer_config"]],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_val.returncode, 0, r_val.stderr)
            self.assertTrue(json.loads(r_val.stdout)["valid"])


if __name__ == "__main__":
    unittest.main()
