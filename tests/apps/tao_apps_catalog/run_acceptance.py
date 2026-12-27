#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import sysconfig
import tempfile
from pathlib import Path

from output_oracle import validate_result

ROOT = Path(__file__).resolve().parents[3]
OLD_ROOT = "/tmp/mainstream-tao-suite/tests/fixtures/tao_app_suite"


def replace_key(text, key, value):
    pattern = re.compile(rf"^(\s*{re.escape(key)}\s*[:=]).*$", re.MULTILINE)
    if not pattern.search(text):
        raise RuntimeError(f"missing configuration key {key}")
    return pattern.sub(rf"\g<1> {value}", text, count=1)


def materialize_inputs(work, spec, lib_dir):
    fixture = ROOT / "tests/fixtures/tao_app_suite"
    shutil.copytree(fixture / "configs", work / "configs")
    for directory in ("models", "labels", "media"):
        (work / directory).symlink_to(fixture / directory, target_is_directory=True)
    shutil.copy2(fixture / "dict.txt", work / "dict.txt")
    clip = fixture / "media/tao474.mp4"
    expected = json.loads((fixture / "manifest.json").read_text())["media"]["sha256"]
    if hashlib.sha256(clip.read_bytes()).hexdigest() != expected:
        raise RuntimeError("TAO input media hash mismatch")

    libraries = {
        "../libnvdsinfer_seg_open.so": lib_dir / "libnvdsinfer_seg_open.so",
        "../libnvdsinfer_instance_open.so": lib_dir / "libnvdsinfer_instance_open.so",
        "../libnvdsinfer_lpr_open.so": lib_dir / "libnvdsinfer_lpr_open.so",
        "../libnvdsinfer_pose_open.so": lib_dir / "libnvdsinfer_pose_open.so",
        "../libpostprocess_tao474.so": lib_dir / "libpostprocess_tao909.so",
        "../libnvdspreprocess_tao474.so": lib_dir / "libnvdspreprocess_tao909.so",
    }
    for config in (work / "configs").iterdir():
        if config.suffix not in (".txt", ".yml", ".csv"):
            continue
        text = config.read_text().replace(OLD_ROOT, str(work))
        for old, new in libraries.items():
            text = text.replace(old, str(new))
        if config.suffix == ".txt" and "[property]" in text and "onnx-file=" in text:
            engine = work / f"{config.stem}.engine"
            text = text.replace("[property]\n", f"[property]\nmodel-engine-file={engine}\n", 1)
        if config.suffix == ".csv":
            text = "\n".join(line.strip() for line in text.splitlines()[1:])
        config.write_text(text)

    config = work / "configs" / spec["config"]
    text = config.read_text()
    kind = spec["kind"]
    if kind == "c_mdx":
        (work / "kitti").mkdir()
        text = text.replace(
            "[application]\n", f"[application]\ngie-kitti-output-dir={work / 'kitti'}\n", 1
        )
        text = text.replace("[sink0]\nenable=1\ntype=1", "[sink0]\nenable=1\ntype=2", 1)
    elif kind == "c_lpr":
        text = replace_key(text, "type", "1")
        text = replace_key(text, "filename", str(work / "c_lpr"))
    elif kind == "c_pose" or spec["config"] == "pose.yml":
        text = replace_key(text, "sink-type", "1")
        text = replace_key(text, "enc-type", "1")
    elif spec["config"] in ("py_detection.yml", "py_instance.yml", "py_segmentation.yml"):
        lines = text.splitlines()
        section = None
        for index, line in enumerate(lines):
            stripped = line.strip()
            if stripped.endswith(":") and not stripped.startswith("#"):
                section = stripped[:-1]
            if section == "filesink" and stripped.startswith("enable:"):
                lines[index] = "  enable: 1"
            if section == "fakesink" and stripped.startswith("enable:"):
                lines[index] = "  enable: 0"
        text = "\n".join(lines) + "\n"
    elif spec["config"] == "py_mdx.yml":
        lines = text.splitlines()
        section = None
        saw_output = False
        saw_type = False
        for index, line in enumerate(lines):
            stripped = line.strip()
            if stripped.endswith(":") and not stripped.startswith("#"):
                section = stripped[:-1]
            if section == "sink0" and stripped.startswith("enable:"):
                lines[index] = "  enable: 0"
            if section == "sink1":
                if stripped.startswith("enable:"):
                    lines[index] = "  enable: 1"
                elif stripped.startswith("type:"):
                    lines[index] = "  type: 3"
                    saw_type = True
                elif stripped.startswith("output-file:"):
                    lines[index] = f"  output-file: {work / spec['artifact']}"
                    saw_output = True
        text = "\n".join(lines) + "\n"
        if not saw_type:
            text = text.replace("sink1:\n", "sink1:\n  type: 3\n", 1)
        if not saw_output:
            text = text.replace(
                "sink1:\n",
                f"sink1:\n  output-file: {work / spec['artifact']}\n  enc-type: 1\n",
                1,
            )
    elif spec["config"] == "py_lpr.yml":
        text = replace_key(text, "type", "1")
        text = replace_key(text, "filename", str(work / "py_lpr"))
    config.write_text(text)
    if spec["oracle"] == "tensor":
        raw_config = config if kind == "c_simple" else work / "configs/pose_sgie.txt"
        raw_text = raw_config.read_text()
        raw_config.write_text(
            raw_text.replace("[property]\n", "[property]\nraw-output-file-write=1\n", 1)
        )
    return config, clip


