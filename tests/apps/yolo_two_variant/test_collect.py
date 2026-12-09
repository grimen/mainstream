"""Drive the shipped KITTI collector. Assertions use the fixture inputs."""

from __future__ import annotations

import hashlib
import json
import pathlib
import subprocess
import sys
import tempfile
import time
import unittest

COLLECT = pathlib.Path(__file__).with_name("collect.py")
REPO = pathlib.Path(__file__).resolve().parents[3]


def run(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(COLLECT), *args],
        text=True,
        capture_output=True,
        check=False,
    )


def kitti_line(label: str, left: float, top: float, right: float, bottom: float, conf: float = 0.9) -> str:
    return (
        f"{label} 0.0 0 0.0 {left} {top} {right} {bottom} "
        f"0.0 0.0 0.0 0.0 0.0 0.0 0.0 {conf}\n"
    )


def write_frame(directory: pathlib.Path, source: int, frame: int, body: str, app: int = 0) -> None:
    directory.mkdir(parents=True, exist_ok=True)
    (directory / f"{app:02d}_{source:03d}_{frame:06d}.txt").write_text(body, encoding="utf-8")


def sha256(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


class CollectContract(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.tmp.name)
        self.model = self.root / "yolov3-10.onnx"
        self.clip = self.root / "sample_720p.mp4"
        self.config = self.root / "config.txt"
        self.binary = self.root / "deepstream-app"
        blob = b"pinned-yolov3-bytes"
        self.model.write_bytes(blob)
        self.clip.write_bytes(b"pinned-clip")
        self.config.write_text("config\n", encoding="utf-8")
        self.binary.write_bytes(b"#!/bin/sh\n")
        self.model_sha = sha256(self.model)
        self.clip_sha = sha256(self.clip)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def capture(self, name: str, kitti: pathlib.Path, variant: str, nonce: str, **overrides: str) -> pathlib.Path:
        out = self.root / f"{name}.json"
        component = {"nvinfer": "custom-parser", "nvinferserver": "custom-processor"}[variant]
        args = {
            "--kitti-dir": str(kitti),
            "--variant": variant,
            "--component": component,
            "--backend": "migraphx" if variant == "nvinfer" else "triton",
            "--nonce": nonce,
            "--model": str(self.model),
            "--model-sha256": self.model_sha,
            "--clip": str(self.clip),
            "--clip-sha256": self.clip_sha,
            "--config": str(self.config),
            "--binary": str(self.binary),
            "--device": "AMD Radeon RX 7900 XT pci 0000:03:00.0 gfx1100 HIP 0",
            "--caps": "video/x-raw(memory:NVMM), format=(string)NV12",
            "--bus": "eos",
            "--exit-code": "0",
            "--started-ns": "0",
            "--output": str(out),
        }
        for key, value in overrides.items():
            args[key] = value
        flat: list[str] = ["capture"]
        for key, value in args.items():
            flat.extend([key, value])
        done = run(*flat)
        self.assertEqual(done.returncode, 0, done.stderr)
        return out

    def test_accepted_pair_at_iou_one(self):
        left = self.root / "kitti-nvinfer"
        right = self.root / "kitti-triton"
        body = kitti_line("car", 0, 0, 10, 10)
        write_frame(left, 0, 0, body)
        write_frame(right, 0, 0, body)
        a = self.capture("nvinfer", left, "nvinfer", "run-a")
        b = self.capture("nvinferserver", right, "nvinferserver", "run-b")
        evidence = json.loads(a.read_text(encoding="utf-8"))
        det = evidence["frames"][0]["detections"][0]
        self.assertEqual(det["class"], "car")
        self.assertEqual(det["width"], 10)
        self.assertEqual(det["height"], 10)
        out = self.root / "pair.json"
        done = run("pair", "--left", str(a), "--right", str(b), "--output", str(out))
        self.assertEqual(done.returncode, 0, done.stderr)
        report = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(len(report["matches"]), 1)
        self.assertEqual(report["matches"][0]["iou"], 1.0)
        self.assertEqual(report["matches"][0]["class"], "car")
        self.assertFalse(any(report["unmatched"].values()))

    def test_nvinfer_class_id_pairs_with_coco_name(self):
        left = self.root / "id-nvinfer"
        right = self.root / "id-triton"
        write_frame(left, 0, 0, kitti_line("0", 10, 20, 30, 40) + kitti_line("2", 1, 2, 3, 6))
        write_frame(right, 0, 0, kitti_line("person", 10, 20, 30, 40) + kitti_line("car", 1, 2, 3, 6))
        a = self.capture("id-nvinfer", left, "nvinfer", "id-a")
        b = self.capture("id-server", right, "nvinferserver", "id-b")
        evidence = json.loads(a.read_text(encoding="utf-8"))
        classes = [det["class"] for det in evidence["frames"][0]["detections"]]
        self.assertEqual(classes, ["person", "car"])
        out = self.root / "id-pair.json"
        done = run("pair", "--left", str(a), "--right", str(b), "--output", str(out))
        self.assertEqual(done.returncode, 0, done.stderr)
        report = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(len(report["matches"]), 2)

    def test_shifted_box_below_iou_threshold_is_unmatched(self):
        left = self.root / "shift-a"
        right = self.root / "shift-b"
        write_frame(left, 0, 0, kitti_line("car", 0, 0, 10, 10))
        write_frame(right, 0, 0, kitti_line("car", 6, 0, 16, 10))
        a = self.capture("shift-nvinfer", left, "nvinfer", "shift-a")
        b = self.capture("shift-server", right, "nvinferserver", "shift-b")
        out = self.root / "shift-pair.json"
        done = run("pair", "--left", str(a), "--right", str(b), "--output", str(out))
        self.assertEqual(done.returncode, 1, done.stderr)
        self.assertIn("UNMATCHED", done.stderr)
        report = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(report["matches"], [])
        self.assertEqual(sum(len(v) for v in report["unmatched"].values()), 2)

    def test_class_mismatch_is_not_a_pair(self):
        left = self.root / "class-a"
        right = self.root / "class-b"
        write_frame(left, 0, 0, kitti_line("car", 0, 0, 10, 10))
        write_frame(right, 0, 0, kitti_line("truck", 0, 0, 10, 10))
        a = self.capture("class-nvinfer", left, "nvinfer", "class-a")
        b = self.capture("class-server", right, "nvinferserver", "class-b")
        out = self.root / "class-pair.json"
        done = run("pair", "--left", str(a), "--right", str(b), "--output", str(out))
        self.assertEqual(done.returncode, 1)
        report = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(report["matches"], [])

    def test_one_detection_matches_only_one_partner(self):
        left = self.root / "dup-a"
        right = self.root / "dup-b"
        write_frame(left, 0, 0, kitti_line("car", 0, 0, 10, 10))
        write_frame(
            right,
            0,
            0,
            kitti_line("car", 0, 0, 10, 10) + kitti_line("car", 1, 1, 11, 11),
        )
        a = self.capture("dup-nvinfer", left, "nvinfer", "dup-a")
        b = self.capture("dup-server", right, "nvinferserver", "dup-b")
        out = self.root / "dup-pair.json"
        done = run("pair", "--left", str(a), "--right", str(b), "--output", str(out))
        self.assertEqual(done.returncode, 1)
        report = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(len(report["matches"]), 1)
        used = []
        for match in report["matches"]:
            used.append((report["variants"][0], match[report["variants"][0]]))
            used.append((report["variants"][1], match[report["variants"][1]]))
        self.assertEqual(len(used), len(set(used)))
        self.assertEqual(sum(len(v) for v in report["unmatched"].values()), 1)

    def test_bad_box_invalid_class_and_parse_error(self):
        bad = self.root / "bad"
        write_frame(bad, 0, 0, kitti_line("car", 10, 10, 10, 20))
        done = run(
            "capture",
            "--kitti-dir", str(bad),
            "--variant", "nvinfer",
            "--component", "custom-parser",
            "--backend", "migraphx",
            "--nonce", "bad",
            "--model", str(self.model),
            "--model-sha256", self.model_sha,
            "--clip", str(self.clip),
            "--clip-sha256", self.clip_sha,
            "--config", str(self.config),
            "--binary", str(self.binary),
            "--device", "gpu",
            "--caps", "video/x-raw(memory:NVMM)",
            "--bus", "eos",
            "--exit-code", "0",
            "--output", str(self.root / "bad.json"),
        )
        self.assertEqual(done.returncode, 1)
        self.assertIn("BAD_BOX", done.stderr)

        invalid = self.root / "invalid"
        write_frame(invalid, 0, 0, kitti_line("123bad", 0, 0, 10, 10))
        done = run(
            "capture",
            "--kitti-dir", str(invalid),
            "--variant", "nvinfer",
            "--component", "custom-parser",
            "--backend", "migraphx",
            "--nonce", "invalid",
            "--model", str(self.model),
            "--model-sha256", self.model_sha,
            "--clip", str(self.clip),
            "--clip-sha256", self.clip_sha,
            "--config", str(self.config),
            "--binary", str(self.binary),
            "--device", "gpu",
            "--caps", "video/x-raw(memory:NVMM)",
            "--bus", "eos",
            "--exit-code", "0",
            "--output", str(self.root / "invalid.json"),
        )
        self.assertEqual(done.returncode, 1)
        self.assertIn("INVALID_CLASS", done.stderr)

        short = self.root / "short"
        write_frame(short, 0, 0, "car 0 0\n")
        done = run(
            "capture",
            "--kitti-dir", str(short),
            "--variant", "nvinfer",
            "--component", "custom-parser",
            "--backend", "migraphx",
            "--nonce", "short",
            "--model", str(self.model),
            "--model-sha256", self.model_sha,
            "--clip", str(self.clip),
            "--clip-sha256", self.clip_sha,
            "--config", str(self.config),
            "--binary", str(self.binary),
            "--device", "gpu",
            "--caps", "video/x-raw(memory:NVMM)",
            "--bus", "eos",
            "--exit-code", "0",
            "--output", str(self.root / "short.json"),
        )
        self.assertEqual(done.returncode, 1)
        self.assertIn("PARSE_ERROR", done.stderr)

    def test_missing_frame_mixed_backend_stale_missing_eos_and_wrong_hash(self):
        only = self.root / "only-frame"
        write_frame(only, 0, 0, kitti_line("car", 0, 0, 4, 4))
        done = run(
            "capture",
            "--kitti-dir", str(only),
            "--variant", "nvinfer",
            "--component", "custom-parser",
            "--backend", "migraphx",
            "--nonce", "frames",
            "--model", str(self.model),
            "--model-sha256", self.model_sha,
            "--clip", str(self.clip),
            "--clip-sha256", self.clip_sha,
            "--config", str(self.config),
            "--binary", str(self.binary),
            "--device", "gpu",
            "--caps", "video/x-raw(memory:NVMM)",
            "--bus", "eos",
            "--exit-code", "0",
            "--expect-frames", "0:0,0:1",
            "--output", str(self.root / "frames.json"),
        )
        self.assertEqual(done.returncode, 1)
        self.assertIn("MISSING_FRAME", done.stderr)

        mixed = self.root / "mixed"
        write_frame(mixed, 0, 0, kitti_line("car", 0, 0, 4, 4), app=0)
        write_frame(mixed, 0, 1, kitti_line("car", 0, 0, 4, 4), app=1)
        done = run(
            "capture",
            "--kitti-dir", str(mixed),
            "--variant", "nvinfer",
            "--component", "custom-parser",
            "--backend", "migraphx",
            "--nonce", "mixed-dir",
            "--model", str(self.model),
            "--model-sha256", self.model_sha,
            "--clip", str(self.clip),
            "--clip-sha256", self.clip_sha,
            "--config", str(self.config),
            "--binary", str(self.binary),
            "--device", "gpu",
            "--caps", "video/x-raw(memory:NVMM)",
            "--bus", "eos",
            "--exit-code", "0",
            "--output", str(self.root / "mixed.json"),
        )
        self.assertEqual(done.returncode, 1)
        self.assertIn("MIXED_BACKEND", done.stderr)

        same = self.root / "same-variant"
        write_frame(same, 0, 0, kitti_line("car", 0, 0, 4, 4))
        other = self.root / "same-variant-b"
        write_frame(other, 0, 0, kitti_line("car", 0, 0, 4, 4))
        a = self.capture("same-a", same, "nvinfer", "same-a")
        b = self.capture("same-b", other, "nvinfer", "same-b")
        done = run("pair", "--left", str(a), "--right", str(b), "--output", str(self.root / "same.json"))
        self.assertEqual(done.returncode, 1)
        self.assertIn("MIXED_BACKEND", done.stderr)

        stale = self.root / "stale"
        write_frame(stale, 0, 0, kitti_line("car", 0, 0, 4, 4))
        done = run(
            "capture",
            "--kitti-dir", str(stale),
            "--variant", "nvinfer",
            "--component", "custom-parser",
            "--backend", "migraphx",
            "--nonce", "stale",
            "--model", str(self.model),
            "--model-sha256", self.model_sha,
            "--clip", str(self.clip),
            "--clip-sha256", self.clip_sha,
            "--config", str(self.config),
            "--binary", str(self.binary),
            "--device", "gpu",
            "--caps", "video/x-raw(memory:NVMM)",
            "--bus", "eos",
            "--exit-code", "0",
            "--started-ns", str(time.time_ns() + 10**15),
            "--output", str(self.root / "stale.json"),
        )
        self.assertEqual(done.returncode, 1)
        self.assertIn("STALE", done.stderr)

        no_eos = self.root / "no-eos"
        write_frame(no_eos, 0, 0, kitti_line("car", 0, 0, 4, 4))
        done = run(
            "capture",
            "--kitti-dir", str(no_eos),
            "--variant", "nvinfer",
            "--component", "custom-parser",
            "--backend", "migraphx",
            "--nonce", "no-eos",
            "--model", str(self.model),
            "--model-sha256", self.model_sha,
            "--clip", str(self.clip),
            "--clip-sha256", self.clip_sha,
            "--config", str(self.config),
            "--binary", str(self.binary),
            "--device", "gpu",
            "--caps", "video/x-raw(memory:NVMM)",
            "--bus", "none",
            "--exit-code", "0",
            "--output", str(self.root / "no-eos.json"),
        )
        self.assertEqual(done.returncode, 1)
        self.assertIn("MISSING_EOS", done.stderr)

        done = run(
            "capture",
            "--kitti-dir", str(only),
            "--variant", "nvinfer",
            "--component", "custom-parser",
            "--backend", "migraphx",
            "--nonce", "hash",
            "--model", str(self.model),
            "--model-sha256", "0" * 64,
            "--clip", str(self.clip),
            "--clip-sha256", self.clip_sha,
            "--config", str(self.config),
            "--binary", str(self.binary),
            "--device", "gpu",
            "--caps", "video/x-raw(memory:NVMM)",
            "--bus", "eos",
            "--exit-code", "0",
            "--output", str(self.root / "hash.json"),
        )
        self.assertEqual(done.returncode, 1)
        self.assertIn("MODEL_HASH", done.stderr)

    def test_prerequisites_do_not_pass_without_model_or_verifier(self):
        done = run("prerequisites", "--repo", str(self.root))
        self.assertEqual(done.returncode, 2, done.stdout + done.stderr)
        self.assertIn("MODEL_MISSING", done.stdout)
        self.assertIn("yolov3-10.onnx", done.stdout)
        self.assertIn("VERIFIER_PENDING", done.stdout)
        self.assertIn("tests/apps/triton_yolo/verify.py", done.stdout)
        self.assertIn("PREREQUISITES_UNMET", done.stdout)
        self.assertNotIn("PREREQUISITES_MET", done.stdout)

    def test_landed_model_and_verifier_meet_prerequisites(self):
        done = run("prerequisites", "--repo", str(REPO))
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("PREREQUISITES_MET", done.stdout)
        self.assertTrue((REPO / "tests/apps/triton_yolo/verify.py").is_file())
        self.assertTrue((REPO / "tests/fixtures/triton_yolo/yolov3-10.onnx").is_file())


if __name__ == "__main__":
    unittest.main()
