#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Opt-in real-runtime acceptance of the three unchanged temporal-action apps."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

from test_contract import VARIANTS, assert_all, assert_variant

CLOSED_PREFIX = "/opt/nvidia/deepstream/"
PREPROCESS_LITERAL = (
    "/opt/nvidia/deepstream/deepstream/sources/apps/sample_apps/"
    "deepstream-3d-action-recognition/config_preprocess_3d_custom.txt"
)
INFER_LITERAL = (
    "/opt/nvidia/deepstream/deepstream/sources/apps/sample_apps/"
    "deepstream-3d-action-recognition/config_infer_primary_3d_action.txt"
)
MODEL = "resnet18_3d_rgb_hmdb5_32.onnx"
ENGINE = MODEL + "_b4_gpu0_fp16.engine"


def digest(path: Path) -> str:
    value = hashlib.sha256()
    with path.open("rb") as source:
        for part in iter(lambda: source.read(1024 * 1024), b""):
            value.update(part)
    return value.hexdigest()


def gcov_instrumented(path: Path) -> bool:
    """True for a binary built with --coverage: gcov runtime and a .gcda name."""
    data = path.read_bytes()
    return b"__gcov_" in data and b".gcda" in data


def verify_pins(manifest: dict, files: dict[str, Path], instrumented_app: bool = False) -> None:
    """Compare every real input with its approved SHA-256.

    instrumented_app is the coverage-build switch (CMake sets it only when the
    build uses --coverage). Instrumentation changes the app binary, so its pin
    cannot match; the switch waives that one comparison, and only for an app
    that really is instrumented. Its provenance is then the pinned app source,
    which main() still compares. Model, labels and sequence library pins hold.
    """
    pins = manifest["acceptance_sha256"]
    if set(pins) != set(files):
        raise RuntimeError("acceptance pin keys do not match all real inputs")
    for name, expected in pins.items():
        if not isinstance(expected, str) or not re.fullmatch(r"[0-9a-f]{64}", expected):
            raise RuntimeError(f"missing approved SHA-256 pin for {name}")
    for name, path in files.items():
        if not path.is_file():
            raise RuntimeError(f"missing real acceptance input {name}: {path}")
        if name == "real_cpp_app" and instrumented_app:
            if not gcov_instrumented(path):
                raise RuntimeError(
                    "coverage-build switch set, but real_cpp_app is not instrumented"
                )
            print(
                "NOTE: coverage build: real_cpp_app pin waived; not acceptance evidence", flush=True
            )
            continue
        observed = digest(path)
        if observed != pins[name]:
            raise RuntimeError(f"SHA-256 mismatch for {name}: {observed}")


def verify_open_sequence_provenance(manifest: dict, repo: Path, library: Path) -> None:
    if str(library).startswith(CLOSED_PREFIX):
        raise RuntimeError("closed NVIDIA sequence library path is forbidden")
    provenance = manifest["open_sequence_provenance"]
    relative = provenance.get("source_path")
    expected = provenance.get("source_sha256")
    review = provenance.get("review_url")
    if not isinstance(relative, str) or not relative.startswith(
        "src/libs/gstelements/nvdspreprocess/"
    ):
        raise RuntimeError("reviewed open sequence-preprocess source path is required")
    if not isinstance(expected, str) or not re.fullmatch(r"[0-9a-f]{64}", expected):
        raise RuntimeError("reviewed open sequence-preprocess source SHA-256 is required")
    if not isinstance(review, str) or not re.fullmatch(
        r"https://github\.com/grimen/mainstream/pull/\d+", review
    ):
        raise RuntimeError("open sequence-preprocess owner review URL is required")
    source = (repo / relative).resolve()
    if not source.is_relative_to(repo) or not source.is_file() or digest(source) != expected:
        raise RuntimeError("reviewed open sequence-preprocess source does not match pin")


def amd_gpu_present(kfd: Path, env: dict) -> bool:
    """The runs need HIP. Without /dev/kfd they skip, unless MAINSTREAM_REQUIRE_AMD=1."""
    if kfd.exists():
        return True
    if env.get("MAINSTREAM_REQUIRE_AMD"):
        raise RuntimeError(f"MAINSTREAM_REQUIRE_AMD=1 but {kfd} is missing")
    return False


def kfd_idle() -> bool:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    return not any(character.isdigit() for character in text)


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


def required_path(name: str, kind: str) -> Path:
    raw = os.environ.get(name)
    if not raw:
        raise RuntimeError(f"{name} is required")
    if raw.startswith(CLOSED_PREFIX):
        raise RuntimeError(f"closed NVIDIA path is forbidden for {name}")
    path = Path(raw).resolve()
    if str(path).startswith(CLOSED_PREFIX):
        raise RuntimeError(f"closed NVIDIA target is forbidden for {name}")
    if kind == "file" and not path.is_file():
        raise RuntimeError(f"{name} is not a file: {path}")
    if kind == "dir" and not path.is_dir():
        raise RuntimeError(f"{name} is not a directory: {path}")
    return path


