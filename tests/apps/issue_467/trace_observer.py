#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Launch the unmodified tracker-3d app and record a fresh EOS provenance."""

from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
import sys
import time
import uuid
from pathlib import Path

from provenance import map_closed, snapshot

CAPS_RE = re.compile(r"ISSUE467_STREAM caps=(?P<caps>.*) memory_type=(?P<mem>\S+)")


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require_pin(manifest: dict, key: str, path: Path) -> None:
    expected = manifest.get(key)
    if not isinstance(expected, str) or len(expected) != 64:
        raise SystemExit(f"missing pin {key}")
    actual = sha256(path)
    if actual != expected:
        raise SystemExit(f"pin mismatch {key}: {actual}")


def device_identity() -> dict[str, str]:
    sysfs = Path("/sys/class/drm/renderD128/device")
    return {
        "vendor": (sysfs / "vendor").read_text().strip(),
        "device": (sysfs / "device").read_text().strip(),
        "driver": os.path.basename(os.path.realpath(sysfs / "driver")),
        "bus": os.path.basename(os.path.realpath(sysfs)),
    }


def identities(manifest: dict, sample_root: Path, app: Path, observer: Path) -> dict[str, Path]:
    config = sample_root / "configs/deepstream_app_source1_3d_tracking.txt"
    found = {
        "app_binary": app,
        "observer": observer,
    }
    for relative in manifest["input_sha256"]:
        found[f"sample:{relative}"] = sample_root / relative
    config_dir = config.parent
    for key, configured in manifest["required_models"].items():
        model = Path(configured)
        found[f"model:{key}"] = map_closed(model if model.is_absolute() else config_dir / model)
    found["plugin:tracker_library"] = map_closed(Path(manifest["runtime_paths"]["tracker_library"]))
    found["camera:configured_calibration"] = map_closed(
        Path(manifest["runtime_paths"]["camera_calibration"])
    )
    return found


def main() -> int:
    if len(sys.argv) != 5:
        raise SystemExit("usage: trace_observer.py app config sample-root metadata-tap")
    app = Path(sys.argv[1]).resolve()
    config = Path(sys.argv[2]).resolve()
    sample_root = Path(sys.argv[3]).resolve()
    tap = Path(sys.argv[4]).resolve()
    here = Path(__file__).resolve().parent
    repo = here.parents[2]
    manifest = json.loads((repo / "tests/fixtures/issue_467/manifest.json").read_text())
    require_pin(manifest, "required_observer_sha256", Path(__file__).resolve())
    require_pin(manifest, "required_peoplenet_onnx_sha256", sample_root / "models/PeopleNet/resnet34_peoplenet.onnx")
    require_pin(
        manifest,
        "required_peoplenet_engine_sha256",
        sample_root / "models/PeopleNet/resnet34_peoplenet.onnx_b1_gpu0_fp16.engine",
    )
    require_pin(manifest, "required_peoplenet_labels_sha256", sample_root / "models/PeopleNet/labels.txt")
    mapped = identities(manifest, sample_root, app, Path(__file__).resolve())
    require_pin(manifest, "required_tracker_so_sha256", mapped["plugin:tracker_library"])
    require_pin(manifest, "required_reid_sha256", mapped["model:reid_tlt"])
    require_pin(manifest, "required_reid_engine_sha256", mapped["model:reid_engine"])
    require_pin(manifest, "required_pose_sha256", mapped["model:bodypose3dnet_onnx"])
    require_pin(manifest, "required_pose_engine_sha256", mapped["model:bodypose3dnet_engine"])

    provenance_path = Path(os.environ["ISSUE467_PROVENANCE"])
    status_path = Path(os.environ["ISSUE467_SV3DT_STATUS"])
    if provenance_path.exists() or status_path.exists():
        raise SystemExit("refusing to reuse a provenance or status file")
    for path in mapped.values():
        if not path.is_file():
            raise SystemExit(f"mapped identity missing: {path}")

    env = os.environ.copy()
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["LD_PRELOAD"] = str(tap) + (":" + env["LD_PRELOAD"] if env.get("LD_PRELOAD") else "")
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    start_ns = time.time_ns()
    result = subprocess.run(
        [str(app), "-c", str(config)],
        cwd=str(config.parent),
        env=env,
        text=True,
        capture_output=True,
        check=False,
    )
    end_ns = time.time_ns()
    sys.stderr.write(result.stderr)
    sys.stderr.write(result.stdout)
    if result.returncode != 0:
        raise SystemExit(f"deepstream-app exited {result.returncode}")
    combined = result.stdout + "\n" + result.stderr
    if "Received EOS" not in combined:
        raise SystemExit("deepstream-app did not report EOS")
    caps = CAPS_RE.search(combined)
    if not caps or not caps.group("caps") or not caps.group("mem"):
        raise SystemExit("observer did not see tracker caps")
    if not status_path.is_file():
        raise SystemExit("tracker did not write an SV3DT status file")
    status = json.loads(status_path.read_text())
    if int(status.get("pose_runs", 0)) < 1 or int(status.get("reid_runs", 0)) < 1:
        raise SystemExit(f"pose/ReID graphs did not run: {status}")
    dumps = list(config.parent.glob("track_dump_*.txt"))
    if len(dumps) != 1:
        raise SystemExit(f"expected one fresh track dump, found {dumps}")
    track_dump = dumps[0]
    dump_mtime = track_dump.stat().st_mtime_ns
    if dump_mtime < start_ns:
        raise SystemExit("track dump was not written during this run")
    if dump_mtime > end_ns:
        end_ns = dump_mtime
    provenance = {
        "schema": "issue-467-observer-v1",
        "run_id": str(uuid.uuid4()),
        "start_time_ns": start_ns,
        "end_time_ns": end_ns,
        "exit_code": 0,
        "eos_observed": True,
        "device_identity": device_identity(),
        "caps": caps.group("caps"),
        "memory_type": caps.group("mem"),
        "argv": [str(app), "-c", str(config)],
        "cwd": str(config.parent.resolve()),
        "identities": {label: snapshot(path) for label, path in mapped.items()},
        "track_dump": snapshot(track_dump),
    }
    provenance_path.write_text(json.dumps(provenance))
    accept = subprocess.run(
        [
            sys.executable,
            str(here / "acceptance.py"),
            "--repository",
            str(repo),
            "--provenance",
            str(provenance_path),
            "--track-dump",
            str(track_dump),
            "--sample-root",
            str(sample_root),
            "--app-binary",
            str(app),
            "--observer",
            str(Path(__file__).resolve()),
        ],
        check=False,
        env=os.environ.copy(),
    )
    return accept.returncode


if __name__ == "__main__":
    sys.exit(main())
