"""Fail-closed launch gate for the unmodified MaskTracker app/config."""

import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

from validate_capture import validate_capture


def main():
    if os.environ.get("ISSUE466_ENABLE_GPU") != "1":
        print("SKIP: #466 AMD/SAM2/model acceptance not enabled on CPU")
        return 77

    root = Path(__file__).resolve().parents[3]
    manifest = json.loads((root / "tests/fixtures/issue_466/manifest.json").read_text())
    for relative, expected in manifest["source_sha256"].items():
        if hashlib.sha256((root / relative).read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"open source/config hash mismatch: {relative}")

    artifacts = {
        "required_clip_sha256": "ISSUE466_CLIP",
        "required_peoplenet_onnx_sha256": "ISSUE466_PEOPLENET_ONNX",
        "required_sam2_image_encoder_onnx_sha256": "ISSUE466_SAM2_IMAGE_ONNX",
        "required_sam2_memory_onnx_sha256": "ISSUE466_SAM2_MEMORY_ONNX",
        "required_sam2_mask_decoder_onnx_sha256": "ISSUE466_SAM2_DECODER_ONNX",
        "required_tracker_so_sha256": "ISSUE466_TRACKER_SO",
        "required_observer_sha256": "ISSUE466_TRACE_OBSERVER",
        "required_open_redirect_sha256": "ISSUE466_OPEN_REDIRECT",
    }
    for name, env_name in artifacts.items():
        expected = manifest[name]
        if not expected:
            raise RuntimeError(f"acceptance prerequisite unpinned: {name}")
        path = os.environ.get(env_name)
        if not path or not Path(path).is_file():
            raise RuntimeError(f"acceptance artifact absent: {env_name}")
        if hashlib.sha256(Path(path).read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"acceptance artifact hash mismatch: {env_name}")
    for name in ("clip_dimensions", "clip_fps"):
        if manifest[name] is None:
            raise RuntimeError(f"clip provenance unpinned: {name}")

    app = os.environ.get("ISSUE466_DEEPSTREAM_APP")
    observer = os.environ["ISSUE466_TRACE_OBSERVER"]
    redirect = os.environ["ISSUE466_OPEN_REDIRECT"]
    open_tracker = os.environ["ISSUE466_TRACKER_SO"]
    closed_tracker = "/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so"
    if str(Path(open_tracker).resolve()) == closed_tracker:
        raise RuntimeError("closed NVIDIA tracker path cannot be used for acceptance")
    clip = os.environ["ISSUE466_CLIP"]
    trace = os.environ.get("ISSUE466_TRACE_JSON")
    if not app or not Path(app).is_file() or not trace:
        raise RuntimeError("real deepstream-app and new joined metadata trace path required")
    if Path(trace).exists():
        raise RuntimeError("trace path already exists; refuse stale capture")

    config_dir = root / "src/apps/reference_apps/deepstream-masktracker/configs"
    result = subprocess.run(
        [
            redirect,
            observer,
            app,
            "-c",
            str(config_dir / "deepstream_app_source1.txt"),
            trace,
            open_tracker,
            str(root / "src/libs/tracker/masktracker/config_tracker_MaskTracker.yml"),
            clip,
        ],
        cwd=config_dir,
        text=True,
        capture_output=True,
        check=False,
    )
    if result.returncode:
        raise RuntimeError(f"unmodified app failed: {result.returncode}\n{result.stderr}")
    capture = json.loads(Path(trace).read_text())
    validate_capture(
        capture,
        expected_tracker_sha256=manifest["required_tracker_so_sha256"],
        expected_tracker_path=str(Path(open_tracker).resolve()),
        min_observed_frames=manifest["min_observed_frames"],
        min_id_span=manifest["min_id_span"],
        min_center_shift_px=manifest["min_center_shift_px"],
        bbox_dimension_tolerance_px=manifest["bbox_dimension_tolerance_px"],
        min_sam2_memory_updates=manifest["min_sam2_memory_updates"],
    )
    print("PASS: persistent moving IDs, in-bbox masks, SAM2 memory update, EOS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
