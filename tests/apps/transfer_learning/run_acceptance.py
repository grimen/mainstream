#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""AMD acceptance for the unmodified deepstream-transfer-learning-app.

There is no skip path. The ctest launches the shipped binary with `-c`.
A missing plugin, a busy KFD, the wrong GPU, a dummy nvinfer passthrough,
or an output folder whose JPEGs and KITTI/JSON do not match the configured
save rules fails the process.
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from make_detector import BH, BW, CX, CY, INFER_H, INFER_W, build

MUX_W = 1920
MUX_H = 1080
MIN_CONFIDENCE = 0.05
MAX_CONFIDENCE = 0.95
SKIP_INTERVAL = 600
MIN_BOX = 5
REQUIRED_PLUGINS = (
    "gstnvinfer.so",
    "gstnvmultistream.so",
    "gstnvvideoconvert.so",
    "gstnvv4l2dec.so",
)
UNMODIFIED = (
    "src/apps/sample_apps/deepstream-transfer-learning-app/deepstream_transfer_learning_app_main.cpp",
    "src/apps/sample_apps/deepstream-transfer-learning-app/image_meta_consumer.cpp",
    "src/apps/sample_apps/deepstream-transfer-learning-app/image_meta_producer.cpp",
    "src/apps/sample_apps/deepstream-transfer-learning-app/capture_time_rules.cpp",
    "src/apps/sample_apps/deepstream-app/deepstream_app.c",
    "src/apps/sample_apps/deepstream-app/deepstream_app_config_parser.c",
)


def fail(message: str) -> None:
    print(f"FAIL transfer_learning_amd: {message}", file=sys.stderr)
    raise SystemExit(1)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def kfd_pids() -> set[int]:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    # fuser appends an access letter, so a live pid looks like "402743m".
    return {int(match) for match in re.findall(r"\d+", text)}


def expected_bbox() -> tuple[int, int, int, int]:
    """Integer crop the encoder takes from nvinfer's float32 net_to_frame."""
    import numpy as np

    infer_w = np.float32(INFER_W)
    infer_h = np.float32(INFER_H)
    sx = infer_w / np.float32(MUX_W)
    sy = infer_h / np.float32(MUX_H)
    left = np.float32(CX) - np.float32(BW) * np.float32(0.5)
    top = np.float32(CY) - np.float32(BH) * np.float32(0.5)
    values = (
        int(left / sx),
        int(top / sy),
        int(np.float32(BW) / sx),
        int(np.float32(BH) / sy),
    )
    if values != (800, 440, 320, 200):
        fail(f"bbox formula drifted from 800,440,320,200 to {values}")
    return values


def jpeg_size(path: Path) -> tuple[int, int]:
    data = path.read_bytes()
    if len(data) < 4 or not data.startswith(b"\xff\xd8") or not data.endswith(b"\xff\xd9"):
        fail(f"{path.name} is not a JPEG")
    index = 2
    while index + 9 < len(data):
        if data[index] != 0xFF:
            fail(f"{path.name} has a corrupt marker")
        marker = data[index + 1]
        index += 2
        if marker in (0xD8, 0xD9):
            continue
        if index + 2 > len(data):
            break
        length = int.from_bytes(data[index : index + 2], "big")
        if marker in (0xC0, 0xC1, 0xC2):
            height = int.from_bytes(data[index + 3 : index + 5], "big")
            width = int.from_bytes(data[index + 5 : index + 7], "big")
            return width, height
        index += length
    fail(f"{path.name} has no SOF dimensions")
    return (0, 0)


def decode_jpeg(path: Path) -> None:
    run = subprocess.run(
        [
            "gst-launch-1.0",
            "-q",
            "filesrc",
            f"location={path}",
            "!",
            "jpegdec",
            "!",
            "fakesink",
        ],
        capture_output=True,
        text=True,
        env={**os.environ, "GST_PLUGIN_PATH": ""},
    )
    if run.returncode != 0:
        fail(f"jpegdec rejected {path.name}: {run.stderr.strip()}")


