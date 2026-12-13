#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Two consecutive Savant detector runs, compared by normalize.py.

Runs only when SAVANT_PARITY=1. Otherwise prints SKIP and exits 0.
SAVANT_CHECKOUT is the Savant tree (either path). The module YAML, the
ONNX file, and the clip are parameters too:

    SAVANT_PYTHON       interpreter with the pinned Savant install
    SAVANT_ONNX         yolo11n.onnx (or the module's other ONNX file)
    SAVANT_CLIP         finite local media file
    SAVANT_GST_PYTHON   directory that contains libgstpython.so
    SAVANT_GST_META_LIB directory that contains libgstsavantframemeta.so

The build directory (gst-plugins/) comes from --build. Object JSON is
projected with tools/savant_parity/console_json.py and compared with
tools/savant_parity/normalize.py. This file does not reimplement that compare.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
CONSOLE = REPO / "tools" / "savant_parity" / "console_json.py"
NORM = REPO / "tools" / "savant_parity" / "normalize.py"

MODULE_YAML = """\
name: yolo11n_detector

parameters:
  batch_size: 1
  frame:
    width: 640
    height: 360
  output_frame: null
  draw_func: null

pipeline:
  source:
    element: uridecodebin
    source_id: person-car
    properties:
      uri: {uri}
  elements:
    - element: nvinfer@detector
      name: detector
      model:
        format: onnx
        precision: fp32
        model_file: yolo11n.onnx
        batch_size: 1
        input:
          layer_name: images
          shape: [3, 640, 640]
          scale_factor: 0.0039215697906911373
          maintain_aspect_ratio: true
          symmetric_padding: true
        output:
          layer_names: [output0]
          num_detected_classes: 80
          objects:
            - class_id: 0
              label: person
              selector:
                kwargs:
                  confidence_threshold: 0.25
                  min_width: 1
                  min_height: 1
            - class_id: 2
              label: car
              selector:
                kwargs:
                  confidence_threshold: 0.25
                  min_width: 1
                  min_height: 1
{tracker}  sink:
    - element: console_sink
      properties:
        json_mode: true
"""


def skip(reason: str) -> None:
    print("SKIP: " + reason)
    raise SystemExit(0)


def fail(reason: str) -> None:
    print("FAIL: " + reason, file=sys.stderr)
    raise SystemExit(1)


def need(name: str) -> str:
    value = os.environ.get(name, "").strip()
    if not value:
        fail(f"{name} is required when SAVANT_PARITY=1")
    return value


def load_console():
    spec = importlib.util.spec_from_file_location("console_json", CONSOLE)
    if spec is None or spec.loader is None:
        fail(f"cannot load {CONSOLE}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def render_node() -> None:
    """Name the device the capture will use. renderD128 is the 7900 XT."""
    device = Path("/sys/class/drm/renderD128/device")
    vendor = (device / "vendor").read_text().strip()
    devid = (device / "device").read_text().strip()
    pci = device.resolve().name
    print(f"renderD128 vendor={vendor} device={devid} pci={pci}")
    if vendor.lower() != "0x1002" or devid.lower() != "0x744c":
        fail(f"renderD128 is {vendor}:{devid}, expected the 7900 XT 1002:744c")


def build_helper(work: Path) -> Path:
    out = work / "libnvdsgst_helper.so"
    source = REPO / "src" / "libs" / "gst_helper" / "nvevent.c"
    cflags = subprocess.run(
        ["pkg-config", "--cflags", "--libs", "gstreamer-1.0"],
        check=False,
        capture_output=True,
        text=True,
    )
    if cflags.returncode != 0:
        fail(cflags.stderr.strip() or "pkg-config gstreamer-1.0 failed")
    cmd = [
        "cc",
        "-shared",
        "-fPIC",
        "-o",
        str(out),
        str(source),
        *cflags.stdout.split(),
        "-I",
        str(REPO / "includes"),
    ]
    built = subprocess.run(cmd, check=False, capture_output=True, text=True)
    if built.returncode != 0:
        fail(built.stderr.strip() or "libnvdsgst_helper.so failed to build")
    return out


def tracker_block(lib: Path, cfg: Path) -> str:
    return (
        "    - element: nvtracker\n"
        "      properties:\n"
        f"        ll-lib-file: {lib}\n"
        f"        ll-config-file: {cfg}\n"
        "        tracker-width: 640\n"
        "        tracker-height: 384\n"
        "        display-tracking-id: 1\n"
    )


def write_module(work: Path, onnx: Path, clip: Path, tracker: str = "") -> tuple[Path, Path]:
    model_dir = work / "models" / "detector"
    model_dir.mkdir(parents=True)
    (work / "downloads").mkdir()
    link = model_dir / "yolo11n.onnx"
    link.symlink_to(onnx)
    module = work / "module.yml"
    module.write_text(
        MODULE_YAML.format(uri=clip.resolve().as_uri(), tracker=tracker),
        encoding="utf-8",
    )
    return module, work / "models"


def child_env(python: str, build: Path, helper: Path, model_path: Path, work: Path) -> dict[str, str]:
    site = subprocess.run(
        [python, "-c", "import sysconfig; print(sysconfig.get_path('purelib'))"],
        check=False,
        capture_output=True,
        text=True,
    )
    if site.returncode != 0:
        fail(site.stderr.strip() or f"{python} could not report site-packages")
    site_packages = site.stdout.strip()
    checkout = need("SAVANT_CHECKOUT")
    gst_python = need("SAVANT_GST_PYTHON")
    meta_lib = need("SAVANT_GST_META_LIB")
    env = os.environ.copy()
    env.pop("GST_PLUGIN_SYSTEM_PATH", None)
    env.pop("MAINSTREAM_NVINFER_TRACE", None)
    # Same order as tests/apps/savant_compat/run_acceptance.py: the installed
    # packages first, so the real CuPy wins over the src/bindings/cupy shim,
    # and the build's savant/ directory for the pygstsavantframemeta package.
    env["PYTHONPATH"] = os.pathsep.join(
        [site_packages, str(REPO / "src" / "bindings"), meta_lib, checkout]
    )
    env["LD_LIBRARY_PATH"] = os.pathsep.join(
        [
            str(helper.parent),
            str(build),
            meta_lib,
            str(Path(site_packages) / "savant_rs.libs"),
            "/opt/cuda/lib64",
            env.get("LD_LIBRARY_PATH", ""),
        ]
    )
    env["GST_PLUGIN_PATH"] = os.pathsep.join(
        [str(build / "gst-plugins"), gst_python, str(Path(checkout) / "gst_plugins")]
    )
    env["GST_REGISTRY_1_0"] = str(work / "gst-registry.bin")
    env["MAINSTREAM_VA_RENDER"] = "/dev/dri/renderD128"
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_MXR_CACHE"] = str(work / "mxr")
    env["MODEL_PATH"] = str(model_path)
    env["DOWNLOAD_PATH"] = str(work / "downloads")
    env["WEBSERVER_PORT"] = "18093"
    env["MODULE_NAME"] = "yolo11n_detector"
    env["LOGLEVEL"] = "INFO"
    env["ZMQ_SRC_ENDPOINT"] = f"ipc://{work / 'zmq-src'}"
    env["ZMQ_SINK_ENDPOINT"] = f"ipc://{work / 'zmq-sink'}"
    env["PYTHONUNBUFFERED"] = "1"
    return env


def capture(python: str, module: Path, env: dict[str, str], log_path: Path) -> str:
    proc = subprocess.run(
        [python, "-m", "savant.entrypoint", str(module)],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=900,
        check=False,
    )
    log_path.write_text(proc.stdout, encoding="utf-8")
    if proc.returncode != 0:
        tail = "\n".join(proc.stdout.splitlines()[-40:])
        fail(f"entrypoint exit {proc.returncode}\n{tail}")
    if "End of stream" not in proc.stdout:
        fail(f"entrypoint exit 0 without End of stream; see {log_path}")
    return proc.stdout


def primary_track_ids(text: str, console) -> list:
    """Track id of Savant's full-frame primary, one entry per frame that has one."""
    found = []
    for meta in console.extract_metas(text):
        ids = [
            obj.get("track_id")
            for obj in meta.get("objects") or []
            if isinstance(obj, dict) and obj.get("namespace") == "auto" and obj.get("label") == "frame"
        ]
        found.append(ids)
    return found


def box_iou(left: list[float], right: list[float]) -> float:
    x1, y1, width1, height1 = left
    x2, y2, width2, height2 = right
    width = max(0.0, min(x1 + width1, x2 + width2) - max(x1, x2))
    height = max(0.0, min(y1 + height1, y2 + height2) - max(y1, y2))
    intersection = width * height
    return intersection / (width1 * height1 + width2 * height2 - intersection) if intersection else 0.0


def ids_stable(rows: list[dict]) -> str:
    """Check ID persistence on projected detector frames.

    The fixture must yield at least one unambiguous same-class consecutive
    match, so an input with no tracking evidence cannot pass.
    """
    labels: dict[int, str] = {}
    for row in rows:
        seen = set()
        for obj in row["objects"]:
            tid = obj.get("track_id")
            if type(tid) is not int or tid < 0:
                return f"frame {row['frame']} has track_id {tid!r}"
            if tid in seen:
                return f"frame {row['frame']} has duplicate track_id {tid}"
            if tid in labels and labels[tid] != obj["label"]:
                return f"track {tid} changed from {labels[tid]} to {obj['label']}"
            labels[tid] = obj["label"]
            seen.add(tid)

    matches = 0
    for previous, current in zip(rows, rows[1:]):
        if current["frame"] != previous["frame"] + 1:
            continue
        # DeepStream's IoU tracker associates objects across consecutive
        # frames. Use only strong, one-to-one overlaps as test evidence.
        candidates = [
            (left["track_id"], right["track_id"])
            for left in previous["objects"]
            for right in current["objects"]
            if left["class_id"] == right["class_id"] and box_iou(left["bbox"], right["bbox"]) >= 0.5
        ]
        from_count = Counter(left for left, _ in candidates)
        to_count = Counter(right for _, right in candidates)
        for left, right in candidates:
            if from_count[left] == 1 and to_count[right] == 1:
                matches += 1
                if left != right:
                    return f"frame {current['frame']}: matched object changed track ID {left} -> {right}"
    return "" if matches else "no unambiguous consecutive tracking matches"


def summarize(rows: list[dict]) -> str:
    parts = []
    labels: set[str] = set()
    total = 0
    for row in rows:
        total += len(row["objects"])
        counts: dict[str, int] = {}
        for obj in row["objects"]:
            labels.add(obj["label"])
            counts[obj["label"]] = counts.get(obj["label"], 0) + 1
        parts.append(f"frame {row['frame']}: {counts}")
    return f"frames={len(rows)} objects={total} labels={sorted(labels)} " + "; ".join(parts)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=False)
    args = parser.parse_args()
    if os.environ.get("SAVANT_PARITY") != "1":
        skip(
            "SAVANT_PARITY is not 1: the --with-savant profile "
            "(sh scripts/gpu-host-test-env.sh --with-savant) is not installed"
        )
    if args.build is None:
        fail("--build is required when SAVANT_PARITY=1")
    build = args.build.resolve()
    tracking = os.environ.get("SAVANT_TRACKER") == "1"
    plugins = ["gstnvinfer.so", "gstnvvideoconvert.so", "gstnvmultistream.so"]
    if tracking:
        plugins.append("gstnvtracker.so")
    for name in plugins:
        if not (build / "gst-plugins" / name).is_file():
            fail(f"missing {build / 'gst-plugins' / name}")
    tracker_yaml = ""
    if tracking:
        lib = build / "libs" / "libnvds_nvmot_iou.so"
        cfg = REPO / "src" / "libs" / "tracker" / "iou" / "config_tracker_IOU.yml"
        if not lib.is_file():
            fail(f"missing {lib}")
        if not cfg.is_file():
            fail(f"missing {cfg}")
        if "nvmultiobjecttracker" in lib.name:
            fail(f"refusing closed tracker {lib.name}")
        print(f"ll-lib-file={lib}")
        print(f"ll-config-file={cfg}")
        tracker_yaml = tracker_block(lib, cfg)
    render_node()
    checkout = Path(need("SAVANT_CHECKOUT"))
    python = need("SAVANT_PYTHON")
    onnx = Path(need("SAVANT_ONNX"))
    clip = Path(need("SAVANT_CLIP"))
    for path, label in ((checkout, "SAVANT_CHECKOUT"), (onnx, "SAVANT_ONNX"), (clip, "SAVANT_CLIP")):
        if not path.exists():
            fail(f"{label} does not exist: {path}")
    print(f"SAVANT_CHECKOUT={checkout}")
    print(f"ONNX={onnx}")
    print(f"CLIP={clip}")
    console = load_console()
    work = Path(tempfile.mkdtemp(prefix="savant-parity-"))
    ok = False
    try:
        module, model_path = write_module(work, onnx, clip, tracker_yaml)
        class_by_label = console.class_map_from_module(module.read_text(encoding="utf-8"))
        if class_by_label != {"person": 0, "car": 2}:
            fail(f"module class map is {class_by_label}")
        helper = build_helper(work)
        env = child_env(python, build, helper, model_path, work)
        (work / "mxr").mkdir()
        logs = []
        for index in (1, 2):
            text = capture(python, module, env, work / f"run{index}.log")
            rows = console.project_log(
                text, class_by_label, "detector", include_track_id=tracking
            )
            if not rows or sum(len(row["objects"]) for row in rows) == 0:
                fail(f"run {index} projected no objects; see {work / f'run{index}.log'}")
            if tracking:
                unstable = ids_stable(rows)
                if unstable:
                    fail(f"run {index} id stability: {unstable}")
                primary = primary_track_ids(text, console)
                if not primary or any(ids != primary[0] or len(ids) != 1 for ids in primary):
                    fail(f"run {index} primary frame track id changed: {primary}")
                print(
                    f"run {index} track IDs stable across unambiguous consecutive matches "
                    f"primary={primary[0][0]}"
                )
            path = work / f"run{index}.jsonl"
            path.write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")
            print(f"run {index}: {summarize(rows)}")
            logs.append(path)
        proc = subprocess.run(
            [sys.executable, str(NORM), str(logs[0]), str(logs[1])],
            check=False,
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            fail(proc.stderr.strip() or f"normalize.py exit {proc.returncode}")
        for path in logs:
            print(f"--- {path.name} ---")
            print(path.read_text(encoding="utf-8"), end="")
        print("normalize: match")
        ok = True
        return 0
    finally:
        if not ok:
            print(f"workdir kept at {work}", file=sys.stderr)
        elif os.environ.get("SAVANT_PARITY_KEEP") != "1":
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
