"""Fail-closed launch gate for the unmodified TritonBackendEnsemble app."""

import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

from validate_trace import validate_capture


def main():
    if "1" not in (
        os.environ.get("TRITON_ENSEMBLE_ENABLE_GPU"),
        os.environ.get("MAINSTREAM_REQUIRE_AMD"),
    ):
        print("SKIP: AMD/Triton/model acceptance not enabled on CPU")
        return 77

    root = Path(__file__).resolve().parents[3]
    sample = root / "src/apps/sample_apps/TritonBackendEnsemble"
    manifest = json.loads((root / "tests/fixtures/triton_ensemble/manifest.json").read_text())
    for relative, expected in manifest["source_config_sha256"].items():
        path = sample / (
            "triton_model_repo/" + relative if relative.endswith(".pbtxt") else relative
        )
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"unmodified source config hash mismatch: {relative}")

    for relative, expected in manifest["source_impl_sha256"].items():
        path = sample / relative
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"unmodified source implementation hash mismatch: {relative}")

    # Every required external artifact must be pinned and verified before launch.
    artifacts = {
        "required_media_sha256": "TRITON_ENSEMBLE_MEDIA",
        "required_primary_model_sha256": "TRITON_ENSEMBLE_PRIMARY_MODEL",
        "required_vehicle_make_model_sha256": "TRITON_ENSEMBLE_VEHICLE_MAKE_MODEL",
        "required_vehicle_type_model_sha256": "TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL",
        "required_backend_so_sha256": "TRITON_ENSEMBLE_BACKEND_SO",
        "required_processor_so_sha256": "TRITON_ENSEMBLE_PROCESSOR_SO",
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
    if manifest["classification_score_tolerance"] is None:
        raise RuntimeError("classification score tolerance unpinned")

    app = os.environ.get("TRITON_ENSEMBLE_DEEPSTREAM_APP")
    observer = os.environ.get("TRITON_ENSEMBLE_TRACE_OBSERVER")
    trace_path = os.environ.get("TRITON_ENSEMBLE_TRACE_JSON")
    if not app or not observer or not trace_path:
        raise RuntimeError(
            "real app, joined stream/count/label observer, and trace path are required"
        )
    if not Path(app).is_file() or not Path(observer).is_file():
        raise RuntimeError("real app or trace observer absent")
    observer_hash = manifest["required_observer_sha256"]
    if not observer_hash:
        raise RuntimeError("joined trace observer hash unpinned")
    if hashlib.sha256(Path(observer).read_bytes()).hexdigest() != observer_hash:
        raise RuntimeError("joined trace observer hash mismatch")
    if Path(trace_path).exists():
        raise RuntimeError("trace output path already exists; refuse stale capture")

    # The observer must run the named app/config and produce joined output events.
    # No direct ORT invocation is allowed as an acceptance substitute.
    completed = subprocess.run(
        [
            observer,
            app,
            "-c",
            str(sample / "deepstream_app_config_triton_backend_ensemble.txt"),
            trace_path,
        ],
        cwd=sample,
        check=False,
        text=True,
        capture_output=True,
    )
    sys.stdout.write(completed.stdout or "")
    sys.stderr.write(completed.stderr or "")
    if completed.returncode:
        raise RuntimeError(f"unmodified app failed: {completed.returncode}\n{completed.stderr}")
    capture = json.loads(Path(trace_path).read_text())
    validate_capture(
        capture,
        score_tolerance=manifest["classification_score_tolerance"],
        expected_stream_ids=manifest["stream_ids"],
        min_distinct_counts=manifest["min_distinct_counts_per_stream"],
    )
    print("PASS: independent stream counts, vehicle labels, and EOS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
