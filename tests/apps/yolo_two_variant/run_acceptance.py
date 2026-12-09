#!/usr/bin/env python3
"""Run both YOLO variants and collect the KITTI files deepstream-app writes."""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path

COMPONENTS = {
    "nvinferserver": "nvdsinferserver_custom_impl_yolo",
    "nvinfer": "nvdsinfer_custom_impl_yolo",
}
COLLECT_COMPONENT = {
    "nvinferserver": "custom-processor",
    "nvinfer": "custom-parser",
}
CAPS_RE = re.compile(r"^YOLO_TWO_VARIANT_CAPS (\S+)\s*$", re.M)


def kfd_busy() -> bool:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    return any(ch.isdigit() for ch in text)


def gpu_identity() -> str:
    sysfs = Path("/sys/class/drm/renderD128/device")
    vendor = (sysfs / "vendor").read_text().strip()
    device = (sysfs / "device").read_text().strip()
    pci = os.path.basename(os.path.realpath(sysfs))
    display = Path("/sys/class/drm/renderD129/device")
    display_device = (display / "device").read_text().strip() if display.is_dir() else ""
    if vendor.lower() != "0x1002" or device.lower() != "0x744c":
        raise RuntimeError(f"renderD128 is not the 7900 XT (vendor={vendor} device={device} pci={pci})")
    if display_device.lower() in ("", "0x744c"):
        raise RuntimeError(f"renderD129 is not a separate display GPU (device={display_device})")
    rocminfo_env = os.environ.copy()
    rocminfo_env.pop("HIP_VISIBLE_DEVICES", None)
    rocminfo = subprocess.run(
        ["/opt/rocm/bin/rocminfo"], capture_output=True, text=True, check=False, env=rocminfo_env
    )
    if rocminfo.returncode != 0:
        raise RuntimeError(f"rocminfo exited {rocminfo.returncode}")
    gpus = [block for block in rocminfo.stdout.split("*******") if re.search(r"Device Type:\s+GPU\b", block)]
    if not gpus or "gfx1100" not in gpus[0] or "0x744c" not in gpus[0].lower():
        raise RuntimeError("HIP device 0 is not the 7900 XT gfx1100")
    if "780M" in gpus[0] or "gfx1103" in gpus[0]:
        raise RuntimeError("HIP device 0 is the display GPU")
    identity = f"renderD128 vendor {vendor} device {device} pci {pci} gfx1100 Chip ID 0x744c"
    print(identity, flush=True)
    return identity


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require_pins(root: Path, manifest: dict) -> None:
    sample = root / "src/apps/sample_apps/TritonOnnxYolo"
    files = {
        "clip_sha256": root / "tests/fixtures/triton_yolo/person-car-8f.mp4",
        "app_config_sha256": sample / "deepstream_app_triton_config_yolov3.txt",
        "triton_config_sha256": sample / "config_triton_inferserver_primary_yolov3_onnx_custom.txt",
        "nvinfer_config_sha256": sample / "config_nvinfer.txt",
        "triton_processor_sha256": sample
        / "nvdsinferserver_custom_impl_yolo/nvdsinferserver_custom_process_yolo.cpp",
        "nvinfer_parser_sha256": sample / "nvdsinfer_custom_impl_yolo/nvdsinfer_custom_impl_yolo.cpp",
        "triton_model_config_sha256": sample / "triton_model_repo/yolov3-10_onnx/config.pbtxt",
    }
    for key, path in files.items():
        if sha256(path) != manifest[key]:
            raise RuntimeError(f"{key} mismatch for {path}")
    model = Path(os.environ["YOLO_TWO_VARIANT_MODEL"])
    if sha256(model) != manifest["model_sha256"]:
        raise RuntimeError("pinned yolov3-10.onnx hash mismatch")


def stage_runtime(sample: Path) -> None:
    model = sample / "triton_model_repo/yolov3-10_onnx/1/yolov3-10.onnx"
    model.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(os.environ["YOLO_TWO_VARIANT_MODEL"], model)
    shutil.copyfile(
        os.environ["YOLO_TWO_VARIANT_PARSER_SO"],
        sample / "nvdsinfer_custom_impl_yolo/libnvdsinfer_custom_impl_yolo.so",
    )
    shutil.copyfile(
        os.environ["YOLO_TWO_VARIANT_PROCESSOR_SO"],
        sample / "nvdsinferserver_custom_impl_yolo/libnvdstriton_custom_impl_yolo.so",
    )