def gpu_identity() -> str:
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
    gpus = [
        block
        for block in rocminfo.stdout.split("*******")
        if re.search(r"Device Type:\s+GPU\b", block)
    ]
    if not gpus or "gfx1100" not in gpus[0] or "0x744c" not in gpus[0].lower():
        fail("HIP device 0 is not the 7900 XT gfx1100")
    if "780M" in gpus[0] or "gfx1103" in gpus[0]:
        fail("HIP device 0 is the display GPU")
    return "\n".join(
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
    )


def linked_jpegenc(binary: Path) -> None:
    readelf = subprocess.run(["readelf", "-d", str(binary)], capture_output=True, text=True)
    if readelf.returncode != 0:
        fail(f"readelf failed on {binary}")
    needed = re.findall(r"Shared library: \[([^\]]+)\]", readelf.stdout)
    if "libnvds_batch_jpegenc.so" not in needed:
        fail(f"transfer-learning binary is not linked to libnvds_batch_jpegenc.so ({needed})")
    print("linked libnvds_batch_jpegenc.so")


def generate_clip(path: Path) -> None:
    run = subprocess.run(
        [
            "gst-launch-1.0",
            "-q",
            "videotestsrc",
            "num-buffers=12",
            "pattern=white",
            "!",
            "video/x-raw,format=I420,width=320,height=240,framerate=30/1",
            "!",
            "x264enc",
            "tune=zerolatency",
            "speed-preset=ultrafast",
            "bframes=0",
            "key-int-max=12",
            "!",
            "h264parse",
            "!",
            "mp4mux",
            "!",
            "filesink",
            f"location={path}",
        ],
        capture_output=True,
        text=True,
        env={**os.environ, "GST_PLUGIN_PATH": ""},
    )
    if run.returncode != 0 or not path.is_file() or path.stat().st_size == 0:
        fail(f"clip generation failed: {run.stderr.strip()}")


def write_configs(work: Path, model: Path, clip: Path, output: Path) -> None:
    labels = work / "labels.txt"
    labels.write_text("Vehicle\nTwoWheeler\nPerson\nRoadSign\n")
    engine = work / "detector.engine"
    infer = work / "config_infer_primary.txt"
    infer.write_text(
        "\n".join(
            [
                "[property]",
                "gpu-id=0",
                "net-scale-factor=0.00392156862745098",
                f"onnx-file={model}",
                f"model-engine-file={engine}",
                f"labelfile-path={labels}",
                "batch-size=1",
                "network-mode=0",
                "network-type=0",
                "num-detected-classes=4",
                "interval=0",
                "gie-unique-id=1",
                "process-mode=1",
                f"infer-dims=3;{INFER_H};{INFER_W}",
                "maintain-aspect-ratio=0",
                "symmetric-padding=0",
                "cluster-mode=2",
                "model-color-format=0",
                "",
                "[class-attrs-all]",
                "pre-cluster-threshold=0.2",
                "nms-iou-threshold=0.45",
                "topk=20",
                "",
            ]
        )
    )
    rules = work / "capture_time_rules.csv"
    # Header only. The parser discards that line and keeps the default
    # interval, so the save does not depend on the time of day.
    rules.write_text("start,end,interval\n")
    output.mkdir()
    app = work / "app_config.txt"
    app.write_text(
        "\n".join(
            [
                "[application]",
                "enable-perf-measurement=0",
                "",
                "[tiled-display]",
                "enable=0",
                "rows=1",
                "columns=1",
                f"width={MUX_W}",
                f"height={MUX_H}",
                "gpu-id=0",
                "",
                "[source0]",
                "enable=1",
                "type=2",
                f"uri=file://{clip}",
                "gpu-id=0",
                "cudadec-memtype=0",
                "",
                "[streammux]",
                "gpu-id=0",
                "live-source=0",
                "batch-size=1",
                "batched-push-timeout=40000",
                f"width={MUX_W}",
                f"height={MUX_H}",
                "enable-padding=0",
                "nvbuf-memory-type=0",
                "",
                "[primary-gie]",
                "enable=1",
                "gpu-id=0",
                "batch-size=1",
                "interval=0",
                "gie-unique-id=1",
                "nvbuf-memory-type=0",
                "plugin-type=0",
                f"config-file={infer}",
                "",
                "[tracker]",
                "enable=0",
                "",
                "[osd]",
                "enable=0",
                "gpu-id=0",
                "",
                "[sink0]",
                "enable=1",
                "type=1",
                "sync=0",
                "source-id=0",
                "gpu-id=0",
                "",
                "[tests]",
                "file-loop=0",
                "",
                "[img-save]",
                "enable=1",
                "gpu-id=0",
                f"output-folder-path={output}",
                "save-img-full-frame=1",
                "save-img-cropped-obj=1",
                f"frame-to-skip-rules-path={rules}",
                f"second-to-skip-interval={SKIP_INTERVAL}",
                f"min-confidence={MIN_CONFIDENCE}",
                f"max-confidence={MAX_CONFIDENCE}",
                f"min-box-width={MIN_BOX}",
                f"min-box-height={MIN_BOX}",
                "",
            ]
        )
    )


