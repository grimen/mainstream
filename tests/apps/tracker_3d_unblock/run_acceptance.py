#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Launch unmodified tracker-3d and feed the fresh dump to the tracker-3d verifier.

The shipped YAML stays byte-for-byte, including outputConvexHull: 0. The
mapping is MAINSTREAM_SAMPLE_ROOT: the app and the landed tracker rewrite
/opt/nvidia/deepstream/deepstream onto the open tracker, camera, ReID, and
pose files. This process does not rewrite those inputs.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from pathlib import Path

HERE = Path(__file__).resolve().parent
VERIFIER = HERE.parent / "tracker_3d"
sys.path.insert(0, str(VERIFIER))

from provenance import map_closed, snapshot  # noqa: E402
from track_dump_oracle import verify  # noqa: E402

CAPS_RE = re.compile(r"TRACKER_3D_UNBLOCK_STREAM caps=(?P<caps>.*) memory_type=(?P<mem>\S+)")
PLUGINS = (
    "gstnvinfer.so",
    "gstnvtracker.so",
    "gstnvurisrcbin.so",
    "gstnvmultistream.so",
    "gstnvv4l2dec.so",
    "gstnvv4l2enc.so",
    "gstnvdsosd.so",
    "gstnvmultistreamtiler.so",
    "gstnvvideoconvert.so",
)


def die(message: str, code: int = 1) -> None:
    print(message, file=sys.stderr)
    raise SystemExit(code)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def kfd_pids() -> list[str]:
    result = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True, check=False)
    return re.findall(r"\d+", result.stdout + result.stderr)


def read_text(path: Path) -> str:
    return path.read_text().strip()


def first_gpu_block() -> str:
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    result = subprocess.run(
        ["/opt/rocm/bin/rocminfo"], capture_output=True, text=True, env=env, check=False
    )
    if result.returncode != 0:
        die(f"rocminfo failed: {result.stderr.strip()}", 2)
    block = ""
    first = ""
    for line in (result.stdout + "\n*******\n").splitlines():
        if "*******" in line:
            if "Device Type:" in block and "GPU" in block and not first:
                first = block
            block = ""
        else:
            block += line + "\n"
    if not first:
        die("rocminfo reported no GPU", 2)
    return first


def require_device() -> dict[str, str]:
    sysfs = Path("/sys/class/drm/renderD128/device")
    vendor = read_text(sysfs / "vendor")
    device = read_text(sysfs / "device")
    pci = os.path.basename(os.path.realpath(sysfs))
    display = read_text(Path("/sys/class/drm/renderD129/device/device"))
    gpu = first_gpu_block()
    if vendor.lower() != "0x1002" or device.lower() != "0x744c":
        die(f"renderD128 is not the 7900 XT (vendor={vendor} device={device} pci={pci})", 2)
    if display.lower() == "0x744c" or not display:
        die(f"renderD129 is not a separate display GPU (device={display})", 2)
    lowered = gpu.lower()
    if "gfx1100" not in gpu or "0x744c" not in lowered or "gfx1103" in gpu or "780m" in lowered:
        die("rocminfo first GPU is not the 7900 XT gfx1100 Chip ID 0x744c", 2)
    for line in gpu.splitlines():
        if any(token in line for token in ("Device Type:", "Name:", "Marketing Name:", "Chip ID:")):
            print(line.strip())
    print("renderD128")
    print(f"vendor {vendor}")
    print(f"device {device}")
    print(f"pci {pci}")
    print(f"display_device {display}")
    return {
        "vendor": vendor,
        "device": device,
        "driver": os.path.basename(os.path.realpath(sysfs / "driver")),
        "bus": pci,
        "display_device": display,
    }


def link(src: Path, dest: Path) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.is_symlink() or dest.exists():
        dest.unlink()
    dest.symlink_to(src)