def launch(sample: Path, config_name: str) -> tuple[int, str, str]:
    if kfd_busy():
        raise RuntimeError("/dev/kfd is busy before YOLO KITTI acceptance")
    identity = gpu_identity()
    if kfd_busy():
        raise RuntimeError("/dev/kfd stayed busy after rocminfo")
    with tempfile.TemporaryDirectory(prefix="yolo_two_variant-") as temporary:
        root = Path(temporary) / "sample-root"
        media = root / "samples" / "streams" / "sample_720p.mp4"
        media.parent.mkdir(parents=True)
        media.symlink_to(Path(os.environ["YOLO_TWO_VARIANT_MEDIA"]).resolve())
        env = os.environ.copy()
        env.pop("HIP_VISIBLE_DEVICES", None)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["MAINSTREAM_SAMPLE_ROOT"] = str(root)
        env["GST_REGISTRY"] = str(Path(temporary) / "registry.bin")
        env["GST_PLUGIN_PATH"] = os.environ["YOLO_TWO_VARIANT_PLUGIN_DIR"]
        env["LD_LIBRARY_PATH"] = "/opt/rocm/lib:" + env.get("LD_LIBRARY_PATH", "")
        env["LC_ALL"] = "C"
        app = os.environ["YOLO_TWO_VARIANT_DEEPSTREAM_APP"]
        completed = subprocess.run(
            ["timeout", "-k", "20", "540", app, "-c", config_name],
            cwd=sample,
            env=env,
            capture_output=True,
            text=True,
            check=False,
        )
    sys.stdout.write(completed.stdout or "")
    sys.stderr.write(completed.stderr or "")
    return completed.returncode, (completed.stdout or "") + (completed.stderr or ""), identity


def app_config(sample: Path, variant: str, kitti_dir: Path) -> tuple[Path, str]:
    shipped_name = "deepstream_app_triton_config_yolov3.txt"
    text = (sample / shipped_name).read_text()
    if "plugin-type=1" not in text or "gie-kitti-output-dir=streamscl" not in text:
        raise RuntimeError("shipped app config is missing plugin-type=1 or the KITTI directory")
    text = text.replace("gie-kitti-output-dir=streamscl", f"gie-kitti-output-dir={kitti_dir}", 1)
    if variant == "nvinfer":
        text = text.replace("plugin-type=1", "plugin-type=0", 1)
        text = text.replace(
            "config-file=config_triton_inferserver_primary_yolov3_onnx_custom.txt",
            "config-file=config_nvinfer.txt",
            1,
        )
    path = sample / f"yolo_two_variant-{variant}-app.txt"
    path.write_text(text)
    return path, shipped_name


def detections_from(capture: dict) -> list:
    rows = []
    for frame in capture["frames"]:
        for det in frame["detections"]:
            if det["class"] not in ("person", "car"):
                continue
            rows.append(
                {
                    "frame": frame["frame_num"],
                    "class": det["class"],
                    "box": [det["left"], det["top"], det["width"], det["height"]],
                }
            )
    return rows


def run_variant(root: Path, manifest: dict, variant: str, evidence_dir: Path) -> dict:
    sample = root / "src/apps/sample_apps/TritonOnnxYolo"
    kitti_dir = evidence_dir / f"kitti-{variant}"
    if kitti_dir.exists():
        shutil.rmtree(kitti_dir)
    kitti_dir.mkdir(parents=True)
    generated, _shipped = app_config(sample, variant, kitti_dir.resolve())
    started_ns = time.time_ns()
    try:
        exit_code, output, identity = launch(sample, generated.name)
    finally:
        generated.unlink(missing_ok=True)
    caps = CAPS_RE.search(output)
    eos = "Received EOS" in output and "ASSERT(" not in output and "ERROR from element" not in output
    if exit_code != 0 or not eos or not caps:
        raise RuntimeError(f"{variant} did not reach EOS with caps (exit={exit_code} eos={eos})")
    expect = ",".join(f"0:{frame}" for frame in range(manifest["frames"]))
    collect = Path(__file__).with_name("collect.py")
    nonce = uuid.uuid4().hex
    out = evidence_dir / f"{variant}-kitti.json"
    cmd = [
        sys.executable,
        str(collect),
        "capture",
        "--kitti-dir",
        str(kitti_dir),
        "--variant",
        variant,
        "--component",
        COLLECT_COMPONENT[variant],
        "--backend",
        "gpu",
        "--nonce",
        nonce,
        "--model",
        os.environ["YOLO_TWO_VARIANT_MODEL"],
        "--model-sha256",
        manifest["model_sha256"],
        "--clip",
        os.environ["YOLO_TWO_VARIANT_MEDIA"],
        "--clip-sha256",
        manifest["clip_sha256"],
        "--config",
        str(sample / "deepstream_app_triton_config_yolov3.txt"),
        "--binary",
        os.environ["YOLO_TWO_VARIANT_DEEPSTREAM_APP"],
        "--device",
        identity,
        "--caps",
        caps.group(1),
        "--bus",
        "eos",
        "--exit-code",
        "0",
        "--started-ns",
        str(started_ns),
        "--expect-frames",
        expect,
        "--command",
        f"{os.environ['YOLO_TWO_VARIANT_DEEPSTREAM_APP']} -c {generated.name}",
        "--output",
        str(out),
    ]
    done = subprocess.run(cmd, text=True, capture_output=True, check=False)
    if done.returncode != 0:
        raise RuntimeError(done.stderr.strip() or f"collect {variant} failed")
    capture = json.loads(out.read_text())
    print(
        f"YOLO_TWO_VARIANT_VARIANT {variant} exit=0 eos=True frames={len(capture['frames'])} "
        f"detections={sum(len(frame['detections']) for frame in capture['frames'])}",
        flush=True,
    )
    return capture