def probe_video(path):
    result = subprocess.run(
        [
            "ffprobe",
            "-v",
            "error",
            "-select_streams",
            "v:0",
            "-count_frames",
            "-show_entries",
            "stream=codec_type,width,height,nb_read_frames",
            "-of",
            "json",
            str(path),
        ],
        check=True,
        capture_output=True,
        text=True,
    )
    streams = json.loads(result.stdout).get("streams", [])
    if len(streams) != 1:
        raise AssertionError("rendered output must contain exactly one video stream")
    return streams[0]


def video_evidence(path, golden, capture_golden, work):
    metadata = probe_video(path)
    frame = work / "first-frame.png"
    subprocess.run(
        ["ffmpeg", "-y", "-v", "error", "-i", str(path), "-frames:v", "1", str(frame)], check=True
    )
    if capture_golden:
        capture_golden.mkdir(parents=True, exist_ok=True)
        shutil.copy2(frame, capture_golden / golden.name)
        return {"video": metadata, "ssim": 1.0}
    result = subprocess.run(
        [
            "ffmpeg",
            "-v",
            "info",
            "-i",
            str(golden),
            "-i",
            str(frame),
            "-filter_complex",
            "[0:v][1:v]ssim",
            "-f",
            "null",
            "-",
        ],
        check=True,
        capture_output=True,
        text=True,
    )
    match = re.search(r"SSIM[^\n]*All:([0-9.]+)", result.stderr)
    if not match:
        raise AssertionError("ffmpeg did not report an SSIM score")
    return {"video": metadata, "ssim": float(match.group(1))}


def mask_coverage(path, semantic):
    import cv2
    import numpy as np

    image = cv2.imread(str(path), cv2.IMREAD_COLOR)
    if image is None or image.size == 0:
        raise AssertionError("saved mask cannot be decoded")
    if semantic:
        target = np.array([0, 0, 128], dtype=np.int16)
        selected = np.linalg.norm(image.astype(np.int16) - target, axis=2) < 45
    else:
        selected = cv2.cvtColor(image, cv2.COLOR_BGR2GRAY) >= 127
    return float(np.count_nonzero(selected)) / float(selected.size)