def prepare_root(repo: Path, tracker_so: Path, parent: Path) -> Path:
    root = Path(tempfile.mkdtemp(prefix="tracker_3d_unblock-sample-", dir=str(parent)))
    sample = repo / "src/apps/reference_apps/deepstream-tracker-3d"
    models = repo / "tests/fixtures/tracker_3d/models"
    link(tracker_so, root / "lib/libnvds_nvmultiobjecttracker.so")
    link(
        sample / "configs/camInfo.yml",
        root / "sources/apps/sample_apps/deepstream-tracker-3d/configs/camInfo.yml",
    )
    tracker = root / "samples/models/Tracker"
    link(models / "resnet50_market1501.etlt", tracker / "resnet50_market1501.etlt")
    link(
        models / "resnet50_market1501.etlt_b100_gpu0_fp16.engine",
        tracker / "resnet50_market1501.etlt_b100_gpu0_fp16.engine",
    )
    link(models / "bodypose3dnet_accuracy.onnx", tracker / "bodypose3dnet_accuracy.onnx")
    link(
        models / "bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine",
        tracker / "bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine",
    )
    return root


def identities(manifest: dict, sample: Path, app: Path, root: str) -> dict[str, Path]:
    os.environ["MAINSTREAM_SAMPLE_ROOT"] = root
    config = sample / "configs/deepstream_app_source1_3d_tracking.txt"
    found: dict[str, Path] = {"app_binary": app, "observer": Path(__file__).resolve()}
    for relative in manifest["input_sha256"]:
        found[f"sample:{relative}"] = sample / relative
    config_dir = config.parent
    for key, configured in manifest["required_models"].items():
        model = Path(configured)
        found[f"model:{key}"] = map_closed(model if model.is_absolute() else config_dir / model)
    found["plugin:tracker_library"] = map_closed(Path(manifest["runtime_paths"]["tracker_library"]))
    found["camera:configured_calibration"] = map_closed(
        Path(manifest["runtime_paths"]["camera_calibration"])
    )
    return found


def clear_outputs(config_dir: Path) -> None:
    for path in config_dir.glob("track_dump_*.txt"):
        path.unlink()
    out = config_dir / "out.mp4"
    if out.exists():
        out.unlink()
    results = config_dir / "track_results"
    if results.exists():
        shutil.rmtree(results)


def summarize_dump(dump: Path) -> tuple[int, int, int]:
    records = 0
    smallest = 0
    frames_by_id: dict[str, set[str]] = {}
    for raw in dump.read_text().splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) != 16:
            die(f"track dump line has {len(fields)} fields")
        points = len(fields[15].split("|")) // 2
        if records == 0:
            smallest = points
            print(f"hull_example {fields[15]}")
        smallest = min(smallest, points)
        frames_by_id.setdefault(fields[1], set()).add(fields[0])
        records += 1
    longest = max((len(frames) for frames in frames_by_id.values()), default=0)
    return records, smallest, longest


def keep_artifacts(dump: Path, provenance: Path) -> None:
    destination = os.environ.get("TRACKER_3D_UNBLOCK_KEEP", "")
    if not destination:
        return
    folder = Path(destination)
    folder.mkdir(parents=True, exist_ok=True)
    shutil.copy2(dump, folder / dump.name)
    shutil.copy2(provenance, folder / provenance.name)


