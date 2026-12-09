#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""AMD acceptance for the unmodified tensor-meta sample.

There is no skip path. A missing plugin, a busy KFD, the wrong GPU, a null or
mismatched model hash, or a contract miss fails the process. Committed configs
stay unmodified. A temporary copy points onnx-file at the open stand-ins.
"""
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from check_capture import check

REQUIRED_PLUGINS = (
    "gstnvinfer.so",
    "gstnvvideoconvert.so",
    "gstnvmultistream.so",
    "gstnvmultistreamtiler.so",
    "gstnvdsosd.so",
    "gstnvv4l2dec.so",
    "gstnveglglessink.so",
)

MODELS = {
    "Primary_Detector": (
        "primary.onnx",
        "Primary_Detector_labels.txt",
        "dstensor_pgie_config.txt",
        "3;544;960",
        "1",
    ),
    "Secondary_VehicleMake": (
        "vehicle_make.onnx",
        "Secondary_VehicleMake_labels.txt",
        "dstensor_sgie1_config.txt",
        "3;64;64",
        "1",
    ),
    "Secondary_VehicleTypes": (
        "vehicle_type.onnx",
        "Secondary_VehicleTypes_labels.txt",
        "dstensor_sgie2_config.txt",
        "3;64;64",
        "1",
    ),
}


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def fail(message):
    print(message, file=sys.stderr)
    raise SystemExit(1)


def kfd_busy():
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    return any(ch.isdigit() for ch in text)


def gpu_agent_text():
    sysfs = Path("/sys/class/drm/renderD128/device")
    vendor = (sysfs / "vendor").read_text().strip()
    device = (sysfs / "device").read_text().strip()
    pci = os.path.basename(os.path.realpath(sysfs))
    rocminfo = subprocess.run(
        ["/opt/rocm/bin/rocminfo"], capture_output=True, text=True, check=False
    )
    if rocminfo.returncode != 0:
        fail(f"rocminfo exited {rocminfo.returncode}")
    chosen = None
    for block in rocminfo.stdout.split("*******"):
        if (
            "Device Type:" in block
            and "GPU" in block
            and "gfx1100" in block
            and "0x744c" in block
        ):
            chosen = block
            break
    if chosen is None or vendor.lower() != "0x1002" or device.lower() != "0x744c":
        fail(f"renderD128 is not the 7900 XT gfx1100 (vendor={vendor} device={device})")
    if "780M" in chosen or "gfx1103" in chosen:
        fail("selected rocminfo agent is the display GPU")
    lines = [
        "HIP_VISIBLE_DEVICES=0",
        "renderD128",
        f"vendor {vendor}",
        f"device {device}",
        f"pci {pci}",
        "1002:744C",
        "Device Type: GPU",
        "gfx1100",
        "Chip ID: 0x744c",
        chosen.strip(),
    ]
    return "\n".join(lines) + "\n"


def retarget(original, onnx_path, label_path, infer_dims, batch):
    lines = []
    for line in original.splitlines():
        if line.startswith(("model-engine-file=", "int8-calib-file=", "infer-dims=")):
            continue
        if line.startswith("onnx-file="):
            lines.append(f"onnx-file={onnx_path}")
        elif line.startswith("labelfile-path="):
            lines.append(f"labelfile-path={label_path}")
        elif line.startswith("network-mode="):
            lines.append("network-mode=0")
        elif line.startswith("batch-size="):
            lines.append(f"batch-size={batch}")
        else:
            lines.append(line)
    rewritten = []
    for line in lines:
        rewritten.append(line)
        if line.startswith("network-mode="):
            rewritten.append(f"infer-dims={infer_dims}")
    return "\n".join(rewritten) + "\n"


def main(binary, root, plugin_dir):
    binary, root, plugin_dir = Path(binary), Path(root), Path(plugin_dir)
    if binary.name.endswith("-cpu-stub"):
        fail("compile-only CUDA stub cannot satisfy required AMD acceptance")
    fixture = root / "tests/fixtures/infer_tensor_meta"
    manifest_path = fixture / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    for name, digest in manifest["models_sha256"].items():
        if not isinstance(digest, str) or len(digest) != 64:
            fail(f"un-pinned ONNX model: {name}")
    clip = Path(os.environ.get("INFER_TENSOR_META_CLIP", str(fixture / "retail_object_h264.mp4")))
    if not clip.is_file():
        fail("required pinned clip absent")
    if sha256(clip) != manifest["clip_sha256"]:
        fail("clip SHA-256 mismatch")
    source = root / "src/apps/sample_apps/deepstream-infer-tensor-meta-test"
    pinned = {}
    for name, (onnx_name, label_name, _config, _dims, _batch) in MODELS.items():
        path = fixture / onnx_name
        if not path.is_file():
            fail(f"required ONNX model absent: {name}")
        actual = sha256(path)
        if actual != manifest["models_sha256"][name]:
            fail(f"ONNX SHA-256 mismatch: {name}")
        labels = fixture / label_name
        if not labels.is_file():
            fail(f"required label file absent: {name}")
        pinned[name] = (path.resolve(), labels.resolve())
    for plugin in REQUIRED_PLUGINS:
        if not (plugin_dir / plugin).is_file():
            fail(f"required plugin absent: {plugin_dir / plugin}")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if os.environ.get("HIP_VISIBLE_DEVICES") not in (None, "0"):
        fail(f"HIP_VISIBLE_DEVICES must be 0, got {os.environ.get('HIP_VISIBLE_DEVICES')}")
    if kfd_busy():
        fail("a KFD process is already using the GPU")
    identity = gpu_agent_text()
    sys.stdout.write(identity)
    if kfd_busy():
        fail("a KFD process is already using the GPU")
    with tempfile.TemporaryDirectory(prefix="infer-tensor-meta-") as tmp_name:
        tmp = Path(tmp_name)
        for name, (_onnx, _label, config_name, infer_dims, batch) in MODELS.items():
            onnx_path, label_path = pinned[name]
            edited = retarget(
                (source / config_name).read_text(),
                onnx_path,
                label_path,
                infer_dims,
                batch,
            )
            (tmp / config_name).write_text(edited)
        raw = tmp / "clip.h264"
        subprocess.run(
            ["ffmpeg", "-v", "error", "-i", str(clip), "-c:v", "copy", "-an", "-f", "h264", str(raw)],
            check=True,
        )
        capture = tmp / "capture.jsonl"
        cache = plugin_dir.parent / "mxr-infer_tensor_meta"
        cache.mkdir(parents=True, exist_ok=True)
        env = os.environ.copy()
        env["INFER_TENSOR_META_CAPTURE"] = str(capture)
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_PLUGIN_PATH"] = str(plugin_dir)
        env["GST_REGISTRY"] = str(tmp / "registry.bin")
        env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        env["MAINSTREAM_MXR_CACHE"] = str(cache)
        env["PYTHONUNBUFFERED"] = "1"
        lib = "/opt/rocm/lib"
        previous = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("USE_NEW_NVSTREAMMUX", None)
        log = subprocess.run(
            [str(binary), str(raw)],
            cwd=tmp,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=540,
        )
        stdout = tmp / "stdout.txt"
        stdout.write_text(log.stdout)
        sys.stdout.write(log.stdout)
        if not log.stdout.endswith("\n"):
            sys.stdout.write("\n")
        if log.returncode or "ERROR from element" in log.stdout:
            fail(f"sample failed (exit {log.returncode}):\n{log.stdout[-4000:]}")
        check(manifest, capture, stdout)
        text = capture.read_text()
        sys.stdout.write(text)
        if text and not text.endswith("\n"):
            sys.stdout.write("\n")
        print(f"PASS: {len(text.splitlines())} metadata events; EOS")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 4:
        fail("usage: run_acceptance.py BINARY ROOT PLUGIN_DIR")
    sys.exit(main(sys.argv[1], sys.argv[2], sys.argv[3]))
