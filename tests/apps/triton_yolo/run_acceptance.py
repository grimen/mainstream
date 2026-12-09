"""Guarded per-variant AMD acceptance. CPU skips; a missing model does not launch."""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from verify import evaluate

DET_RE = re.compile(
    r"^TRITON_YOLO_DET frame=(-?\d+) class_id=(-?\d+) label=(\S*) "
    r"left=(\S+) top=(\S+) width=(\S+) height=(\S+)\s*$"
)
COCO = {0: "person", 2: "car"}
COMPONENTS = {
    "nvinferserver": "nvdsinferserver_custom_impl_yolo",
    "nvinfer": "nvdsinfer_custom_impl_yolo",
}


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
    model = Path(os.environ["TRITON_YOLO_MODEL"])
    if sha256(model) != manifest["model_sha256"]:
        raise RuntimeError("pinned yolov3-10.onnx hash mismatch")


def stage_runtime(sample: Path) -> None:
    model = sample / "triton_model_repo/yolov3-10_onnx/1/yolov3-10.onnx"
    model.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(os.environ["TRITON_YOLO_MODEL"], model)
    shutil.copyfile(
        os.environ["TRITON_YOLO_PARSER_SO"],
        sample / "nvdsinfer_custom_impl_yolo/libnvdsinfer_custom_impl_yolo.so",
    )
    shutil.copyfile(
        os.environ["TRITON_YOLO_PROCESSOR_SO"],
        sample / "nvdsinferserver_custom_impl_yolo/libnvdstriton_custom_impl_yolo.so",
    )


def detections_from(text: str) -> list:
    found = []
    for line in text.splitlines():
        match = DET_RE.match(line)
        if not match:
            continue
        class_id = int(match.group(2))
        label = match.group(3)
        if class_id in COCO:
            name = COCO[class_id]
        elif label in ("person", "car"):
            name = label
        else:
            continue
        found.append(
            {
                "frame": int(match.group(1)),
                "class": name,
                "box": [float(match.group(i)) for i in range(4, 8)],
            }
        )
    return found


def launch(sample: Path, config_name: str) -> tuple[int, str]:
    if kfd_busy():
        raise RuntimeError("/dev/kfd is busy before YOLO acceptance")
    gpu_identity()
    if kfd_busy():
        raise RuntimeError("/dev/kfd stayed busy after rocminfo")
    with tempfile.TemporaryDirectory(prefix="triton_yolo-") as temporary:
        root = Path(temporary) / "sample-root"
        media = root / "samples" / "streams" / "sample_720p.mp4"
        media.parent.mkdir(parents=True)
        media.symlink_to(Path(os.environ["TRITON_YOLO_MEDIA"]).resolve())
        env = os.environ.copy()
        env.pop("HIP_VISIBLE_DEVICES", None)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["TRITON_YOLO_TRACE"] = "1"
        env["MAINSTREAM_SAMPLE_ROOT"] = str(root)
        env["GST_REGISTRY"] = str(Path(temporary) / "registry.bin")
        env["GST_PLUGIN_PATH"] = os.environ["TRITON_YOLO_PLUGIN_DIR"]
        env["LD_LIBRARY_PATH"] = "/opt/rocm/lib:" + env.get("LD_LIBRARY_PATH", "")
        env["LC_ALL"] = "C"
        app = os.environ["TRITON_YOLO_DEEPSTREAM_APP"]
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
    return completed.returncode, (completed.stdout or "") + (completed.stderr or "")


def write_variant(evidence_dir: Path, variant: str, exit_code: int, text: str) -> None:
    record = {
        "exit_code": exit_code,
        "eos": "Received EOS" in text and "ASSERT(" not in text and "ERROR from element" not in text,
        "component": COMPONENTS[variant],
        "detections": detections_from(text),
    }
    if exit_code != 0:
        record["eos"] = False
    evidence_dir.mkdir(parents=True, exist_ok=True)
    (evidence_dir / f"{variant}.json").write_text(json.dumps(record))
    print(
        f"TRITON_YOLO_VARIANT {variant} exit={exit_code} eos={record['eos']} "
        f"detections={len(record['detections'])}",
        flush=True,
    )
    if exit_code != 0 or not record["eos"] or not record["detections"]:
        raise RuntimeError(f"{variant} did not reach EOS with detections")


def run_variant(root: Path, manifest: dict, variant: str) -> None:
    required = (
        "TRITON_YOLO_DEEPSTREAM_APP",
        "TRITON_YOLO_PARSER_SO",
        "TRITON_YOLO_PROCESSOR_SO",
        "TRITON_YOLO_MODEL",
        "TRITON_YOLO_MEDIA",
        "TRITON_YOLO_PLUGIN_DIR",
        "TRITON_YOLO_EVIDENCE_DIR",
        "MAINSTREAM_MXR_CACHE",
    )
    missing = [name for name in required if not os.environ.get(name)]
    if missing:
        raise RuntimeError("missing " + ", ".join(missing))
    require_pins(root, manifest)
    sample = root / "src/apps/sample_apps/TritonOnnxYolo"
    stage_runtime(sample)
    config_name = "deepstream_app_triton_config_yolov3.txt"
    generated = None
    if variant == "nvinfer":
        text = (sample / config_name).read_text()
        if "plugin-type=1" not in text:
            raise RuntimeError("shipped app config lost plugin-type=1")
        text = text.replace("plugin-type=1", "plugin-type=0", 1)
        text = text.replace(
            "config-file=config_triton_inferserver_primary_yolov3_onnx_custom.txt",
            "config-file=config_nvinfer.txt",
            1,
        )
        generated = sample / "triton_yolo-nvinfer-app.txt"
        generated.write_text(text)
        config_name = generated.name
    try:
        exit_code, output = launch(sample, config_name)
        write_variant(Path(os.environ["TRITON_YOLO_EVIDENCE_DIR"]), variant, exit_code, output)
    finally:
        if generated and generated.exists():
            generated.unlink()


def run_compare(root: Path, manifest: dict) -> None:
    evidence_dir = Path(os.environ["TRITON_YOLO_EVIDENCE_DIR"])
    variants = {}
    for name in COMPONENTS:
        path = evidence_dir / f"{name}.json"
        if not path.is_file():
            raise RuntimeError(f"missing {name} evidence")
        variants[name] = json.loads(path.read_text())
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
        raise RuntimeError("variant agreement failed")
    print("PASS: both variants reached EOS with matching person/car detections")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("variant", choices=("nvinferserver", "nvinfer", "compare"))
    args = parser.parse_args()
    manifest = json.loads((Path(__file__).parents[2] / "fixtures/triton_yolo/manifest.json").read_text())
    if os.environ.get("TRITON_YOLO_ENABLE_AMD") != "1":
        print(f"SKIP: {args.variant} AMD acceptance requires TRITON_YOLO_ENABLE_AMD=1")
        return 0
    if not manifest.get("model_sha256"):
        print(
            f"BLOCKED: Triton YOLO {args.variant} has no pinned yolov3-10.onnx model or real box/class probe; no app launched",
            file=sys.stderr,
        )
        return 1
    root = Path(__file__).resolve().parents[3]
    if args.variant == "compare":
        run_compare(root, manifest)
    else:
        run_variant(root, manifest, args.variant)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