def app_environment(work, plugin_dir, build_root):
    env = dict(os.environ)
    env.pop("LD_PRELOAD", None)
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env["GST_PLUGIN_PATH"] = str(plugin_dir)
    env["GST_REGISTRY"] = str(work / "registry.bin")
    env["LD_LIBRARY_PATH"] = "/opt/rocm/lib" + (
        os.pathsep + os.environ["LD_LIBRARY_PATH"] if os.environ.get("LD_LIBRARY_PATH") else ""
    )
    python_packages = work / "python-packages"
    python_packages.mkdir()
    (python_packages / "pyservicemaker").symlink_to(ROOT / "src/bindings/pyservicemaker")
    python_path = [
        sysconfig.get_path("purelib"),
        str(python_packages),
        str(build_root),
        str(ROOT / "examples/nvidia/deepstream_tao_apps/pysm-apps"),
    ]
    if os.environ.get("PYTHONPATH"):
        python_path.append(os.environ["PYTHONPATH"])
    env["PYTHONPATH"] = os.pathsep.join(python_path)
    return env


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--variant", required=True)
    parser.add_argument("--bin-dir", type=Path, required=True)
    parser.add_argument("--lib-dir", type=Path, required=True)
    parser.add_argument("--plugin-dir", type=Path, required=True)
    parser.add_argument("--build-root", type=Path, required=True)
    parser.add_argument("--capture-golden", type=Path)
    args = parser.parse_args()
    args.bin_dir = args.bin_dir.resolve()
    args.lib_dir = args.lib_dir.resolve()
    args.plugin_dir = args.plugin_dir.resolve()
    args.build_root = args.build_root.resolve()
    catalog = json.loads((ROOT / "tests/fixtures/tao_apps_catalog/catalog.json").read_text())
    spec = catalog["variants"][args.variant]
    if spec["kind"] == "unsupported":
        raise RuntimeError(spec["reason"])

    with tempfile.TemporaryDirectory(prefix=f"tao_apps_catalog-{args.variant}-") as tmp:
        work = Path(tmp)
        config, clip = materialize_inputs(work, spec, args.lib_dir.resolve())
        kind = spec["kind"]
        if kind == "python":
            script = ROOT / "examples/nvidia/deepstream_tao_apps" / spec["source"]
            command = [
                os.environ.get("TAO_APPS_CATALOG_PYTHON", sys.executable),
                str(script),
                str(config),
            ]
            if spec.get("show_mask"):
                os.environ["SHOW_MASK"] = "1"
        else:
            binary = args.bin_dir / spec["binary"]
            if kind == "c_simple":
                command = [str(binary), "-c", str(config), "-i", clip.resolve().as_uri()]
            else:
                command = (
                    [str(binary), "-c", str(config)]
                    if kind == "c_mdx"
                    else [str(binary), str(config)]
                )
        print(f"APP_COMMAND: {command}")
        result = subprocess.run(
            command,
            cwd=work,
            env=app_environment(work, args.plugin_dir.resolve(), args.build_root.resolve()),
            capture_output=True,
            text=True,
            timeout=240,
            check=False,
        )
        output = result.stdout + result.stderr
        print(output)
        evidence = {}
        if spec["oracle"] == "kitti":
            evidence["kitti_dir"] = work / "kitti"
        elif spec["oracle"] == "tensor":
            evidence["tensor_dir"] = work
        elif spec["oracle"] == "mask":
            evidence["mask_coverage"] = mask_coverage(
                work / spec["artifact"], spec.get("semantic", False)
            )
        elif spec["oracle"] == "video":
            golden = ROOT / "tests/fixtures/tao_apps_catalog/goldens" / f"{args.variant}.png"
            capture = args.capture_golden.resolve() if args.capture_golden else None
            if not capture and not golden.is_file():
                raise RuntimeError(f"missing reviewed golden {golden}")
            evidence = video_evidence(work / spec["artifact"], golden, capture, work)
        summary = validate_result(spec, result.returncode == 0, output, evidence)
        verdict = "CAPTURE" if args.capture_golden else "PASS"
        print(f"{verdict}: {args.variant} {summary}")


if __name__ == "__main__":
    main()
