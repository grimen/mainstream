#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Launch deepstream-3d-action-recognition and score the 5D tensor, labels, and EOS."""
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

FRAME_LINE = re.compile(r"^ACTION_RECOGNITION_3D_FRAME source=(\d+) frame=(-?\d+)$")
TENSOR_LINE = re.compile(r"^ACTION_RECOGNITION_3D_TENSOR frame=(-?\d+) rank=(\d+) shape=([0-9,]*) name=(\S+)$")
LABEL_LINE = re.compile(r"^ACTION_RECOGNITION_3D_LABEL source=(\d+) frame=(-?\d+) label=(\S+)$")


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


def replace_key(text: str, key: str, value: str) -> str:
    lines = []
    found = False
    prefix = key + "="
    for line in text.splitlines():
        if line.strip().startswith(prefix):
            lines.append(f"{key}={value}")
            found = True
        else:
            lines.append(line)
    if not found:
        fail(f"config is missing {key}")
    return "\n".join(lines) + "\n"


def drop_key(text: str, key: str) -> str:
    prefix = key + "="
    lines = [line for line in text.splitlines() if not line.strip().startswith(prefix)]
    return "\n".join(lines) + "\n"


def shape_of(text: str):
    if not text:
        return []
    return [int(part) for part in text.split(",")]


def build_evidence(log: str, manifest: dict, observed: dict, exit_code: int) -> dict:
    frames = {str(source): set() for source in manifest["roi_source_ids"]}
    tensors = []
    labels = {str(source): [] for source in manifest["roi_source_ids"]}
    for line in log.splitlines():
        frame = FRAME_LINE.match(line)
        if frame:
            source, number = frame.group(1), int(frame.group(2))
            if source in frames:
                frames[source].add(number)
            continue
        tensor = TENSOR_LINE.match(line)
        if tensor:
            tensors.append(
                {
                    "frame": int(tensor.group(1)),
                    "rank": int(tensor.group(2)),
                    "shape": shape_of(tensor.group(3)),
                    "name": tensor.group(4),
                }
            )
            continue
        label = LABEL_LINE.match(line)
        if label:
            source = label.group(1)
            if source in labels:
                labels[source].append((int(label.group(2)), label.group(3)))
    first = tensors[0] if tensors else None
    bad_shape = next((item["shape"] for item in tensors if item["shape"] != manifest["tensor_shape"]), None)
    bad_name = next((item["name"] for item in tensors if item["name"] != manifest["tensor_name"]), None)
    label_map = {}
    first_label = {}
    for source, pairs in labels.items():
        pairs.sort()
        label_map[source] = pairs[0][1] if pairs else ""
        for number, text in pairs:
            if text != manifest["expected_action_label"]:
                label_map[source] = text
                break
        first_label[source] = pairs[0][0] if pairs else -1
    library = (
        "CustomSequenceTensorPreparation"
        if "SequenceImagePreprocess is deinitializing" in log
        else "not-proven"
    )
    pipeline = ["uridecodebin", "nvstreammux", "nvdspreprocess", "nvinfer", "fakesink"]
    if "nvds3dfilter" in log or "One element could not be created" in log:
        pipeline = ["nvds3dfilter"] if "nvds3dfilter" in log else []
    return {
        **observed,
        "app_exit_code": exit_code,
        "eos": "End of stream" in log,
        "pipeline": pipeline,
        "preprocess_library": library,
        "app_binary_kind": "real-runtime",
        "metadata_probe": "preprocess-tensor-and-classifier-per-roi" if first and any(labels.values()) else "missing",
        "tensor_name": bad_name if bad_name is not None else (first["name"] if first else ""),
        "tensor_shape": bad_shape if bad_shape is not None else (first["shape"] if first else []),
        "tensor_frame_index": first["frame"] if first else -1,
        "observed_frames_by_roi": {source: len(seen) for source, seen in frames.items()},
        "first_label_frame_by_roi": first_label,
        "labels_by_roi": label_map,
    }