def launch(binary: Path, plugin_dir: Path, work: Path) -> str:
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["GST_PLUGIN_PATH"] = str(plugin_dir)
    env["GST_REGISTRY"] = str(work / "registry.bin")
    env["GST_DEBUG"] = "nvinfer:4"
    env["GST_DEBUG_NO_COLOR"] = "1"
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("USE_NEW_NVSTREAMMUX", None)
    env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
    lib = "/opt/rocm/lib"
    previous = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
    cache = plugin_dir.parent / "mxr-transfer_learning"
    cache.mkdir(parents=True, exist_ok=True)
    env["MAINSTREAM_MXR_CACHE"] = str(cache)
    # Leave stdin open and empty. Closing it makes kbhit() true, and the
    # unmodified app then reads a property on a null tiler.
    proc = subprocess.Popen(
        [str(binary), "-c", str(work / "app_config.txt")],
        cwd=work,
        env=env,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    saw = {"kfd": False}
    chunks: list[str] = []

    def watch_kfd() -> None:
        while proc.poll() is None:
            if proc.pid in kfd_pids():
                saw["kfd"] = True
            time.sleep(0.05)
        if proc.pid in kfd_pids():
            saw["kfd"] = True

    def read_stdout() -> None:
        chunks.append(proc.stdout.read() if proc.stdout is not None else "")

    watcher = threading.Thread(target=watch_kfd, daemon=True)
    reader = threading.Thread(target=read_stdout, daemon=True)
    watcher.start()
    reader.start()
    try:
        proc.wait(timeout=240)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        reader.join(timeout=5)
        sys.stdout.write(chunks[0] if chunks else "")
        fail("unmodified app exceeded 240s")
    reader.join(timeout=30)
    watcher.join()
    if proc.stdin is not None:
        proc.stdin.close()
    stdout = chunks[0] if chunks else ""
    if proc.returncode != 0:
        sys.stdout.write(stdout)
        fail(f"unmodified app exited {proc.returncode}")
    if not saw["kfd"]:
        sys.stdout.write(stdout)
        fail(f"app pid {proc.pid} never opened /dev/kfd")
    print(f"kfd_pid {proc.pid}")
    return stdout


def near(value: float, expected: float) -> bool:
    return abs(value - expected) < 0.51


def assert_run(log: str, work: Path, model: Path, output: Path, bbox: tuple[int, int, int, int]) -> None:
    left, top, width, height = bbox
    print(log, end="" if log.endswith("\n") else "\n")
    if "Received EOS. Exiting" not in log:
        fail("app did not report Received EOS")
    if "App run successful" not in log:
        fail("app did not report App run successful")
    if "ERROR from element" in log:
        fail("GStreamer error")
    if "dummy passthrough" in log or "trying ORT" in log:
        fail("nvinfer did not stay on the MIGraphX program")
    if "queued encode failed" in log or "Unable to create encoding context" in log:
        fail("object encoder did not accept the surface")
    if "input buffer mapinfo failed" in log:
        fail("probe buffer had no NvBufSurface")
    if "Consumer could not be started" in log or "Could not save image" in log:
        fail("image consumer did not save")
    engine = work / "detector.engine"
    if not engine.is_file() or sha256(engine) != sha256(model):
        fail("model-engine-file was not written from the MIGraphX open path")

    full_frames = sorted((output / "images").glob("*.jpg"))
    crops = sorted((output / "images_cropped").glob("*.jpg"))
    kittis = sorted((output / "labels").glob("*.txt"))
    if len(full_frames) != 1 or len(crops) != 1 or len(kittis) != 1:
        fail(
            f"save interval {SKIP_INTERVAL}s on a sub-second clip must write one of each "
            f"artifact, got full={len(full_frames)} crop={len(crops)} kitti={len(kittis)}"
        )
    full_size = jpeg_size(full_frames[0])
    crop_size = jpeg_size(crops[0])
    if full_size != (MUX_W, MUX_H):
        fail(f"full-frame JPEG {full_size} is not the {MUX_W}x{MUX_H} mux surface")
    if crop_size != (width, height):
        fail(f"crop JPEG {crop_size} is not bbox {width}x{height}")
    decode_jpeg(full_frames[0])
    decode_jpeg(crops[0])

    kitti_lines = [line for line in kittis[0].read_text().splitlines() if line.strip()]
    if len(kitti_lines) != 1:
        fail(f"KITTI file has {len(kitti_lines)} object lines")
    match = re.match(
        r"(\S+)\s+0\.0\s+3\s+0\.0\s+([0-9.eE+-]+)\s+([0-9.eE+-]+)\s+"
        r"([0-9.eE+-]+)\s+([0-9.eE+-]+)\s+0\.0\s+0\.0\s+0\.0\s+0\.0\s+0\.0\s+0\.0\s+0\.0\s*",
        kitti_lines[0],
    )
    if match is None:
        fail(f"KITTI line does not match the public contract: {kitti_lines[0]!r}")
    kitti_class, k_left, k_top, k_right, k_bottom = match.groups()
    if kitti_class != "Vehicle":
        fail(f"KITTI class is {kitti_class}")
    numbers = [float(k_left), float(k_top), float(k_right), float(k_bottom)]
    expected = [float(left), float(top), float(left + width), float(top + height)]
    if any(not near(got, want) for got, want in zip(numbers, expected)):
        fail(f"KITTI box {numbers} is not {expected}")

    meta_path = output / "metadata.json"
    try:
        meta = json.loads(meta_path.read_text())
    except json.JSONDecodeError as exc:
        fail(f"metadata.json is not readable: {exc}")
    records = meta.get("meta_array")
    if not isinstance(records, dict) or len(records) != 1:
        fail(f"metadata.json meta_array count is {records!r}")
    if meta.get("medatada_nb") != 1:
        fail(f"metadata.json count is {meta.get('medatada_nb')}")
    if abs(float(meta.get("min_confidence", -1)) - MIN_CONFIDENCE) > 1e-3:
        fail(f"metadata.json min_confidence is {meta.get('min_confidence')}")
    if abs(float(meta.get("max_confidence", -1)) - MAX_CONFIDENCE) > 1e-3:
        fail(f"metadata.json max_confidence is {meta.get('max_confidence')}")
    record = next(iter(records.values()))
    confidence = float(record["confidence"])
    if not (MIN_CONFIDENCE < confidence < MAX_CONFIDENCE):
        fail(f"confidence {confidence} is outside ({MIN_CONFIDENCE}, {MAX_CONFIDENCE})")
    if int(record["within_confidence"]) != 1:
        fail(f"within_confidence is {record['within_confidence']}")
    if record.get("class_name") != "Vehicle" or int(record["class_id"]) != 0:
        fail(f"JSON class is {record.get('class_id')} {record.get('class_name')}")
    if int(record["video_stream_nb"]) != 0:
        fail(f"JSON stream is {record['video_stream_nb']}")
    json_box = (
        float(record["img_left"]),
        float(record["img_top"]),
        float(record["img_left"]) + float(record["img_width"]),
        float(record["img_top"]) + float(record["img_height"]),
    )
    if any(not near(got, want) for got, want in zip(json_box, expected)):
        fail(f"JSON box {json_box} is not {expected}")
    full_saved = Path(record["image_full_frame_path_saved"])
    crop_saved = Path(record["image_cropped_obj_path_saved"])
    if full_saved != full_frames[0] or crop_saved != crops[0]:
        fail(f"JSON paths {full_saved} {crop_saved} are not the written JPEGs")
    if full_saved.stem + ".txt" != kittis[0].name:
        fail(f"KITTI name {kittis[0].name} does not match the full-frame stem {full_saved.stem}")

    csv_lines = (output / "metadata.csv").read_text().splitlines()
    if len(csv_lines) != 2 or not csv_lines[0].startswith("class_id,class_name,"):
        fail(f"metadata.csv does not have a header and one object row: {csv_lines!r}")
    csv_fields = csv_lines[1].split(",")
    if len(csv_fields) < 4 or csv_fields[1] != "Vehicle" or csv_fields[3] != "1":
        fail(f"metadata.csv row is not the one vehicle: {csv_lines[1]!r}")
    csv_confidence = float(csv_fields[2])
    if abs(csv_confidence - confidence) > 1e-4:
        fail(f"CSV confidence {csv_confidence} does not match JSON {confidence}")

    print(
        f"transfer_learning_amd PASS full=1 crop=1 kitti=1 json=1 csv=1 "
        f"bbox={left},{top},{width}x{height} confidence={confidence:.4f} "
        f"device=1002:744c gfx1100 renderD128"
    )


def main() -> None:
    if len(sys.argv) != 4:
        fail("usage: run_acceptance.py BINARY PLUGIN_DIR REPO")
    binary = Path(sys.argv[1])
    plugin_dir = Path(sys.argv[2])
    repo = Path(sys.argv[3])
    if not binary.is_file():
        fail(f"missing app binary {binary}")
    for relative in UNMODIFIED:
        path = repo / relative
        if not path.is_file():
            fail(f"missing unmodified app source {path}")
        print(f"app_source_sha256 {relative} {sha256(path)}")
    for name in REQUIRED_PLUGINS:
        if not (plugin_dir / name).is_file():
            fail(f"required plugin absent: {plugin_dir / name}")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if os.environ.get("HIP_VISIBLE_DEVICES") not in (None, ""):
        fail("parent ctest must not set HIP_VISIBLE_DEVICES")
    if kfd_pids():
        fail("a KFD process is already using the GPU")
    print(gpu_identity())
    linked_jpegenc(binary)
    bbox = expected_bbox()
    with tempfile.TemporaryDirectory(prefix="transfer_learning-") as temp:
        work = Path(temp)
        model = work / "detector.onnx"
        import onnx

        onnx.save(build(), model)
        clip = work / "clip.mp4"
        generate_clip(clip)
        output = work / "output"
        write_configs(work, model, clip, output)
        log = launch(binary, plugin_dir, work)
        assert_run(log, work, model, output, bbox)


if __name__ == "__main__":
    main()
