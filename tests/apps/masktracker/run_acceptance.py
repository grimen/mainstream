"""Fail-closed launch gate for the unmodified MaskTracker app/config."""

import hashlib
import json
import os
import sys
from pathlib import Path

from open_redirect import stage_application
from trace_observer import main as observe_native
from validate_capture import validate_capture


def main():
    if os.environ.get("MASKTRACKER_ENABLE_GPU") != "1":
        print("SKIP: AMD/SAM2/model acceptance not enabled on CPU")
        return 77

    root = Path(__file__).resolve().parents[3]
    manifest = json.loads((root / "tests/fixtures/masktracker/manifest.json").read_text())
    for relative, expected in manifest["source_sha256"].items():
        if hashlib.sha256((root / relative).read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"open source/config hash mismatch: {relative}")

    artifacts = {
        "required_clip_sha256": "MASKTRACKER_CLIP",
        "required_peoplenet_onnx_sha256": "MASKTRACKER_PEOPLENET_ONNX",
        "required_sam2_image_encoder_onnx_sha256": "MASKTRACKER_SAM2_IMAGE_ONNX",
        "required_sam2_memory_onnx_sha256": "MASKTRACKER_SAM2_MEMORY_ONNX",
        "required_sam2_mask_decoder_onnx_sha256": "MASKTRACKER_SAM2_DECODER_ONNX",
        "required_tracker_so_sha256": "MASKTRACKER_TRACKER_SO",
        "required_observer_sha256": "MASKTRACKER_TRACE_OBSERVER",
        "required_open_redirect_sha256": "MASKTRACKER_OPEN_REDIRECT",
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

    app = os.environ.get("MASKTRACKER_DEEPSTREAM_APP")
    observer = os.environ["MASKTRACKER_TRACE_OBSERVER"]
    open_tracker = os.environ["MASKTRACKER_TRACKER_SO"]
    closed_tracker = "/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so"
    if str(Path(open_tracker).resolve()) == closed_tracker:
        raise RuntimeError("closed NVIDIA tracker path cannot be used for acceptance")
    clip = os.environ["MASKTRACKER_CLIP"]
    trace = os.environ.get("MASKTRACKER_TRACE_JSON")
    if not app or not Path(app).is_file() or not trace:
        raise RuntimeError("real deepstream-app and new joined metadata trace path required")
    if Path(trace).exists():
        raise RuntimeError("trace path already exists; refuse stale capture")

    config = (
        root / "src/apps/reference_apps/deepstream-masktracker/configs/deepstream_app_source1.txt"
    )
    staged = stage_application(
        config,
        Path(open_tracker).resolve(),
        root / "src/libs/tracker/masktracker/config_tracker_MaskTracker.yml",
        Path(clip).resolve(),
    )
    if os.environ.get("MASKTRACKER_DEBUG_RAW") == "1":
        infer = staged / "configs" / "config_infer_primary.txt"
        infer.write_text(infer.read_text() + "\nraw-output-file-write=1\n")
    os.environ["MAINSTREAM_SAMPLE_ROOT"] = str(staged)
    os.environ.pop("DISPLAY", None)
    os.environ.pop("WAYLAND_DISPLAY", None)
    sys.argv = [
        observer,
        app,
        "-c",
        str(staged / "configs" / config.name),
        trace,
        open_tracker,
        str(root / "src/libs/tracker/masktracker/config_tracker_MaskTracker.yml"),
        clip,
    ]
    status_path = Path(f"{trace}.sam2")
    if status_path.exists():
        raise RuntimeError("SAM2 status path already exists; refuse stale capture")
    os.environ["MASKTRACKER_SAM2_STATUS"] = str(status_path)
    if observe_native() != 0:
        raise RuntimeError("native MaskTracker observation failed")
    capture = json.loads(Path(trace).read_text())
    validate_capture(
        capture,
        min_observed_frames=manifest["min_observed_frames"],
        min_id_span=manifest["min_id_span"],
        min_center_shift_px=manifest["min_center_shift_px"],
        bbox_dimension_tolerance_px=manifest["bbox_dimension_tolerance_px"],
        min_mask_coverage=manifest["min_mask_coverage"],
    )
    status = json.loads(status_path.read_text())
    if status.get("sam2_memory_updates", 0) < manifest["min_sam2_memory_updates"]:
        raise RuntimeError("no SAM2 memory update observed")
    if status.get("resolved_path") != str(Path(open_tracker).resolve()):
        raise RuntimeError("loaded tracker path differs from pinned open tracker")
    if status.get("sha256") != manifest["required_tracker_so_sha256"]:
        raise RuntimeError("loaded tracker hash differs from pinned open tracker")
    print("PASS: persistent moving IDs, rendered in-bbox masks, SAM2 memory update, EOS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