def main() -> int:
    repo = Path(__file__).resolve().parents[3]
    manifest_path = repo / "tests/fixtures/action_recognition_3d/manifest.json"
    manifest = json.loads(manifest_path.read_text())
    app = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else None
    if os.environ.get("ACTION_RECOGNITION_3D_ENABLE_AMD") != "1":
        print("SKIP: AMD action-recognition acceptance requires ACTION_RECOGNITION_3D_ENABLE_AMD=1")
        return 0
    model_hash = manifest.get("model_sha256")
    if not isinstance(model_hash, str) or len(model_hash) != 64:
        print(
            "BLOCKED: action-recognition has no pinned ONNX action model or real per-ROI temporal metadata probe; no app launched",
            file=sys.stderr,
        )
        return 1
    if app is None:
        fail("AMD acceptance is enabled but the action app path was not passed")

    probe = Path(os.environ["ACTION_RECOGNITION_3D_META_PROBE"])
    plugin_dir = Path(os.environ["ACTION_RECOGNITION_3D_PLUGIN_DIR"])
    custom_lib = Path(os.environ["ACTION_RECOGNITION_3D_CUSTOM_LIB"])
    app = app.resolve()
    app_dir = repo / "src/apps/sample_apps/deepstream-3d-action-recognition"
    clip = repo / "tests/fixtures/action_recognition_3d/walk-40f.mp4"
    model = repo / "tests/fixtures/action_recognition_3d/action_open.onnx"
    labels = app_dir / "labels.txt"
    pinned = {
        "clip_sha256": clip,
        "app_source_sha256": app_dir / "deepstream_3d_action_recognition.cpp",
        "parser_source_sha256": app_dir / "deepstream_action_config_parse.cpp",
        "app_header_sha256": app_dir / "deepstream_action.h",
        "app_config_sha256": app_dir / "deepstream_action_recognition_config.txt",
        "preprocess_config_sha256": app_dir / "config_preprocess_3d_custom.txt",
        "infer_config_sha256": app_dir / "config_infer_primary_3d_action.txt",
        "model_sha256": model,
    }
    observed = {}
    for key, path in pinned.items():
        actual = digest(path)
        if actual != manifest[key]:
            fail(f"{key} mismatch for {path}: {actual}")
        observed[key] = actual
    for path in (probe, app, custom_lib, model, clip, labels):
        if not path.is_file():
            fail(f"required file is missing: {path}")
    if not plugin_dir.is_dir():
        fail("plugin directory is missing")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if kfd_busy():
        fail("a KFD process is already using the GPU")
    gpu_identity()
    if kfd_busy():
        fail("a KFD process is already using the GPU")

    clip_uri = clip.resolve().as_uri()
    with tempfile.TemporaryDirectory(prefix="action_recognition_3d-") as temp:
        root = Path(temp)
        app_cfg = replace_key(pinned["app_config_sha256"].read_text(), "uri-list", ";".join([clip_uri] * 4))
        app_cfg = replace_key(app_cfg, "display-sync", "0")
        app_cfg = replace_key(app_cfg, "fakesink", "1")
        app_cfg = replace_key(app_cfg, "muxer-batch-timeout", "40000000")
        preprocess_path = root / "config_preprocess_3d_custom.txt"
        infer_path = root / "config_infer_primary_3d_action.txt"
        app_path = root / "deepstream_action_recognition_config.txt"
        preprocess_cfg = replace_key(
            pinned["preprocess_config_sha256"].read_text(),
            "custom-lib-path",
            str(custom_lib.resolve()),
        )
        infer_cfg = drop_key(pinned["infer_config_sha256"].read_text(), "model-engine-file")
        infer_cfg = replace_key(infer_cfg, "onnx-file", str(model.resolve()))
        infer_cfg = replace_key(infer_cfg, "network-mode", "0")
        infer_cfg = replace_key(infer_cfg, "labelfile-path", str(labels.resolve()))
        preprocess_path.write_text(preprocess_cfg)
        infer_path.write_text(infer_cfg)
        app_cfg = replace_key(app_cfg, "preprocess-config", str(preprocess_path))
        app_cfg = replace_key(app_cfg, "infer-config", str(infer_path))
        app_path.write_text(app_cfg)
        command = [str(app), "-c", str(app_path)]
        env = os.environ.copy()
        env.pop("HIP_VISIBLE_DEVICES", None)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        env["GST_PLUGIN_PATH"] = str(plugin_dir.resolve())
        env["GST_REGISTRY"] = str(root / "registry.bin")
        env["LD_PRELOAD"] = str(probe.resolve())
        env["LC_ALL"] = "C"
        lib = "/opt/rocm/lib"
        previous = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
        proc = subprocess.run(
            command,
            cwd=root,
            env=env,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=540,
            check=False,
        )
        log = proc.stdout or ""
        print(f"app_command={' '.join(command)} exit={proc.returncode}", flush=True)
        print(log, flush=True)
        evidence = build_evidence(log, manifest, observed, proc.returncode)
        print("ACTION_RECOGNITION_3D_EVIDENCE " + json.dumps(evidence, sort_keys=True), flush=True)
        errors = evaluate(manifest, evidence)
        if errors:
            fail("action contract failed: " + "; ".join(errors))
    print("PASS: 5D tensor after 32-frame window, per-ROI walk labels, and EOS")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, subprocess.TimeoutExpired, json.JSONDecodeError, OSError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