def launch(app: Path, config: Path, env: dict[str, str]) -> tuple[int, str, str, int, bool]:
    stdout_parts: list[str] = []
    stderr_parts: list[str] = []

    def drain(pipe, sink: list[str]) -> None:
        sink.append(pipe.read())

    proc = subprocess.Popen(
        [str(app), "-c", str(config)],
        cwd=str(config.parent),
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    assert proc.stdout is not None and proc.stderr is not None
    threads = [
        threading.Thread(target=drain, args=(proc.stdout, stdout_parts)),
        threading.Thread(target=drain, args=(proc.stderr, stderr_parts)),
    ]
    for thread in threads:
        thread.start()
    saw_kfd = False
    while proc.poll() is None:
        if str(proc.pid) in kfd_pids():
            saw_kfd = True
        time.sleep(0.2)
    for thread in threads:
        thread.join()
    stdout = stdout_parts[0] if stdout_parts else ""
    stderr = stderr_parts[0] if stderr_parts else ""
    return proc.returncode, stdout, stderr, proc.pid, saw_kfd


def main() -> int:
    if os.environ.get("HIP_VISIBLE_DEVICES"):
        die("refusing: HIP_VISIBLE_DEVICES is set on the acceptance parent", 2)
    if len(sys.argv) != 6:
        die("usage: run_acceptance.py APP METADATA_TAP TRACKER_SO PLUGIN_DIR REPO", 2)
    app = Path(sys.argv[1]).resolve()
    tap = Path(sys.argv[2]).resolve()
    tracker_so = Path(sys.argv[3]).resolve()
    plugin_dir = Path(sys.argv[4]).resolve()
    repo = Path(sys.argv[5]).resolve()
    for path in (app, tap, tracker_so):
        if not path.is_file():
            die(f"required input is absent: {path}", 2)
    if not plugin_dir.is_dir():
        die(f"plugin directory is absent: {plugin_dir}", 2)
    for name in PLUGINS:
        if not (plugin_dir / name).is_file():
            die(f"plugin is absent: {plugin_dir / name}", 2)
    busy = kfd_pids()
    if busy:
        die(f"refusing GPU run while /dev/kfd is busy: {busy}", 2)

    device = require_device()
    sample = repo / "src/apps/reference_apps/deepstream-tracker-3d"
    config = sample / "configs/deepstream_app_source1_3d_tracking.txt"
    manifest = json.loads((repo / "tests/fixtures/tracker_3d/manifest.json").read_text())
    yaml_path = sample / "configs/config_tracker_NvDCF_accuracy_3D.yml"
    yaml_hash = sha256(yaml_path)
    pinned = manifest["input_sha256"]["configs/config_tracker_NvDCF_accuracy_3D.yml"]
    if yaml_hash != pinned:
        die(f"shipped tracker config hash {yaml_hash} != pin {pinned}")
    print(f"config_tracker_NvDCF_accuracy_3D.yml sha256={yaml_hash}")

    build_dir = plugin_dir.parent
    root = prepare_root(repo, tracker_so, build_dir)
    work = Path(tempfile.mkdtemp(prefix="tracker_3d_unblock-obs-", dir=str(build_dir)))
    status_path = work / "sv3dt.json"
    provenance_path = work / "provenance.json"
    config_dir = config.parent
    try:
        mapped = identities(manifest, sample, app, str(root))
        for label, path in mapped.items():
            if not path.is_file():
                die(f"mapped identity missing: {label} {path}")
            snap = snapshot(path)
            print(f"bind {label} path={snap['path']} sha256={snap['sha256']}")

        clear_outputs(config_dir)
        env = os.environ.copy()
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_PLUGIN_PATH"] = str(plugin_dir) + (
            ":" + env["GST_PLUGIN_PATH"] if env.get("GST_PLUGIN_PATH") else ""
        )
        env["LD_LIBRARY_PATH"] = "/opt/rocm/lib" + (
            ":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else ""
        )
        env["MAINSTREAM_SAMPLE_ROOT"] = str(root)
        env["LD_PRELOAD"] = str(tap) + (":" + env["LD_PRELOAD"] if env.get("LD_PRELOAD") else "")
        env["TRACKER_3D_SV3DT_STATUS"] = str(status_path)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        command = [str(app), "-c", str(config)]
        print("command " + " ".join(command))
        print(f"cwd {config_dir}")
        print("HIP_VISIBLE_DEVICES=0")

        start_ns = time.time_ns()
        returncode, stdout, stderr, pid, saw_kfd = launch(app, config, env)
        end_ns = time.time_ns()
        sys.stdout.write(stdout)
        sys.stderr.write(stderr)
        if not saw_kfd:
            die(f"deepstream-app pid {pid} never opened /dev/kfd")
        print(f"kfd_pid {pid}")
        if returncode != 0:
            die(f"deepstream-app exited {returncode}")
        combined = stdout + "\n" + stderr
        for banned in (
            "trying ORT",
            "ORT session",
            "libonnxruntime",
            "CPUExecutionProvider",
            "ERROR from element",
            "ASSERT(",
            "sv3dt: pose ONNX compile failed",
            "sv3dt: ReID model compile failed",
            "sv3dt: camera model unavailable",
        ):
            if banned in combined:
                die(f"tracker-3d log contains {banned}")
        if "Received EOS" not in combined:
            die("deepstream-app did not report EOS")
        caps = CAPS_RE.search(combined)
        if not caps or not caps.group("caps") or not caps.group("mem"):
            die("observer did not see tracker caps")
        if not status_path.is_file():
            die("tracker did not reach DeInit")
        print("sv3dt_status " + status_path.read_text().strip())
        dumps = sorted(config_dir.glob("track_dump_*.txt"))
        dump = config_dir / "track_dump_0.txt"
        if dumps != [dump]:
            die(f"expected only track_dump_0.txt, found {[path.name for path in dumps]}")
        dump_mtime = dump.stat().st_mtime_ns
        if dump_mtime < start_ns:
            die("track_dump_0.txt was not written during this run")
        if dump_mtime > end_ns:
            end_ns = dump_mtime
        records, smallest, longest = summarize_dump(dump)
        print(
            f"track_dump_0.txt records={records} min_hull_points={smallest} "
            f"longest_id_frames={longest}"
        )
        print(f"track_dump_0.txt mtime_ns={dump_mtime} start_ns={start_ns} end_ns={end_ns}")
        try:
            verify(
                dump,
                manifest["oracle"]["minimum_track_frames"],
                manifest["oracle"]["minimum_convex_hull_points"],
            )
        except AssertionError as error:
            die(f"FAIL: {error}")
        provenance = {
            "schema": "tracker-3d-observer-v1",
            "run_id": str(uuid.uuid4()),
            "start_time_ns": start_ns,
            "end_time_ns": end_ns,
            "exit_code": 0,
            "eos_observed": True,
            "device_identity": {
                "vendor": device["vendor"],
                "device": device["device"],
                "driver": device["driver"],
                "bus": device["bus"],
            },
            "caps": caps.group("caps"),
            "memory_type": caps.group("mem"),
            "argv": command,
            "cwd": str(config_dir.resolve()),
            "identities": {label: snapshot(path) for label, path in mapped.items()},
            "track_dump": snapshot(dump),
        }
        provenance_path.write_text(json.dumps(provenance))
        keep_artifacts(dump, provenance_path)
        accept = subprocess.run(
            [
                sys.executable,
                str(VERIFIER / "acceptance.py"),
                "--repository",
                str(repo),
                "--provenance",
                str(provenance_path),
                "--track-dump",
                str(dump),
                "--sample-root",
                str(sample),
                "--app-binary",
                str(app),
                "--observer",
                str(Path(__file__).resolve()),
            ],
            check=False,
            env={
                **os.environ,
                "MAINSTREAM_SAMPLE_ROOT": str(root),
                "TRACKER_3D_ENABLE_HARDWARE": "1",
            },
            text=True,
            capture_output=True,
        )
        sys.stdout.write(accept.stdout)
        sys.stderr.write(accept.stderr)
        if accept.returncode != 0:
            die(f"tracker-3d verifier exited {accept.returncode}")
        vendor = device["vendor"].lower().removeprefix("0x")
        chip = device["device"].lower().removeprefix("0x")
        print(
            "tracker_3d_unblock_amd PASS "
            f"device={vendor}:{chip} gfx1100 renderD128 "
            f"records={records} min_hull_points={smallest} longest_id_frames={longest}"
        )
        return 0
    finally:
        dump = config_dir / "track_dump_0.txt"
        if dump.is_file():
            destination = os.environ.get("TRACKER_3D_UNBLOCK_KEEP", "")
            if destination:
                folder = Path(destination)
                folder.mkdir(parents=True, exist_ok=True)
                shutil.copy2(dump, folder / dump.name)
                if provenance_path.is_file():
                    shutil.copy2(provenance_path, folder / provenance_path.name)
        clear_outputs(config_dir)
        shutil.rmtree(root, ignore_errors=True)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
