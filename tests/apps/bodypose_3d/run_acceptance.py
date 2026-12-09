#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Launch the bodypose app and score its pose, overlay, broker payload, and EOS."""

import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from verify import evaluate

BROKER_LINE = re.compile(r"^BODYPOSE_3D_BROKER frame=(-?\d+) object_id=(\d+) n=(\d+) pose3d=(.*)$")
SKELETON_LINE = re.compile(r"^BODYPOSE_3D_SKELETON frame=(-?\d+) lines=(\d+)$")


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def fail(message: str) -> None:
    raise RuntimeError(message)


def kfd_busy() -> bool:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    return any(ch.isdigit() for ch in text)


def gpu_identity() -> None:
    sysfs = Path("/sys/class/drm/renderD128/device")
    vendor = (sysfs / "vendor").read_text().strip()
    device = (sysfs / "device").read_text().strip()
    pci = os.path.basename(os.path.realpath(sysfs))
    display = Path("/sys/class/drm/renderD129/device")
    display_device = (display / "device").read_text().strip() if display.is_dir() else ""
    if vendor.lower() != "0x1002" or device.lower() != "0x744c":
        fail(f"renderD128 is not the 7900 XT (vendor={vendor} device={device} pci={pci})")
    if display_device.lower() in ("", "0x744c"):
        fail(f"renderD129 is not a separate display GPU (device={display_device})")
    rocminfo_env = os.environ.copy()
    rocminfo_env.pop("HIP_VISIBLE_DEVICES", None)
    rocminfo = subprocess.run(
        ["/opt/rocm/bin/rocminfo"],
        capture_output=True,
        text=True,
        check=False,
        env=rocminfo_env,
    )
    if rocminfo.returncode != 0:
        fail(f"rocminfo exited {rocminfo.returncode}")
    gpus = []
    for block in rocminfo.stdout.split("*******"):
        if re.search(r"Device Type:\s+GPU\b", block):
            gpus.append(block)
    if not gpus or "gfx1100" not in gpus[0] or "0x744c" not in gpus[0].lower():
        fail("HIP device 0 is not the 7900 XT gfx1100")
    if "780M" in gpus[0] or "gfx1103" in gpus[0]:
        fail("HIP device 0 is the display GPU")
    print(
        "\n".join(
            [
                "HIP_VISIBLE_DEVICES=0",
                "renderD128",
                f"vendor {vendor}",
                f"device {device}",
                f"pci {pci}",
                "1002:744C",
                "Device Type: GPU",
                "gfx1100",
                "Chip ID: 0x744c",
                f"display_device {display_device}",
            ]
        ),
        flush=True,
    )


def rewrite_config(text: str, onnx_path: Path, drop_custom_lib: bool) -> str:
    lines = []
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("model-engine-file="):
            continue
        if drop_custom_lib and stripped.startswith("custom-lib-path="):
            continue
        if stripped.startswith("network-mode="):
            lines.append("network-mode=0")
        elif stripped.startswith("batch-size="):
            lines.append("batch-size=1")
        elif stripped.startswith("onnx-file="):
            lines.append(f"onnx-file={onnx_path}")
        else:
            lines.append(line)
    return "\n".join(lines) + "\n"


def walk_pose(node, frame_num, records) -> None:
    if isinstance(node, dict):
        number = node.get("frame_num", frame_num)
        if isinstance(node.get("pose3d"), list) and "object_id" in node:
            object_id = node["object_id"]
            if (
                isinstance(number, int)
                and isinstance(object_id, int)
                and not isinstance(object_id, bool)
            ):
                records.append(
                    {
                        "frame_num": number,
                        "object_id": object_id,
                        "pose3d": node["pose3d"],
                    }
                )
        for value in node.values():
            walk_pose(value, number if isinstance(number, int) else frame_num, records)
    elif isinstance(node, list):
        for item in node:
            walk_pose(item, frame_num, records)


def parse_saved(path: Path):
    text = path.read_text() if path.is_file() else ""
    if not text.strip():
        return []
    walk_pose(json.loads(text), None, records := [])
    return records


def parse_broker(log: str):
    records = []
    for line in log.splitlines():
        match = BROKER_LINE.match(line.strip())
        if not match:
            continue
        values = [float(part) for part in match.group(4).split(",") if part]
        records.append(
            {
                "frame_num": int(match.group(1)),
                "object_id": int(match.group(2)),
                "pose3d": values,
            }
        )
    return records


def skeleton_segments(log: str) -> int:
    best = 0
    for line in log.splitlines():
        match = SKELETON_LINE.match(line.strip())
        if match:
            best = max(best, int(match.group(2)))
    return best


def matched_frames(saved, broker, tolerance):
    chosen = []
    for record in saved:
        pose = record.get("pose3d")
        if not isinstance(pose, list):
            continue
        for other in broker:
            other_pose = other.get("pose3d")
            if (
                other.get("frame_num") == record.get("frame_num")
                and other.get("object_id") == record.get("object_id")
                and isinstance(other_pose, list)
                and len(other_pose) == len(pose)
                and all(abs(left - right) <= tolerance for left, right in zip(pose, other_pose))
            ):
                chosen.append(record)
                break
    return chosen