def main() -> int:
    root = Path(__file__).resolve().parents[3]
    sys.path.insert(0, str(root / "tests/apps/triton_yolo"))
    from verify import evaluate

    manifest = json.loads((root / "tests/fixtures/triton_yolo/manifest.json").read_text())
    if os.environ.get("YOLO_TWO_VARIANT_ENABLE_AMD") != "1":
        print("SKIP: KITTI acceptance requires YOLO_TWO_VARIANT_ENABLE_AMD=1")
        return 0
    if not manifest.get("model_sha256"):
        print("BLOCKED: two-variant YOLO has no pinned yolov3-10.onnx", file=sys.stderr)
        return 1
    required = (
        "YOLO_TWO_VARIANT_DEEPSTREAM_APP",
        "YOLO_TWO_VARIANT_PARSER_SO",
        "YOLO_TWO_VARIANT_PROCESSOR_SO",
        "YOLO_TWO_VARIANT_MODEL",
        "YOLO_TWO_VARIANT_MEDIA",
        "YOLO_TWO_VARIANT_PLUGIN_DIR",
        "YOLO_TWO_VARIANT_EVIDENCE_DIR",
        "MAINSTREAM_MXR_CACHE",
    )
    missing = [name for name in required if not os.environ.get(name)]
    if missing:
        raise RuntimeError("missing " + ", ".join(missing))
    require_pins(root, manifest)
    sample = root / "src/apps/sample_apps/TritonOnnxYolo"
    stage_runtime(sample)
    evidence_dir = Path(os.environ["YOLO_TWO_VARIANT_EVIDENCE_DIR"])
    evidence_dir.mkdir(parents=True, exist_ok=True)
    captures = {}
    for variant in ("nvinferserver", "nvinfer"):
        captures[variant] = run_variant(root, manifest, variant, evidence_dir)
    collect = Path(__file__).with_name("collect.py")
    pair_out = evidence_dir / "pair.json"
    done = subprocess.run(
        [
            sys.executable,
            str(collect),
            "pair",
            "--left",
            str(evidence_dir / "nvinferserver-kitti.json"),
            "--right",
            str(evidence_dir / "nvinfer-kitti.json"),
            "--output",
            str(pair_out),
        ],
        text=True,
        capture_output=True,
        check=False,
    )
    if done.returncode != 0:
        raise RuntimeError(done.stderr.strip() or "KITTI pair failed")
    variants = {}
    for name, capture in captures.items():
        variants[name] = {
            "component": COMPONENTS[name],
            "exit_code": 0,
            "eos": True,
            "detections": detections_from(capture),
        }
    evidence = {
        "clip_sha256": manifest["clip_sha256"],
        "model_sha256": manifest["model_sha256"],
        "app_config_sha256": manifest["app_config_sha256"],
        "triton_config_sha256": manifest["triton_config_sha256"],
        "nvinfer_config_sha256": manifest["nvinfer_config_sha256"],
        "triton_processor_sha256": manifest["triton_processor_sha256"],
        "nvinfer_parser_sha256": manifest["nvinfer_parser_sha256"],
        "triton_model_config_sha256": manifest["triton_model_config_sha256"],
        "app_binary_kind": "real-deepstream-app",
        "metadata_probe": "per-frame-detection-box-and-class",
        "variants": variants,
    }
    errors = evaluate(manifest, evidence)
    (evidence_dir / "compare.json").write_text(json.dumps(evidence))
    if errors:
        print("\n".join(errors), file=sys.stderr)
        raise RuntimeError("verifier rejected the KITTI evidence")
    print("PASS: KITTI files from both variants agree and verify.py accepted them")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