def derived_yaml(source: Path, destination: Path, clip_uri: str) -> None:
    text = source.read_text()
    modified, count = re.subn(
        r"(?m)^([ \t]+uri:)[ \t]*file://[^\r\n]+[ \t]*$",
        lambda match: f"{match.group(1)} {clip_uri}",
        text,
    )
    if count != 4 or PREPROCESS_LITERAL not in modified or INFER_LITERAL not in modified:
        raise RuntimeError(f"upstream YAML source graph/config contract changed: {source}")
    destination.write_text(modified)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--variant", choices=(*VARIANTS, "agreement"), required=True)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--results", type=Path, required=True)
    args = parser.parse_args()
    if os.environ.get("SERVICEMAKER_ACTION_3D_AMD_ACCEPTANCE") != "1":
        print("SKIP: set SERVICEMAKER_ACTION_3D_AMD_ACCEPTANCE=1 for real-runtime temporal-action acceptance")
        return 0

    repo = args.repo.resolve()
    results = args.results.resolve()
    if any(str(path).startswith(CLOSED_PREFIX) for path in (repo, results, args.probe.resolve())):
        raise RuntimeError("closed NVIDIA checkout, output, or probe path is forbidden")
    manifest = json.loads((repo / "tests/fixtures/servicemaker_action_3d/manifest.json").read_text())
    fixture = repo / "tests/fixtures/servicemaker_action_3d" / manifest["fixture"]["path"]
    cpp_app = required_path("SERVICEMAKER_ACTION_3D_CPP_APP", "file")
    model_dir = required_path("SERVICEMAKER_ACTION_3D_MODEL_DIR", "dir")
    plugin_dir = required_path("SERVICEMAKER_ACTION_3D_PLUGIN_DIR", "dir")
    python_path = required_path("SERVICEMAKER_ACTION_3D_PYTHONPATH", "dir")
    open_sequence_lib = required_path("SERVICEMAKER_ACTION_3D_OPEN_SEQUENCE_LIB", "file")
    verify_open_sequence_provenance(manifest, repo, open_sequence_lib)
    if not args.probe.is_file():
        raise RuntimeError("built external metadata probe is required")
    files = {
        "real_cpp_app": cpp_app,
        "model_onnx": model_dir / MODEL,
        "open_sequence_preprocess_lib": open_sequence_lib,
        "model_labels": model_dir / "labels.txt",
    }
    instrumented_app = os.environ.get("SERVICEMAKER_ACTION_3D_INSTRUMENTED_APP") == "1"
    verify_pins(manifest, files, instrumented_app=instrumented_app)
    if digest(fixture) != manifest["fixture"]["sha256"]:
        raise RuntimeError("fixture SHA-256 mismatch")
    if (model_dir / ENGINE).exists():
        raise RuntimeError("stale model engine could bypass pinned ONNX input")
    preprocess_source = repo / manifest["source"]["preprocess_config"]["path"]
    infer_source = repo / manifest["source"]["infer_config"]["path"]
    if digest(preprocess_source) != manifest["source"]["preprocess_config"]["sha256"]:
        raise RuntimeError("open preprocess config source hash mismatch")
    if digest(infer_source) != manifest["source"]["infer_config"]["sha256"]:
        raise RuntimeError("open infer config source hash mismatch")
    preprocess_text = preprocess_source.read_text()
    infer_text = infer_source.read_text()
    if "network-input-shape= 4;3;32;224;224" not in preprocess_text:
        raise RuntimeError("source preprocess config has wrong temporal shape")
    if "input-tensor-from-meta=1" not in infer_text or MODEL not in infer_text:
        raise RuntimeError("source infer config does not consume pinned ONNX tensor")
    # Every CPU-side pin above is checked first; the runs themselves need HIP.
    # agreement compares the logs those runs write, so it skips with them.
    if not amd_gpu_present(Path("/dev/kfd"), os.environ):
        print("SKIP: temporal-action acceptance needs HIP (/dev/kfd missing)")
        return 77
    results.mkdir(parents=True, exist_ok=True)
    if args.variant == "agreement":
        logs = {name: (results / f"{name}.log").read_text() for name in VARIANTS}
        assert_all(logs)
        print("SERVICEMAKER_ACTION_3D_AGREEMENT all three ROI label maps agree")
        return 0

    if args.variant == "cpp":
        for name in VARIANTS:
            (results / f"{name}.log").unlink(missing_ok=True)
    clip_uri = fixture.resolve().as_uri()
    cpp_yaml = repo / manifest["source"]["cpp_yaml"]["path"]
    pipeline_yaml = repo / manifest["source"]["pipeline_yaml"]["path"]
    for key in ("cpp_app", "flow_app", "pipeline_app", "cpp_yaml", "pipeline_yaml"):
        item = manifest["source"][key]
        if digest(repo / item["path"]) != item["sha256"]:
            raise RuntimeError(f"unmodified app/config source SHA-256 mismatch: {key}")
    generated_preprocess = results / "open-preprocess.txt"
    generated_infer = results / "open-infer.txt"
    generated_preprocess.write_text(
        preprocess_text.replace(
            "custom-lib-path=/opt/nvidia/deepstream/deepstream/lib/libnvds_custom_sequence_preprocess.so",
            f"custom-lib-path={open_sequence_lib}",
        )
    )
    if (
        str(open_sequence_lib) not in generated_preprocess.read_text()
        or CLOSED_PREFIX in generated_preprocess.read_text()
    ):
        raise RuntimeError("preprocess config still references a closed NVIDIA path")
    infer_runtime = re.sub(
        r"(?m)^model-engine-file=.*$", "# engine disabled: pinned ONNX only", infer_text
    )
    # nvinfer resolves onnx-file relative to the config directory, not cwd.
    # network-mode 2 asks for an FP16 engine; the pinned graph is FP32.
    infer_runtime = re.sub(
        r"(?m)^onnx-file=.*$", f"onnx-file={model_dir / MODEL}", infer_runtime
    )
    infer_runtime = re.sub(
        r"(?m)^labelfile-path=.*$", f"labelfile-path={model_dir / 'labels.txt'}", infer_runtime
    )
    infer_runtime = re.sub(r"(?m)^network-mode=.*$", "network-mode=0", infer_runtime)
    generated_infer.write_text(infer_runtime)
    generated_cpp = results / "cpp.yaml"
    generated_pipeline = results / "pipeline.yaml"
    derived_yaml(cpp_yaml, generated_cpp, clip_uri)
    derived_yaml(pipeline_yaml, generated_pipeline, clip_uri)
    for generated_yaml in (generated_cpp, generated_pipeline):
        text = generated_yaml.read_text().replace(PREPROCESS_LITERAL, str(generated_preprocess))
        text = text.replace(INFER_LITERAL, str(generated_infer))
        if CLOSED_PREFIX in text:
            raise RuntimeError("derived YAML still references a closed NVIDIA path")
        generated_yaml.write_text(text)
    flow = repo / manifest["source"]["flow_app"]["path"]
    pipeline = repo / manifest["source"]["pipeline_app"]["path"]
    commands = {
        "cpp": [str(cpp_app), str(generated_cpp)],
        "flow": [
            sys.executable,
            str(repo / "tests/apps/servicemaker_action_3d/flow_config_wrapper.py"),
            str(flow),
            *([clip_uri] * 4),
        ],
        "pipeline": [
            sys.executable,
            str(repo / "tests/apps/servicemaker_action_3d/pipeline_config_wrapper.py"),
            str(pipeline),
            str(generated_pipeline),
        ],
    }
    if not kfd_idle():
        raise RuntimeError("a KFD process is already using the GPU")
    gpu_identity()
    if not kfd_idle():
        raise RuntimeError("a KFD process is already using the GPU")
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
    rocm_lib = "/opt/rocm/lib"
    previous_lib = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = rocm_lib if not previous_lib else rocm_lib + ":" + previous_lib
    env["LD_PRELOAD"] = str(args.probe.resolve())
    env["SERVICEMAKER_ACTION_3D_VARIANT"] = args.variant
    env["GST_PLUGIN_PATH"] = str(plugin_dir)
    env["PYTHONPATH"] = str(python_path)
    env["GST_REGISTRY"] = str(results / f"gst-registry-{args.variant}.bin")
    env["SERVICEMAKER_ACTION_3D_OPEN_PREPROCESS_CONFIG"] = str(generated_preprocess)
    env["SERVICEMAKER_ACTION_3D_OPEN_INFER_CONFIG"] = str(generated_infer)
    print(
        f"SERVICEMAKER_ACTION_3D_INPUT_SHA256 { {key: digest(path) for key, path in files.items()} }", flush=True
    )
    run = subprocess.run(
        commands[args.variant],
        cwd=model_dir,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=300,
    )
    log = run.stdout
    print(f"SERVICEMAKER_ACTION_3D_COMMAND {commands[args.variant]} exit={run.returncode}\n{log}", flush=True)
    if run.returncode:
        raise RuntimeError(f"unchanged {args.variant} app exited {run.returncode}")
    assert_variant(args.variant, log)
    (results / f"{args.variant}.log").write_text(log)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, RuntimeError, OSError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
