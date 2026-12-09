#!/usr/bin/env python3
"""AMD acceptance for unmodified deepstream-opencv-test.

There is no skip path. A missing plugin, a busy KFD, the wrong GPU, a null
model hash, or a pixel metric outside the predeclared bounds fails the process.
"""
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from measure import measure_rgba
from verify import evaluate

REQUIRED_PLUGINS = (
    "gstdsexample.so",
    "gstnvinfer.so",
    "gstnvvideoconvert.so",
    "gstnvmultistream.so",
    "gstnvdsosd.so",
    "gstnvv4l2dec.so",
    "gstnveglglessink.so",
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
    blocks = rocminfo.stdout.split("*******")
    chosen = None
    for block in blocks:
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


def write_config(path, model):
    path.write_text(
        "\n".join(
            [
                "[property]",
                "gpu-id=0",
                "net-scale-factor=0.00392156862745098",
                f"onnx-file={model}",
                "batch-size=1",
                "network-mode=0",
                "network-type=0",
                "num-detected-classes=4",
                "interval=0",
                "gie-unique-id=1",
                "offsets=0.0;0.0;0.0",
                "maintain-aspect-ratio=0",
                "cluster-mode=2",
                "",
                "[class-attrs-all]",
                "pre-cluster-threshold=0.2",
                "",
            ]
        )
    )


def main(binary, root, plugin_dir):
    binary, root, plugin_dir = Path(binary), Path(root), Path(plugin_dir)
    manifest_path = root / "tests/fixtures/opencv_dsexample/manifest.json"
    manifest = json.loads(manifest_path.read_text())
    model_hash = manifest.get("model_sha256")
    if not isinstance(model_hash, str) or len(model_hash) != 64:
        fail("BLOCKED: manifest model_sha256 is not a pinned 64-hex digest; no app launched")
    clip = root / "tests/fixtures/opencv_dsexample" / manifest["clip"]
    app_source = root / "src/apps/sample_apps/deepstream-opencv-test/deepstream_opencv_test.c"
    committed_config = root / "src/apps/sample_apps/deepstream-opencv-test/dsopencvtest_pgie_config.txt"
    model = root / "tests/fixtures/opencv_dsexample/detector.onnx"
    for label, path, key in (
        ("clip", clip, "clip_sha256"),
        ("app", app_source, "app_source_sha256"),
        ("config", committed_config, "config_sha256"),
        ("model", model, "model_sha256"),
    ):
        actual = sha256(path)
        if actual != manifest[key]:
            fail(f"{label} hash {actual} does not match the predeclared manifest")
    plugin = plugin_dir / "gstdsexample.so"
    for name in REQUIRED_PLUGINS:
        if not (plugin_dir / name).is_file():
            fail(f"required plugin absent: {plugin_dir / name}")
    ldd = subprocess.run(["ldd", str(plugin)], capture_output=True, text=True, check=False)
    if ldd.returncode != 0 or "libopencv_imgproc" not in ldd.stdout:
        fail("gstdsexample.so is not linked to OpenCV")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if os.environ.get("HIP_VISIBLE_DEVICES") not in (None, "0"):
        fail(f"HIP_VISIBLE_DEVICES must be 0, got {os.environ.get('HIP_VISIBLE_DEVICES')}")
    if kfd_busy():
        fail("a KFD process is already using the GPU")
    identity = gpu_agent_text()
    sys.stdout.write(identity)
    with tempfile.TemporaryDirectory(prefix="opencv_dsexample-") as temp:
        work = Path(temp)
        write_config(work / "dsopencvtest_pgie_config.txt", model.resolve())
        evidence_path = work / "probe.json"
        cache = plugin_dir.parent / "mxr-opencv_dsexample"
        cache.mkdir(parents=True, exist_ok=True)
        env = os.environ.copy()
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_PLUGIN_PATH"] = str(plugin_dir)
        env["GST_REGISTRY"] = str(work / "registry.bin")
        env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        env["MAINSTREAM_644_EVIDENCE"] = str(evidence_path)
        env["MAINSTREAM_MXR_CACHE"] = str(cache)
        env["PYTHONUNBUFFERED"] = "1"
        lib = "/opt/rocm/lib"
        previous = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("USE_NEW_NVSTREAMMUX", None)
        run = subprocess.run(
            [str(binary), f"file://{clip.resolve()}"],
            cwd=work,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=240,
        )
        sys.stdout.write(run.stdout)
        if not run.stdout.endswith("\n"):
            sys.stdout.write("\n")
        if run.returncode != 0:
            fail(f"unmodified app exited {run.returncode}")
        if "End of stream" not in run.stdout:
            fail("unmodified app did not report End of stream")
        if "ERROR from element" in run.stdout or "Decodebin did not pick nvidia decoder" in run.stdout:
            fail("unmodified app reported a pipeline error")
        if not evidence_path.is_file():
            fail("dsexample did not write same-frame RGBA evidence")
        probe = json.loads(evidence_path.read_text())
        pre = Path(str(evidence_path) + ".pre").read_bytes()
        post = Path(str(evidence_path) + ".post").read_bytes()
        if probe.get("pixel_probe") != "pre-and-post-dsexample-rgba" or probe.get("same_buffer") is not True:
            fail("pixel probe is not the same dsexample buffer before and after transform")
        if probe.get("opencv_enabled") is not True or probe.get("blur_objects") is not True:
            fail("dsexample OpenCV object blur is not enabled")
        if probe.get("full_frame") is not False:
            fail("dsexample full-frame blur is set")
        boxes = probe.get("boxes") or []
        width = int(probe["width"])
        height = int(probe["height"])
        metrics = measure_rgba(pre, post, width, height, boxes)
        evidence = {
            "app_source_sha256": manifest["app_source_sha256"],
            "config_sha256": manifest["config_sha256"],
            "clip_sha256": manifest["clip_sha256"],
            "model_sha256": model_hash,
            "app_exit_code": run.returncode,
            "eos": probe.get("eos") is True,
            "detected_boxes": int(probe.get("detected_boxes") or 0),
            "opencv_variant": True,
            "blur_objects": True,
            "full_frame": False,
            "inside_variance_ratio": metrics["inside_variance_ratio"],
            "inside_mean_abs_delta": metrics["inside_mean_abs_delta"],
            "outside_mean_abs_delta": metrics["outside_mean_abs_delta"],
            "frames": int(probe.get("frames") or 0),
            "pixel_probe": "pre-and-post-dsexample-rgba",
            "pixel_channel_scale": 255,
        }
        print(
            "OPENCV_DSEXAMPLE_METRICS"
            f" boxes={evidence['detected_boxes']}"
            f" frames={evidence['frames']}"
            f" eos={int(evidence['eos'])}"
            f" width={width} height={height}"
            f" inside_variance_ratio={evidence['inside_variance_ratio']:.6f}"
            f" inside_mean_abs_delta={evidence['inside_mean_abs_delta']:.6f}"
            f" outside_mean_abs_delta={evidence['outside_mean_abs_delta']:.6f}"
            f" pixel_channel_scale={evidence['pixel_channel_scale']}"
            f" box={boxes[0] if boxes else None}"
        )
        errors = evaluate(manifest, evidence)
        if errors:
            fail("oracle rejected the run:\n" + "\n".join(errors))
        print("PASS: EOS, model detection, OpenCV object blur, inside change, outside preservation")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 4:
        fail(
            "usage: run_acceptance.py BINARY ROOT PLUGIN_DIR\n"
            "the AMD acceptance test does not skip; it must launch the unmodified app"
        )
    sys.exit(main(sys.argv[1], sys.argv[2], sys.argv[3]))
