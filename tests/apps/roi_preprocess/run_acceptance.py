#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""AMD acceptance for unmodified deepstream-preprocess-test.

There is no skip path. A missing plugin, a busy KFD, the wrong GPU, an
unpinned model hash, or a contract miss fails the process. The committed
sample configs stay unmodified. A temporary copy points the custom preprocess
library and the ONNX file at open pieces. Tensor metadata and boxes come from
the nvdspreprocess and nvinfer evidence the plugins already write.
"""
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

REQUIRED_PLUGINS = (
    "gstnvdspreprocess.so",
    "gstnvinfer.so",
    "gstnvvideoconvert.so",
    "gstnvmultistream.so",
    "gstnvmultistreamtiler.so",
    "gstnvdsosd.so",
    "gstnvv4l2dec.so",
    "gstnveglglessink.so",
)

CUSTOM_LIB_LINE = (
    "custom-lib-path=/opt/nvidia/deepstream/deepstream/lib/gst-plugins/libcustom2d_preprocess.so"
)


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open("rb") as stream:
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
        if "Device Type:" in block and "GPU" in block and "gfx1100" in block and "0x744c" in block:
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


def write_preprocess(dest, committed, custom_lib):
    text = committed.read_text()
    if CUSTOM_LIB_LINE not in text:
        fail("committed preprocess config lost its NVIDIA custom-lib-path")
    dest.write_text(text.replace(CUSTOM_LIB_LINE, f"custom-lib-path={custom_lib}", 1))


def write_infer(dest, model):
    # Same class count, interval, unique id, cluster mode, and thresholds as
    # the committed primary config. network-mode 0 is FP32 for the host
    # MIGraphX path. input-tensor-meta is explicit; the unmodified app also
    # sets that property. NVIDIA engine, label, and calibration paths are omitted.
    dest.write_text(
        "\n".join(
            [
                "[property]",
                "gpu-id=0",
                "net-scale-factor=0.00392156862745098",
                f"onnx-file={model}",
                "batch-size=1",
                "process-mode=1",
                "model-color-format=0",
                "network-mode=0",
                "network-type=0",
                "num-detected-classes=4",
                "interval=0",
                "gie-unique-id=1",
                "input-tensor-meta=1",
                "cluster-mode=2",
                "",
                "[class-attrs-all]",
                "pre-cluster-threshold=0.2",
                "topk=20",
                "nms-iou-threshold=0.5",
                "",
            ]
        )
    )


def parse_shape(text):
    return [int(part) for part in str(text).split(";") if part != ""]


def center_inside(box, roi, tol):
    cx = box["left"] + box["width"] / 2.0
    cy = box["top"] + box["height"] / 2.0
    left, top, width, height = roi
    return (left - tol) <= cx <= (left + width + tol) and (top - tol) <= cy <= (top + height + tol)


def roi_close(got, want, tol):
    return all(abs(float(a) - float(b)) <= tol for a, b in zip(got, want))


def assemble(jsonl_path, stdout, returncode, manifest, input_sha256, model_sha256):
    prepared = []
    consumed = []
    if jsonl_path.is_file():
        for line in jsonl_path.read_text(errors="replace").splitlines():
            if not line.strip():
                continue
            row = json.loads(line)
            if row.get("kind") == "prepared":
                prepared.append(row)
            elif row.get("kind") == "consumed":
                consumed.append(row)
    prepared_by_key = {}
    for row in prepared:
        key = (row.get("source_id"), row.get("frame_num"), tuple(row.get("roi") or []))
        prepared_by_key[key] = row
    tol = manifest["box_tolerance_px"]
    inside = 0
    outside = 0
    reported = []
    for row in consumed:
        key = (row.get("source_id"), row.get("frame_num"), tuple(row.get("roi") or []))
        prep = prepared_by_key.get(key)
        source = row.get("source_id")
        manifest_rois = manifest["rois"][source] if isinstance(source, int) and 0 <= source < len(manifest["rois"]) else []
        evidence_roi = row.get("roi") or []
        boxes = row.get("boxes") or []
        if len(evidence_roi) != 4:
            outside += len(boxes)
            continue
        matched = any(roi_close(evidence_roi, roi, tol) for roi in manifest_rois)
        for box in boxes:
            # nvinfer already maps the box into frame pixels.
            frame_box = {
                "left": float(box["left"]),
                "top": float(box["top"]),
                "width": float(box["width"]),
                "height": float(box["height"]),
            }
            hit = matched and any(center_inside(frame_box, roi, tol) for roi in manifest_rois)
            if hit:
                inside += 1
            else:
                outside += 1
            if len(reported) < 8:
                reported.append(
                    {
                        "source_id": source,
                        "frame_num": row.get("frame_num"),
                        "raw": [box["left"], box["top"], box["width"], box["height"]],
                        "frame": [frame_box["left"], frame_box["top"], frame_box["width"], frame_box["height"]],
                        "roi": evidence_roi,
                        "partner": prep is not None and prep.get("slice_hash") == row.get("slice_hash"),
                    }
                )
    names = {row.get("tensor_name") for row in prepared}
    raw_shapes = sorted({str(row.get("shape")) for row in prepared})
    shapes = {tuple(parse_shape(row.get("shape"))) for row in prepared}
    tensor_name = next(iter(names)) if len(names) == 1 else ""
    tensor_shape = list(next(iter(shapes))) if len(shapes) == 1 else []
    print(f"prepared_shapes={raw_shapes} prepared_count={len(prepared)} consumed_count={len(consumed)}")
    consumed_ok = False
    if consumed and prepared:
        consumed_ok = all(
            row.get("input_tensor_meta") == 1
            and prepared_by_key.get(
                (row.get("source_id"), row.get("frame_num"), tuple(row.get("roi") or []))
            )
            is not None
            and prepared_by_key[
                (row.get("source_id"), row.get("frame_num"), tuple(row.get("roi") or []))
            ].get("slice_hash")
            == row.get("slice_hash")
            and row.get("tensor_name") == tensor_name
            for row in consumed
        )
    clean = returncode == 0 and "End of stream" in stdout and "ERROR from element" not in stdout
    return {
        "eos": clean,
        "app_exit_code": returncode,
        "tensor_meta_seen": bool(prepared) and bool(tensor_name) and bool(tensor_shape),
        "tensor_shape": tensor_shape,
        "tensor_name": tensor_name,
        "infer_input_tensor_meta": bool(consumed) and all(row.get("input_tensor_meta") == 1 for row in consumed),
        "infer_consumed_preprocess_meta": consumed_ok,
        "inside_detections": inside,
        "outside_detections": outside,
        "input_sha256": input_sha256,
        "model_sha256": model_sha256,
        "sample_boxes": reported,
    }


def main(binary, root, plugin_dir, custom_lib):
    binary, root, plugin_dir, custom_lib = Path(binary), Path(root), Path(plugin_dir), Path(custom_lib)
    manifest_path = root / "tests/fixtures/roi_preprocess/manifest.json"
    manifest = json.loads(manifest_path.read_text())
    model_hash = manifest.get("model_sha256")
    if not isinstance(model_hash, str) or len(model_hash) != 64:
        fail("BLOCKED: manifest model_sha256 is not a pinned 64-hex digest; no app launched")
    fixture = root / "tests/fixtures/roi_preprocess"
    model = fixture / "detector.onnx"
    app_dir = root / "src/apps/sample_apps/deepstream-preprocess-test"
    committed_pre = app_dir / "config_preprocess.txt"
    committed_infer = app_dir / "config_infer.txt"
    clips = [fixture / f"roi_source_{i}.mp4" for i in range(4)]
    if sha256(model) != model_hash:
        fail("model hash does not match the predeclared manifest; no app launched")
    if sha256(committed_pre) != manifest["preprocess_sha256"]:
        fail("committed preprocess config hash changed; no app launched")
    if sha256(committed_infer) != manifest["infer_sha256"]:
        fail("committed infer config hash changed; no app launched")
    for clip in clips:
        actual = sha256(clip)
        if actual != manifest["input_sha256"][clip.name]:
            fail(f"{clip.name} hash {actual} does not match the predeclared manifest; no app launched")
    if not binary.is_file():
        fail("unmodified app binary is missing; no app launched")
    if not custom_lib.is_file():
        fail("open custom preprocess library is missing; no app launched")
    for name in REQUIRED_PLUGINS:
        if not (plugin_dir / name).is_file():
            fail(f"required plugin absent: {plugin_dir / name}")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if os.environ.get("HIP_VISIBLE_DEVICES") not in (None, "0"):
        fail(f"HIP_VISIBLE_DEVICES must be 0, got {os.environ.get('HIP_VISIBLE_DEVICES')}")
    if kfd_busy():
        fail("a KFD process is already using the GPU")
    identity = gpu_agent_text()
    sys.stdout.write(identity)
    with tempfile.TemporaryDirectory(prefix="roi_preprocess-") as temp:
        work = Path(temp)
        write_preprocess(work / "config_preprocess.txt", committed_pre, custom_lib.resolve())
        write_infer(work / "config_infer.txt", model.resolve())
        evidence_path = work / "evidence.jsonl"
        evidence_path.write_text("")
        cache = plugin_dir.parent / "mxr-roi_preprocess"
        cache.mkdir(parents=True, exist_ok=True)
        env = os.environ.copy()
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_PLUGIN_PATH"] = str(plugin_dir)
        env["GST_REGISTRY"] = str(work / "registry.bin")
        env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        env["MAINSTREAM_643_EVIDENCE"] = str(evidence_path)
        env["MAINSTREAM_MXR_CACHE"] = str(cache)
        env["PYTHONUNBUFFERED"] = "1"
        lib = "/opt/rocm/lib"
        previous = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        urls = [clip.resolve().as_uri() for clip in clips]
        run = subprocess.run(
            [
                str(binary),
                str(work / "config_preprocess.txt"),
                str(work / "config_infer.txt"),
                *urls,
            ],
            cwd=work,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=480,
        )
        sys.stdout.write(run.stdout)
        if not run.stdout.endswith("\n"):
            sys.stdout.write("\n")
        evidence = assemble(
            evidence_path,
            run.stdout,
            run.returncode,
            manifest,
            {clip.name: sha256(clip) for clip in clips},
            sha256(model),
        )
        print(
            "ROI_PREPROCESS_METRICS"
            f" eos={int(evidence['eos'])}"
            f" app_exit_code={evidence['app_exit_code']}"
            f" tensor_name={evidence['tensor_name']}"
            f" tensor_shape={evidence['tensor_shape']}"
            f" infer_input_tensor_meta={int(evidence['infer_input_tensor_meta'])}"
            f" infer_consumed_preprocess_meta={int(evidence['infer_consumed_preprocess_meta'])}"
            f" inside_detections={evidence['inside_detections']}"
            f" outside_detections={evidence['outside_detections']}"
        )
        print("sample_boxes=" + json.dumps(evidence["sample_boxes"]))
        if run.returncode != 0:
            fail(f"unmodified app exited {run.returncode}")
        if "End of stream" not in run.stdout:
            fail("unmodified app did not report End of stream")
        if "ERROR from element" in run.stdout or "Decodebin did not pick nvidia decoder" in run.stdout:
            fail("unmodified app reported a pipeline error")
        evidence_path_json = work / "evidence.json"
        payload = {key: value for key, value in evidence.items() if key != "sample_boxes"}
        evidence_path_json.write_text(json.dumps(payload))
        verify = subprocess.run(
            [sys.executable, str(Path(__file__).resolve().parent / "verify.py"), str(manifest_path), str(evidence_path_json)],
            text=True,
        )
        if verify.returncode != 0:
            raise SystemExit(verify.returncode)
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 5:
        fail(
            "FAIL: real-runtime unmodified app, plugins, and custom preprocess library required before AMD launch\n"
            "usage: run_acceptance.py BINARY ROOT PLUGIN_DIR CUSTOM_LIB"
        )
    sys.exit(main(sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]))
