#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Pin open TAO fixtures from parser math, before any GPU acceptance run.

The ONNX files are not NGC downloads and are not produced by torch. Each graph
keeps one input element live and adds it, times zero, to a constant tensor.
Expected boxes, the class label, mask coverage, the plate string, and the pose
class come from the same expressions the parsers use. Do not re-run this after
a counting GPU log, and do not edit the manifest expected values to match a
GPU log.
"""

from __future__ import annotations

import hashlib
import json
import subprocess
import sys
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

FIXTURE = Path(__file__).resolve().parent
ROOT = FIXTURE.parents[2]
OPSET = 13
BIN = "build/host/tests/apps/tao_app_suite"
CONFIG = "tests/fixtures/tao_app_suite/configs"
LAUNCH = "tests/apps/tao_app_suite/py_launch.py"

CLASS_SCORES = np.array([0.05, 0.95], np.float32)
CLASS_NAMES = ["other", "vehicle"]
SEG_VALUES = np.array([1, 0, 0, 1], np.float32)
PLATE_ALPHABET = ["A", "B", "C", "1", "2", "3"]
PLATE_INDICES = [0, 1, 2, 3, 4, 5]
POSE_LOGITS = np.array([0, 0, 0, 4, 0, 0], np.float32)
POSE_NAMES = ["sitting_down", "getting_up", "sitting", "standing", "walking", "jumping"]
DET_CX = np.float32(2)
DET_CY = np.float32(3)
DET_BW = np.float32(2)
DET_BH = np.float32(2)
DET_SCORE = np.float32(0.95)
INFER_W = np.float32(192)
INFER_H = np.float32(108)


def class_label_from_scores(scores, names) -> str:
    """Built-in classifier: argmax, first label wins a tie (strict >)."""
    values = np.asarray(scores, np.float32)
    best = 0
    best_score = np.float32(-1e30)
    for index, score in enumerate(values):
        if score > best_score:
            best_score = score
            best = index
    return names[best]


def mask_coverage_from_values(values, threshold=0.5) -> float:
    """Fraction of samples >= segmentation-threshold. A 2x2 checker is 0.5."""
    samples = np.asarray(values, np.float32)
    hot = int(np.count_nonzero(samples >= np.float32(threshold)))
    return hot / samples.size


def plate_from_indices(indices, alphabet) -> str:
    """NvDsInferParseCustomNVPlate collapse: drop repeats, blank is len(dict)."""
    blank = len(alphabet)
    pieces = []
    prev = 100
    valid = 0
    for seq_id, curr in enumerate(indices):
        if curr < 0 or curr > blank:
            continue
        take = False
        if seq_id == 0:
            prev = curr
            pieces.append(curr)
            take = curr != blank
        elif curr != prev:
            pieces.append(curr)
            take = curr != blank
            prev = curr
        else:
            prev = curr
        if take:
            valid += 1
    if valid < 3:
        return ""
    return "".join(alphabet[item] for item in pieces if item != blank)


def pose_class_from_logits(logits, threshold=0.0) -> str:
    """NvDsParseCustomPoseClassification softmax, threshold default 0."""
    values = np.asarray(logits, np.float32)
    exponents = np.exp(values)
    probabilities = exponents / np.sum(exponents)
    best = None
    best_p = np.float32(0)
    limit = np.float32(threshold)
    for index, probability in enumerate(probabilities):
        if probability > limit and probability > best_p:
            best_p = np.float32(probability)
            best = index
    if best is None:
        raise ValueError("pose parser would emit no class")
    return POSE_NAMES[best]


CLASS_LABEL = class_label_from_scores(CLASS_SCORES, CLASS_NAMES)
MASK_COVERAGE = mask_coverage_from_values(SEG_VALUES)
PLATE = plate_from_indices(PLATE_INDICES, PLATE_ALPHABET)
POSE_CLASS = pose_class_from_logits(POSE_LOGITS)


def _json_num(value):
    number = float(np.float32(value))
    as_int = int(round(number))
    if number == as_int:
        return as_int
    return number


def det_frame_box(frame_w: int, frame_h: int) -> list[list[int | float]]:
    """YOLO decode of cx=2,cy=3,bw=2,bh=2 with maintain-aspect-ratio off.

    sx = infer_w/frame_w and sy = infer_h/frame_h in float32, matching
    net_to_frame. The probe reports left, top, left+width, top+height.
    """
    fw = np.float32(frame_w)
    fh = np.float32(frame_h)
    left_net = DET_CX - DET_BW * np.float32(0.5)
    top_net = DET_CY - DET_BH * np.float32(0.5)
    sx = INFER_W / fw
    sy = INFER_H / fh
    left = np.float32(left_net / sx)
    top = np.float32(top_net / sy)
    width = np.float32(DET_BW / sx)
    height = np.float32(DET_BH / sy)
    return [[
        _json_num(left),
        _json_num(top),
        _json_num(left + width),
        _json_num(top + height),
    ]]


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def live_constant_model(graph_name: str, input_shape: list[int], outputs: list[tuple[str, np.ndarray]]):
    rank = len(input_shape)
    nodes = []
    initializers = []
    for out_name, values in outputs:
        values = np.asarray(values, np.float32)
        prefix = out_name
        nodes.extend([
            helper.make_node(
                "Slice",
                [ "input", f"{prefix}_starts", f"{prefix}_ends", f"{prefix}_axes", f"{prefix}_steps"],
                [f"{prefix}_cell"],
            ),
            helper.make_node(
                "ReduceSum",
                [f"{prefix}_cell", f"{prefix}_reduce"],
                [f"{prefix}_total"],
                keepdims=0,
            ),
            helper.make_node("Mul", [f"{prefix}_total", f"{prefix}_zero"], [f"{prefix}_delta"]),
            helper.make_node("Add", [f"{prefix}_const", f"{prefix}_delta"], [out_name]),
        ])
        initializers.extend([
            numpy_helper.from_array(np.zeros(rank, np.int64), f"{prefix}_starts"),
            numpy_helper.from_array(np.ones(rank, np.int64), f"{prefix}_ends"),
            numpy_helper.from_array(np.arange(rank, dtype=np.int64), f"{prefix}_axes"),
            numpy_helper.from_array(np.ones(rank, np.int64), f"{prefix}_steps"),
            numpy_helper.from_array(np.arange(rank, dtype=np.int64), f"{prefix}_reduce"),
            numpy_helper.from_array(np.array(0.0, np.float32), f"{prefix}_zero"),
            numpy_helper.from_array(values, f"{prefix}_const"),
        ])
    graph = helper.make_graph(
        nodes,
        graph_name,
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, input_shape)],
        [
            helper.make_tensor_value_info(name, TensorProto.FLOAT, list(np.asarray(values).shape))
            for name, values in outputs
        ],
        initializers,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    return model


def save_model(path: Path, model) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    onnx.save(model, path)


def nvinfer(body: str) -> str:
    return (
        "# SPDX-License-Identifier: Apache-2.0\n"
        "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
        "# Open fixture. Paths are relative to this file's directory.\n\n"
        "[property]\n"
        "gpu-id=0\n"
        "net-scale-factor=1\n"
        "model-color-format=0\n"
        "batch-size=1\n"
        "network-mode=0\n"
        "interval=0\n"
        "cluster-mode=4\n"
        "maintain-aspect-ratio=0\n"
        "output-tensor-meta=0\n"
        "input-tensor-meta=0\n"
        f"{body.rstrip()}\n\n"
        "[class-attrs-all]\n"
        "pre-cluster-threshold=0.2\n"
        "topk=20\n"
    )


def write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def compile_so(
    output: Path,
    sources: list[Path],
    cflags: list[str] | None = None,
    libs: list[str] | None = None,
) -> None:
    command = ["g++", "-shared", "-fPIC", "-std=c++17", "-I", str(ROOT / "includes")]
    command.extend(cflags or [])
    command.extend(str(source) for source in sources)
    command.extend(["-o", str(output)])
    command.extend(libs or [])
    subprocess.run(command, check=True)


def require_symbol(path: Path, symbol: str) -> None:
    listing = subprocess.check_output(["nm", "-D", "--defined-only", str(path)], text=True)
    if symbol not in listing:
        raise SystemExit(f"{path.name} missing {symbol}")


def pin(path: Path) -> dict:
    relative = path.resolve().relative_to(ROOT.resolve())
    return {"path": relative.as_posix(), "sha256": sha256(path)}


def py_cmd(app_dir: str, script: str, *args: str, show_mask: bool = False, child_chdir: str | None = None):
    command = ["python3", LAUNCH]
    if show_mask:
        command.append("--show-mask")
    command.extend(["--app-dir", app_dir])
    if child_chdir:
        command.extend(["--child-chdir", child_chdir])
    command.append("--")
    command.append(script)
    command.extend(args)
    return command


def main() -> None:
    box_1080 = det_frame_box(1920, 1080)
    box_720 = det_frame_box(1280, 720)
    if box_1080 != [[10, 20, 30, 40]]:
        raise SystemExit(f"1920x1080 detector box is not the float32 integers: {box_1080}")
    if CLASS_LABEL != "vehicle" or MASK_COVERAGE != 0.5 or PLATE != "ABC123" or POSE_CLASS != "standing":
        raise SystemExit(
            f"parser math drifted: {CLASS_LABEL} {MASK_COVERAGE} {PLATE} {POSE_CLASS}"
        )

    manifest_path = FIXTURE / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    for name, spec in manifest["variants"].items():
        source = ROOT / spec["source"]
        actual = sha256(source)
        if actual != spec["source_sha256"]:
            raise SystemExit(f"{name} source hash drifted: {actual}")

    models = FIXTURE / "models"
    det = live_constant_model(
        "tao474_det",
        [1, 3, 108, 192],
        [("boxes", np.array([DET_CX, DET_CY, DET_BW, DET_BH, DET_SCORE], np.float32).reshape(1, 5, 1))],
    )
    cls = live_constant_model("tao474_cls", [1, 3, 8, 8], [("scores", CLASS_SCORES.reshape(1, 2))])
    seg = live_constant_model(
        "tao474_seg",
        [1, 3, 2, 2],
        [("seg", SEG_VALUES.reshape(1, 1, 2, 2))],
    )
    inst = live_constant_model(
        "tao474_inst",
        [1, 3, 64, 64],
        [("mask", SEG_VALUES.reshape(1, 4))],
    )
    pose = live_constant_model(
        "tao474_pose",
        [1, 3, 8, 8],
        [("logits", POSE_LOGITS.reshape(1, 6, 1, 1))],
    )
    lpr = live_constant_model(
        "tao474_lpr",
        [1, 3, 16, 24],
        [
            ("conf", np.full((1, 6), 0.9, np.float32)),
            ("idx", np.array(PLATE_INDICES, np.float32).reshape(1, 6)),
        ],
    )
    model_paths = {
        "det_box.onnx": det,
        "cls_vehicle.onnx": cls,
        "seg_checker.onnx": seg,
        "inst_mask.onnx": inst,
        "pose_standing.onnx": pose,
        "lpr_abc123.onnx": lpr,
    }
    for filename, model in model_paths.items():
        save_model(models / filename, model)

    labels = FIXTURE / "labels" / "vehicle.txt"
    write_text(labels, "other\nvehicle\n")
    dictionary = FIXTURE / "dict.txt"
    write_text(dictionary, "".join(f"{line}\n" for line in PLATE_ALPHABET))

    media = FIXTURE / "media" / "tao474.mp4"
    media.parent.mkdir(parents=True, exist_ok=True)
    frames = np.random.default_rng(474).integers(0, 256, size=(8, 64, 64, 3), dtype=np.uint8)
    subprocess.run(
        [
            "ffmpeg", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", "64x64", "-r", "8",
            "-i", "pipe:0", "-c:v", "libx264", "-pix_fmt", "yuv420p",
            "-x264-params", "bframes=0", "-bitexact", "-map_metadata", "-1", str(media),
        ],
        input=frames.tobytes(),
        check=True,
        capture_output=True,
    )
    media_uri = media.resolve().as_uri()
    media_fs = str(media.resolve())

    gst_cflags = subprocess.check_output(
        ["pkg-config", "--cflags", "gstreamer-1.0", "gstreamer-base-1.0"], text=True
    ).split()
    gst_libs = subprocess.check_output(
        ["pkg-config", "--libs", "gstreamer-1.0", "gstreamer-base-1.0"], text=True
    ).split()
    compile_so(FIXTURE / "libnvdsinfer_seg_open.so", [FIXTURE / "parsers" / "seg_open.cpp"])
    compile_so(FIXTURE / "libnvdsinfer_instance_open.so", [FIXTURE / "parsers" / "instance_open.cpp"])
    compile_so(
        FIXTURE / "libnvdsinfer_pose_open.so",
        [
            ROOT
            / "src/apps/tao_apps/apps/tao_others/deepstream-pose-classification/infer_pose_classification_parser/infer_pose_classification_parser.cpp"
        ],
    )
    compile_so(
        FIXTURE / "libnvdsinfer_lpr_open.so",
        [
            ROOT
            / "src/apps/tao_apps/apps/tao_others/deepstream_lpr_app/nvinfer_custom_lpr_parser/nvinfer_custom_lpr_parser.cpp"
        ],
    )
    compile_so(
        FIXTURE / "libtao_app_suite_probe.so",
        [ROOT / "tests/apps/tao_app_suite/tao_probe.cpp"],
        gst_cflags,
        [*gst_libs, "-ldl"],
    )
    compile_so(
        FIXTURE / "libpostprocess_tao474.so",
        [FIXTURE / "parsers" / "postprocess_open.cpp"],
        [*gst_cflags, "-I", str(ROOT / "src/gst-plugins/gst-nvdspostprocess/includes")],
        gst_libs,
    )

    require_symbol(FIXTURE / "libnvdsinfer_seg_open.so", "NvDsInferParseCustomSegOpen")
    require_symbol(FIXTURE / "libnvdsinfer_instance_open.so", "NvDsInferParseCustomInstanceOpen")
    require_symbol(FIXTURE / "libnvdsinfer_pose_open.so", "NvDsParseCustomPoseClassification")
    require_symbol(FIXTURE / "libnvdsinfer_lpr_open.so", "NvDsInferParseCustomNVPlate")
    require_symbol(FIXTURE / "libtao_app_suite_probe.so", "gst_element_factory_make")
    require_symbol(FIXTURE / "libtao_app_suite_probe.so", "gst_parse_launchv")
    require_symbol(FIXTURE / "libpostprocess_tao474.so", "CreateCustomAlgoCtx")

    configs = FIXTURE / "configs"
    write_text(configs / "det_pgie.txt", nvinfer(
        "onnx-file=../models/det_box.onnx\n"
        "labelfile-path=../labels/vehicle.txt\n"
        "network-type=0\n"
        "num-detected-classes=1\n"
        "infer-dims=3;108;192\n"
        "process-mode=1\n"
        "gie-unique-id=1"
    ))
    write_text(configs / "cls_pgie.txt", nvinfer(
        "onnx-file=../models/cls_vehicle.onnx\n"
        "labelfile-path=../labels/vehicle.txt\n"
        "network-type=1\n"
        "num-detected-classes=2\n"
        "infer-dims=3;8;8\n"
        "classifier-threshold=0\n"
        "process-mode=1\n"
        "gie-unique-id=1"
    ))
    write_text(configs / "seg_pgie.txt", nvinfer(
        "onnx-file=../models/seg_checker.onnx\n"
        "network-type=2\n"
        "num-detected-classes=2\n"
        "infer-dims=3;2;2\n"
        "segmentation-threshold=0.5\n"
        "custom-lib-path=../libnvdsinfer_seg_open.so\n"
        "parse-segmentation-func-name=NvDsInferParseCustomSegOpen\n"
        "process-mode=1\n"
        "gie-unique-id=1"
    ))
    write_text(configs / "inst_pgie.txt", nvinfer(
        "onnx-file=../models/inst_mask.onnx\n"
        "network-type=3\n"
        "output-instance-mask=1\n"
        "num-detected-classes=1\n"
        "infer-dims=3;64;64\n"
        "segmentation-threshold=0.5\n"
        "custom-lib-path=../libnvdsinfer_instance_open.so\n"
        "parse-bbox-instance-mask-func-name=NvDsInferParseCustomInstanceOpen\n"
        "process-mode=1\n"
        "gie-unique-id=1"
    ))
    write_text(configs / "sgie_dummy_det.txt", nvinfer(
        "onnx-file=../models/cls_vehicle.onnx\n"
        "network-type=0\n"
        "num-detected-classes=1\n"
        "infer-dims=3;8;8\n"
        "process-mode=2\n"
        "operate-on-gie-id=1\n"
        "operate-on-class-ids=0\n"
        "gie-unique-id=2"
    ))
    write_text(configs / "pose_sgie.txt", nvinfer(
        "onnx-file=../models/pose_standing.onnx\n"
        "network-type=1\n"
        "infer-dims=3;8;8\n"
        "classifier-threshold=0\n"
        "custom-lib-path=../libnvdsinfer_pose_open.so\n"
        "parse-classifier-func-name=NvDsParseCustomPoseClassification\n"
        "process-mode=2\n"
        "operate-on-gie-id=1\n"
        "operate-on-class-ids=0\n"
        "gie-unique-id=3"
    ))
    write_text(configs / "lpr_sgie.txt", nvinfer(
        "onnx-file=../models/lpr_abc123.onnx\n"
        "network-type=1\n"
        "infer-dims=3;16;24\n"
        "classifier-threshold=0\n"
        "custom-lib-path=../libnvdsinfer_lpr_open.so\n"
        "parse-classifier-func-name=NvDsInferParseCustomNVPlate\n"
        "process-mode=2\n"
        "operate-on-gie-id=1\n"
        "operate-on-class-ids=0\n"
        "gie-unique-id=3"
    ))
    write_text(configs / "preprocess_frame.txt",
        "# SPDX-License-Identifier: Apache-2.0\n"
        "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
        "# Frame preprocess at the mux size. nvinfer keeps input-tensor-meta off,\n"
        "# so this element must not replace the 192/1920 detector scale.\n\n"
        "[property]\n"
        "enable=1\n"
        "target-unique-ids=1\n"
        "network-input-order=0\n"
        "process-on-frame=1\n"
        "unique-id=5\n"
        "gpu-id=0\n"
        "maintain-aspect-ratio=0\n"
        "symmetric-padding=0\n"
        "processing-width=1920\n"
        "processing-height=1080\n"
        "network-input-shape=1;3;1080;1920\n"
        "network-color-format=0\n"
        "tensor-data-type=0\n"
        "tensor-name=input\n"
        "custom-lib-path=../libnvdspreprocess_tao474.so\n"
        "custom-tensor-preparation-function=CustomTensorPreparation\n"
    )
    write_text(configs / "pose_preprocess.txt",
        "# SPDX-License-Identifier: Apache-2.0\n"
        "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
        "# Pose apps enlarge 1280x720 by PAD_DIM 128 before the detector.\n\n"
        "[property]\n"
        "enable=1\n"
        "target-unique-ids=1\n"
        "network-input-order=0\n"
        "process-on-frame=1\n"
        "unique-id=5\n"
        "gpu-id=0\n"
        "maintain-aspect-ratio=0\n"
        "symmetric-padding=0\n"
        "processing-width=1536\n"
        "processing-height=976\n"
        "network-input-shape=1;3;976;1536\n"
        "network-color-format=0\n"
        "tensor-data-type=0\n"
        "tensor-name=input\n"
        "custom-lib-path=../libnvdspreprocess_tao474.so\n"
        "custom-tensor-preparation-function=CustomTensorPreparation\n"
    )
    write_text(configs / "pose_postprocess.txt",
        "# SPDX-License-Identifier: Apache-2.0\n"
        "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
        "# GKeyFile rejects a key that sits outside a group.\n"
        "[property]\n"
        "enable=1\n"
    )
    write_text(configs / "c_mdx.txt",
        "# SPDX-License-Identifier: Apache-2.0\n"
        "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
        "[application]\n"
        "enable-perf-measurement=0\n"
        "perf-measurement-interval-sec=5\n\n"
        "[tiled-display]\n"
        "enable=0\n"
        "rows=1\n"
        "columns=1\n"
        "width=1920\n"
        "height=1080\n"
        "gpu-id=0\n\n"
        "[source0]\n"
        "enable=1\n"
        "type=2\n"
        f"uri={media_uri}\n"
        "num-sources=1\n"
        "gpu-id=0\n\n"
        "[sink0]\n"
        "enable=1\n"
        "type=1\n"
        "sync=0\n"
        "source-id=0\n"
        "gpu-id=0\n\n"
        "[osd]\n"
        "enable=0\n"
        "gpu-id=0\n\n"
        "[streammux]\n"
        "gpu-id=0\n"
        "live-source=0\n"
        "batch-size=1\n"
        "batched-push-timeout=40000\n"
        "width=1920\n"
        "height=1080\n"
        "enable-padding=0\n"
        "nvbuf-memory-type=0\n\n"
        "[primary-gie]\n"
        "enable=1\n"
        "gpu-id=0\n"
        "batch-size=1\n"
        "bbox-border-color0=0;1;0;1\n"
        "gie-unique-id=1\n"
        "plugin-type=0\n"
        "config-file=det_pgie.txt\n"
    )
    csv_path = configs / "py_mdx_sources.csv"
    write_text(csv_path, f"a,b,uri\n0,0,{media_uri}\n")

    def yaml_quote(value: str) -> str:
        return json.dumps(value)

    pose_yaml = (
        "# SPDX-License-Identifier: Apache-2.0\n"
        "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
        "source-list:\n"
        f"  list: {yaml_quote(media_uri)}\n"
        "streammux:\n"
        "  width: 1280\n"
        "  height: 720\n"
        "  batch-size: 1\n"
        "  batched-push-timeout: 40000\n"
        "tracker:\n"
        "  enable: 1\n"
        "  tracker-width: 640\n"
        "  tracker-height: 384\n"
        "  gpu-id: 0\n"
        "primary-gie:\n"
        "  plugin-type: 0\n"
        "  unique-id: 1\n"
        "  config-file-path: det_pgie.txt\n"
        "secondary-gie0:\n"
        "  plugin-type: 0\n"
        "  unique-id: 2\n"
        "  config-file-path: sgie_dummy_det.txt\n"
        "secondary-postprocess0:\n"
        "  config-file-path: pose_postprocess.txt\n"
        "  lib-name: ../libpostprocess_tao474.so\n"
        "secondary-preprocess1:\n"
        "  config-file-path: pose_preprocess.txt\n"
        "secondary-gie1:\n"
        "  plugin-type: 0\n"
        "  unique-id: 3\n"
        "  config-file-path: pose_sgie.txt\n"
        "sink:\n"
        "  sink-type: 0\n"
        "  enc-type: 1\n"
        "sink0:\n"
        "  enable: 0\n"
        "sink1:\n"
        "  enable: 0\n"
        "sink2:\n"
        "  enable: 0\n"
        "analytics:\n"
        "  enable: 0\n"
    )
    write_text(configs / "pose.yml", pose_yaml)

    def detection_yaml(stream_w: int, stream_h: int, infer: str) -> str:
        return (
            "# SPDX-License-Identifier: Apache-2.0\n"
            "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
            "source-list:\n"
            f"  list: {yaml_quote(media_uri)}\n"
            "streammux:\n"
            f"  width: {stream_w}\n"
            f"  height: {stream_h}\n"
            "  batch-size: 1\n"
            "  batched-push-timeout: 40000\n"
            "primary-gie:\n"
            "  plugin-type: 0\n"
            f"  config-file-path: {infer}\n"
            "eglsink:\n"
            "  enable: 0\n"
            "filesink:\n"
            "  enable: 0\n"
            "fakesink:\n"
            "  enable: 1\n"
        )

    write_text(configs / "py_detection.yml", detection_yaml(1920, 1080, "det_pgie.txt"))
    write_text(configs / "py_instance.yml", detection_yaml(64, 64, "inst_pgie.txt"))
    write_text(configs / "py_segmentation.yml",
        "# SPDX-License-Identifier: Apache-2.0\n"
        "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
        "source-list:\n"
        f"  list: {yaml_quote(media_uri)}\n"
        "streammux:\n"
        "  width: 1280\n"
        "  height: 720\n"
        "  batch-size: 1\n"
        "  batched-push-timeout: 40000\n"
        "primary-gie:\n"
        "  plugin-type: 0\n"
        "  config-file-path: seg_pgie.txt\n"
        "segvisual:\n"
        "  width: 1280\n"
        "  height: 720\n"
        "  alpha: 0.5\n"
        "eglsink:\n"
        "  enable: 0\n"
        "filesink:\n"
        "  enable: 0\n"
        "fakesink:\n"
        "  enable: 1\n"
    )
    write_text(configs / "py_mdx.yml",
        "# SPDX-License-Identifier: Apache-2.0\n"
        "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
        "source:\n"
        "  csv-file-path: py_mdx_sources.csv\n"
        "primary-gie:\n"
        "  plugin-type: 0\n"
        "  config-file: det_pgie.txt\n"
        "tracker:\n"
        "  enable: 1\n"
        "  tracker-width: 640\n"
        "  tracker-height: 384\n"
        "  gpu-id: 0\n"
        "secondary-gie0:\n"
        "  plugin-type: 0\n"
        "  config-file: sgie_dummy_det.txt\n"
        "sink0:\n"
        "  enable: 1\n"
        "  type: 1\n"
        "sink1:\n"
        "  enable: 0\n"
        "sink2:\n"
        "  enable: 0\n"
    )

    def lpr_yaml(source: str) -> str:
        return (
            "# SPDX-License-Identifier: Apache-2.0\n"
            "# SPDX-FileCopyrightText: 2026 mainstream contributors\n"
            "source-list:\n"
            f"  list: {yaml_quote(source)}\n"
            "analytics:\n"
            "  enable: 0\n"
            "output:\n"
            "  type: 2\n"
            "  enc-type: 1\n"
            "  bitrate: 2000000\n"
            "  filename: tao474-lpr\n"
            "primary-gie:\n"
            "  plugin-type: 0\n"
            "  unique-id: 1\n"
            "  config-file-path: det_pgie.txt\n"
            "secondary-gie0:\n"
            "  plugin-type: 0\n"
            "  unique-id: 2\n"
            "  process-mode: 2\n"
            "  config-file-path: sgie_dummy_det.txt\n"
            "secondary-gie1:\n"
            "  plugin-type: 0\n"
            "  unique-id: 3\n"
            "  process-mode: 2\n"
            "  config-file-path: lpr_sgie.txt\n"
            "tracker:\n"
            "  tracker-width: 640\n"
            "  tracker-height: 384\n"
            "  gpu-id: 0\n"
            "sink0:\n"
            "  enable: 0\n"
            "sink1:\n"
            "  enable: 0\n"
            "sink2:\n"
            "  enable: 0\n"
        )

    write_text(configs / "c_lpr.yml", lpr_yaml(media_fs))
    write_text(configs / "py_lpr.yml", lpr_yaml(media_uri))

    model_file = {
        "c_detection": models / "det_box.onnx",
        "c_classifier": models / "cls_vehicle.onnx",
        "c_segmentation": models / "seg_checker.onnx",
        "c_mdx": models / "det_box.onnx",
        "c_pose": models / "pose_standing.onnx",
        "c_preprocessing": models / "det_box.onnx",
        "c_lpr": models / "lpr_abc123.onnx",
        "py_detection": models / "det_box.onnx",
        "py_instance_segmentation": models / "inst_mask.onnx",
        "py_segmentation": models / "seg_checker.onnx",
        "py_mdx": models / "det_box.onnx",
        "py_pose": models / "pose_standing.onnx",
        "py_lpr": models / "lpr_abc123.onnx",
    }
    config_file = {
        "c_detection": configs / "det_pgie.txt",
        "c_classifier": configs / "cls_pgie.txt",
        "c_segmentation": configs / "seg_pgie.txt",
        "c_mdx": configs / "c_mdx.txt",
        "c_pose": configs / "pose.yml",
        "c_preprocessing": configs / "preprocess_frame.txt",
        "c_lpr": configs / "c_lpr.yml",
        "py_detection": configs / "py_detection.yml",
        "py_instance_segmentation": configs / "py_instance.yml",
        "py_segmentation": configs / "py_segmentation.yml",
        "py_mdx": configs / "py_mdx.yml",
        "py_pose": configs / "pose.yml",
        "py_lpr": configs / "py_lpr.yml",
    }
    expected = {
        "c_detection": box_1080,
        "c_classifier": CLASS_LABEL,
        "c_segmentation": MASK_COVERAGE,
        "c_mdx": box_1080,
        "c_pose": POSE_CLASS,
        "c_preprocessing": box_1080,
        "c_lpr": PLATE,
        "py_detection": box_1080,
        "py_instance_segmentation": MASK_COVERAGE,
        "py_segmentation": MASK_COVERAGE,
        "py_mdx": box_720,
        "py_pose": POSE_CLASS,
        "py_lpr": PLATE,
    }
    det_py = "src/apps/tao_apps/pysm-apps/tao_detection"
    seg_py = "src/apps/tao_apps/pysm-apps/tao_segmentation"
    mdx_py = "src/apps/tao_apps/pysm-apps/tao_others/deepstream-mdx-perception-app"
    pose_py = "src/apps/tao_apps/pysm-apps/tao_others/deepstream-pose-classification"
    lpr_py = "src/apps/tao_apps/pysm-apps/tao_others/deepstream_lpr_app"
    commands = {
        "c_detection": [f"{BIN}/ds-tao-detection", "-c", f"{CONFIG}/det_pgie.txt", "-i", media_uri, "-f"],
        "c_classifier": [f"{BIN}/ds-tao-classifier", "-c", f"{CONFIG}/cls_pgie.txt", "-i", media_uri, "-f"],
        "c_segmentation": [f"{BIN}/ds-tao-segmentation", "-c", f"{CONFIG}/seg_pgie.txt", "-i", media_uri, "-f"],
        "c_mdx": [f"{BIN}/deepstream-mdx-perception-app", "-c", f"{CONFIG}/c_mdx.txt"],
        "c_pose": [f"{BIN}/deepstream-pose-classification-app", f"{CONFIG}/pose.yml"],
        "c_preprocessing": [
            "/usr/bin/gst-launch-1.0", "-e",
            "filesrc", f"location={media_fs}", "!", "qtdemux", "!", "h264parse", "!",
            "avdec_h264", "!", "videoconvert", "!", "videoscale", "!",
            "video/x-raw,format=RGBA,width=1920,height=1080", "!",
            "nvdspreprocess", f"config-file={configs / 'preprocess_frame.txt'}", "!",
            "nvinfer", f"config-file-path={configs / 'det_pgie.txt'}", "!",
            "fakesink", "sync=false",
        ],
        "c_lpr": [
            "python3", LAUNCH, "--chdir", "tests/fixtures/tao_app_suite", "--exec", "--",
            f"{BIN}/deepstream-lpr-app", "configs/c_lpr.yml",
        ],
        "py_detection": py_cmd(det_py, f"{det_py}/deepstream_det_app.py", f"{CONFIG}/py_detection.yml"),
        "py_instance_segmentation": py_cmd(
            det_py, f"{det_py}/deepstream_det_app.py", f"{CONFIG}/py_instance.yml", show_mask=True
        ),
        "py_segmentation": py_cmd(seg_py, f"{seg_py}/deepstream_seg_app.py", f"{CONFIG}/py_segmentation.yml"),
        "py_mdx": py_cmd(
            mdx_py, f"{mdx_py}/deepstream_mdx_perception_app.py", f"{CONFIG}/py_mdx.yml", "embedding"
        ),
        "py_pose": py_cmd(pose_py, f"{pose_py}/deepstream_pose_classification_app.py", f"{CONFIG}/pose.yml"),
        "py_lpr": py_cmd(
            lpr_py, f"{lpr_py}/deepstream_lpr_app.py", f"{CONFIG}/py_lpr.yml",
            child_chdir="tests/fixtures/tao_app_suite",
        ),
    }
    shared_inputs = {
        "c_detection": [labels],
        "c_classifier": [labels],
        "c_segmentation": [FIXTURE / "libnvdsinfer_seg_open.so"],
        "c_mdx": [labels, configs / "det_pgie.txt"],
        "c_pose": [
            models / "det_box.onnx", models / "cls_vehicle.onnx", labels,
            configs / "det_pgie.txt", configs / "sgie_dummy_det.txt", configs / "pose_sgie.txt",
            configs / "pose_preprocess.txt", configs / "pose_postprocess.txt",
            FIXTURE / "libnvdsinfer_pose_open.so", FIXTURE / "libpostprocess_tao474.so",
        ],
        "c_preprocessing": [labels, configs / "det_pgie.txt"],
        "c_lpr": [
            models / "det_box.onnx", models / "cls_vehicle.onnx", labels, dictionary,
            configs / "det_pgie.txt", configs / "sgie_dummy_det.txt", configs / "lpr_sgie.txt",
            FIXTURE / "libnvdsinfer_lpr_open.so", ROOT / "tests/apps/tao_app_suite/py_launch.py",
        ],
        "py_detection": [labels, configs / "det_pgie.txt", ROOT / "tests/apps/tao_app_suite/py_launch.py"],
        "py_instance_segmentation": [
            FIXTURE / "libnvdsinfer_instance_open.so", configs / "inst_pgie.txt",
            ROOT / "tests/apps/tao_app_suite/py_launch.py",
        ],
        "py_segmentation": [
            FIXTURE / "libnvdsinfer_seg_open.so", configs / "seg_pgie.txt",
            ROOT / "tests/apps/tao_app_suite/py_launch.py",
        ],
        "py_mdx": [
            labels, models / "cls_vehicle.onnx", configs / "det_pgie.txt",
            configs / "sgie_dummy_det.txt", csv_path, ROOT / "tests/apps/tao_app_suite/py_launch.py",
        ],
        "py_pose": [
            models / "det_box.onnx", models / "cls_vehicle.onnx", labels,
            configs / "det_pgie.txt", configs / "sgie_dummy_det.txt", configs / "pose_sgie.txt",
            configs / "pose_preprocess.txt", configs / "pose_postprocess.txt",
            FIXTURE / "libnvdsinfer_pose_open.so", FIXTURE / "libpostprocess_tao474.so",
            ROOT / "tests/apps/tao_app_suite/py_launch.py",
        ],
        "py_lpr": [
            models / "det_box.onnx", models / "cls_vehicle.onnx", labels, dictionary,
            configs / "det_pgie.txt", configs / "sgie_dummy_det.txt", configs / "lpr_sgie.txt",
            FIXTURE / "libnvdsinfer_lpr_open.so", ROOT / "tests/apps/tao_app_suite/py_launch.py",
        ],
    }

    manifest["media"] = {
        "path": pin(media)["path"],
        "sha256": sha256(media),
        "width": 64,
        "height": 64,
        "seed": 474,
    }
    manifest["observer"] = pin(ROOT / "tests/apps/tao_app_suite/observe_tao.py")
    manifest["probe"] = pin(FIXTURE / "libtao_app_suite_probe.so")
    by_id = {item["id"]: item for item in manifest["models"]}
    for model_id, path in model_file.items():
        pinned = pin(path)
        by_id[model_id]["path"] = pinned["path"]
        by_id[model_id]["sha256"] = pinned["sha256"]
    for name, spec in manifest["variants"].items():
        if spec["status"] == "open_backend_absent":
            continue
        pinned_config = pin(config_file[name])
        spec["status"] = "pinned"
        spec["expected"] = expected[name]
        spec["config_path"] = pinned_config["path"]
        spec["config_sha256"] = pinned_config["sha256"]
        spec["command"] = commands[name]
        spec["inputs"] = [pin(path) for path in shared_inputs[name]]

    sys.path.insert(0, str(ROOT / "tests/apps/tao_app_suite"))
    from validate_capture import validate_manifest

    validate_manifest(manifest, require_shipped=True)
    text = json.dumps(manifest, indent=2) + "\n"
    reloaded = json.loads(text)
    if reloaded["variants"]["py_mdx"]["expected"] != box_720:
        raise SystemExit(f"py_mdx box did not round-trip: {reloaded['variants']['py_mdx']['expected']}")
    if reloaded["variants"]["c_detection"]["expected"] != box_1080:
        raise SystemExit("1080p box did not round-trip")
    for name in ("c_nvocdr", "py_nvocdr"):
        if reloaded["variants"][name]["status"] != "open_backend_absent":
            raise SystemExit(f"{name} lost open_backend_absent")
        if reloaded["variants"][name]["expected"] is not None:
            raise SystemExit(f"{name} expected was filled")
    validate_manifest(reloaded, require_shipped=True)
    manifest_path.write_text(text)
    print(f"pinned box_1080={box_1080} box_720={box_720}")
    print(f"label={CLASS_LABEL} coverage={MASK_COVERAGE} plate={PLATE} pose={POSE_CLASS}")
    print(f"media={sha256(media)} probe={sha256(FIXTURE / 'libtao_app_suite_probe.so')}")


if __name__ == "__main__":
    main()