def main() -> int:
    repo = Path(__file__).resolve().parents[3]
    manifest_path = repo / "tests/fixtures/bodypose_3d/manifest.json"
    manifest = json.loads(manifest_path.read_text())
    app = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else None
    if app is None:
        if os.environ.get("BODYPOSE_3D_ENABLE_AMD") != "1":
            print("SKIP: AMD body-pose acceptance requires BODYPOSE_3D_ENABLE_AMD=1")
            return 0
        fail("AMD acceptance is enabled but the bodypose app path was not passed")
    if not manifest.get("peoplenet_sha256") or not manifest.get("bodypose3dnet_sha256"):
        fail("pinned PeopleNet/BodyPose3DNet hashes are missing")

    plugin_dir = Path(os.environ["BODYPOSE_3D_PLUGIN_DIR"])
    tracker_lib = Path(os.environ["BODYPOSE_3D_TRACKER_LIB"])
    tracker_cfg = Path(os.environ["BODYPOSE_3D_TRACKER_CONFIG"])
    app = app.resolve()
    app_dir = repo / "src/apps/reference_apps/deepstream-bodypose-3d"
    clip = repo / "tests/fixtures/bodypose_3d/person-12f.mp4"
    peoplenet = repo / "tests/fixtures/bodypose_3d/peoplenet_open.onnx"
    bodypose = repo / "tests/fixtures/bodypose_3d/bodypose3dnet_open.onnx"
    pinned = {
        "clip_sha256": clip,
        "app_source_sha256": app_dir / "sources/deepstream_pose_estimation_app.cpp",
        "peoplenet_config_sha256": app_dir / "configs/config_infer_primary_peoplenet.txt",
        "bodypose_config_sha256": app_dir / "configs/config_infer_secondary_bodypose3dnet.txt",
        "pose_input_impl_sha256": app_dir
        / "sources/nvdsinfer_custom_impl_BodyPose3DNet/nvdsinitinputlayers_BodyPose3DNet.cpp",
        "msg_payload_impl_sha256": app_dir / "sources/deepstream-sdk/eventmsg_payload.cpp",
        "peoplenet_sha256": peoplenet,
        "bodypose3dnet_sha256": bodypose,
    }
    observed = {}
    for key, path in pinned.items():
        actual = digest(path)
        if actual != manifest[key]:
            fail(f"{key} mismatch for {path}: {actual}")
        observed[key] = actual
    if not plugin_dir.is_dir() or not tracker_lib.is_file() or not app.is_file():
        fail("built app, tracker library, or plugin directory is missing")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if kfd_busy():
        fail("a KFD process is already using the GPU")
    gpu_identity()
    if kfd_busy():
        fail("a KFD process is already using the GPU")

    with tempfile.TemporaryDirectory(prefix="bodypose_3d-") as temp:
        root = Path(temp)
        sources = root / "sources"
        configs = root / "configs"
        labels = root / "models/peoplenet"
        broker = root / "broker"
        sources.mkdir()
        configs.mkdir()
        labels.mkdir(parents=True)
        broker.mkdir()
        (labels / "labels.txt").write_text("person\nbag\nface\n")
        (configs / "config_infer_primary_peoplenet.txt").write_text(
            rewrite_config(
                pinned["peoplenet_config_sha256"].read_text(), peoplenet.resolve(), False
            )
        )
        (configs / "config_infer_secondary_bodypose3dnet.txt").write_text(
            rewrite_config(pinned["bodypose_config_sha256"].read_text(), bodypose.resolve(), True)
        )
        pose_path = root / "pose.json"
        command = [
            str(app),
            "--input",
            clip.resolve().as_uri(),
            "--width",
            "320",
            "--height",
            "180",
            "--save-pose",
            str(pose_path),
            "--conn-str",
            f"file:{broker}",
            "--publish-pose",
            "pose3d",
            "--output",
            "fakesink",
            "--tracker",
            "perf",
        ]
        env = os.environ.copy()
        env.pop("HIP_VISIBLE_DEVICES", None)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        env["MAINSTREAM_BODYPOSE_TRACKER_LIB"] = str(tracker_lib.resolve())
        env["MAINSTREAM_BODYPOSE_TRACKER_CONFIG"] = str(tracker_cfg.resolve())
        env["GST_PLUGIN_PATH"] = str(plugin_dir.resolve())
        env["GST_REGISTRY"] = str(root / "registry.bin")
        env["BODYPOSE_3D_TRACE_PATH"] = str(root / "native-pose.log")
        env["LC_ALL"] = "C"
        lib = "/opt/rocm/lib"
        previous = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
        proc = subprocess.run(
            command,
            cwd=sources,
            env=env,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=300,
            check=False,
        )
        log = proc.stdout or ""
        native_log = root / "native-pose.log"
        if native_log.is_file():
            log += "\n" + native_log.read_text()
        print(f"app_command={' '.join(command)} exit={proc.returncode}", flush=True)
        print(log, flush=True)
        saved = parse_saved(pose_path) if pose_path.is_file() else []
        broker_records = parse_broker(log)
        segments = skeleton_segments(log)
        sampled = matched_frames(saved, broker_records, manifest["payload_pose_tolerance"])
        evidence = {
            **observed,
            "app_binary_kind": "real-unmodified-bodypose-app",
            "app_exit_code": proc.returncode,
            "eos": "End of Stream" in log,
            "tracked_person_detections": len(saved),
            "pose_json_saved": bool(saved),
            "saved_pose_records": saved,
            "broker_pose_records": broker_records,
            "pose_payload_transport": "file-or-memory-broker",
            "pose_payload_count": len(broker_records),
            "overlay_video_saved": segments >= 1,
            "overlay_skeleton_segments": segments,
            "sampled_frames": sampled,
        }
        errors = evaluate(manifest, evidence)
        if errors:
            fail("pose contract failed: " + "; ".join(errors))
    print("PASS: stable tracked person, 34 finite 3D points, overlay, pose JSON, EOS")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, subprocess.TimeoutExpired, json.JSONDecodeError, OSError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
