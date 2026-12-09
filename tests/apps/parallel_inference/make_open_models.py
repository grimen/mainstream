#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Open stand-ins for the parallel-inference sample paths.

No torch and no downloaded weights. Every binary op uses identical rank and
length: a Slice of the live input is multiplied by a same-shaped zero and
added to a constant. MIGraphX 2.15 rejects a rank-0 ReduceSum that is then
broadcast. These numbers are fixed before any acceptance run.
"""

from __future__ import annotations

import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

REPO = Path(__file__).resolve().parents[3]
MODELS = REPO / "src/apps/reference_apps/deepstream_parallel_inference_app/tritonserver/models"

# Network pixels for the YOLOv4 parser. nvinfer net_to_frame scales them.
YOLO_BOX = np.array([120, 160, 48, 64, 0.90, 0], np.float32)
# Frame pixels. network-type 100 attaches this tuple without net_to_frame.
POSE_BOX = np.array([140, 90, 70, 110, 0.90, 0], np.float32)
# Frame pixels for nvinferserver detectors.
DET_BOX = np.array([100, 120, 80, 60, 0.90, 0], np.float32)


def i64(name: str, values: list[int]):
    return numpy_helper.from_array(np.array(values, np.int64), name)


def live_slice(prefix: str, in_name: str, ends: list[int], reshape: list[int], bias: np.ndarray, out_name: str):
    """Slice, reshape, multiply by zero, add bias. Input stays an operand."""
    sliced = f"{prefix}_sliced"
    flat = f"{prefix}_flat"
    gated = f"{prefix}_gated"
    nodes = [
        helper.make_node(
            "Slice",
            [in_name, f"{prefix}_starts", f"{prefix}_ends", f"{prefix}_axes", f"{prefix}_steps"],
            [sliced],
        ),
        helper.make_node("Reshape", [sliced, f"{prefix}_shape"], [flat]),
        helper.make_node("Mul", [flat, f"{prefix}_zero"], [gated]),
        helper.make_node("Add", [gated, f"{prefix}_bias"], [out_name]),
    ]
    inits = [
        i64(f"{prefix}_starts", [0, 0, 0, 0]),
        i64(f"{prefix}_ends", ends),
        i64(f"{prefix}_axes", [0, 1, 2, 3]),
        i64(f"{prefix}_steps", [1, 1, 1, 1]),
        i64(f"{prefix}_shape", reshape),
        numpy_helper.from_array(np.zeros(reshape, np.float32), f"{prefix}_zero"),
        numpy_helper.from_array(bias.astype(np.float32).reshape(reshape), f"{prefix}_bias"),
    ]
    return nodes, inits


def save(path: Path, in_name: str, spatial: tuple[int, int, int], outputs: list[tuple[str, list[int], np.ndarray]]) -> str:
    c, h, w = spatial
    nodes = []
    inits = []
    outs = []
    for index, (name, shape, bias) in enumerate(outputs):
        need = int(np.prod(shape))
        # Take a contiguous prefix of the NCHW volume. Every model here has
        # width large enough for the detection tuple; pose maps use a tile.
        if need == 6:
            ends = [1, 1, 1, 6]
        elif shape == [1, 18, 8, 8]:
            ends = [1, 1, 18, 64]
        elif shape == [1, 42, 8, 8]:
            ends = [1, 1, 12, 224]
        else:
            ends = [1, 1, 1, need]
        if ends[1] > c or ends[2] > h or ends[3] > w:
            raise SystemExit(f"{name} slice {ends} does not fit {[1, c, h, w]}")
        if int(np.prod(ends)) != need:
            raise SystemExit(f"{name} slice {ends} has {np.prod(ends)} elements, want {need}")
        part, part_inits = live_slice(f"p{index}", in_name, ends, shape, bias.reshape(-1), name)
        nodes.extend(part)
        inits.extend(part_inits)
        outs.append(helper.make_tensor_value_info(name, TensorProto.FLOAT, shape))
    graph = helper.make_graph(
        nodes,
        path.stem,
        [helper.make_tensor_value_info(in_name, TensorProto.FLOAT, [1, c, h, w])],
        outs,
        inits,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    path.parent.mkdir(parents=True, exist_ok=True)
    onnx.save(model, path)
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    print(f"{digest}  {path.relative_to(REPO)}")
    return digest


def main() -> None:
    save(
        MODELS / "yolov4/1/yolov4_-1_3_416_416_dynamic.onnx.nms.onnx",
        "input",
        (3, 416, 416),
        [("detections", [1, 6], YOLO_BOX)],
    )
    save(
        MODELS / "bodypose2d/1/model.onnx",
        "input",
        (3, 224, 224),
        [
            ("266", [1, 18, 8, 8], np.zeros(1152, np.float32)),
            ("268", [1, 42, 8, 8], np.zeros(2688, np.float32)),
            ("detections", [1, 6], POSE_BOX),
        ],
    )
    save(
        MODELS / "trafficcamnet/1/resnet18_trafficcamnet_pruned.onnx_b8_gpu0_fp16.engine",
        "input_1:0",
        (3, 544, 960),
        [("detections", [1, 6], DET_BOX)],
    )
    save(
        MODELS / "peoplenet/1/resnet34_peoplenet.onnx_b8_gpu0_fp16.engine",
        "input_1:0",
        (3, 544, 960),
        [("detections", [1, 6], DET_BOX)],
    )
    save(
        MODELS / "US_LPD/1/LPDNet_usa_pruned_tao5.onnx_b16_gpu0_fp16.engine",
        "input_1:0",
        (3, 480, 640),
        [("detections", [1, 6], DET_BOX)],
    )
    classes = np.zeros(24, np.float32)
    classes[0] = 1
    save(
        MODELS / "us_lprnet/1/us_lprnet_baseline18_deployable.onnx_b16_gpu0_fp16.engine",
        "image_input",
        (3, 48, 96),
        [("tf_op_layer_Max", [1, 24], classes)],
    )
    vehicle = np.zeros(6, np.float32)
    vehicle[0] = 1
    save(
        MODELS / "Secondary_VehicleTypes/1/resnet18_pruned.onnx_b16_gpu0_fp16.engine",
        "input_1:0",
        (3, 224, 224),
        [("predictions/Softmax:0", [1, 6], vehicle)],
    )
    makes = np.zeros(20, np.float32)
    makes[0] = 1
    save(
        MODELS / "Secondary_CarMake/1/resnet18_pruned.onnx_b16_gpu0_fp16.engine",
        "input_1:0",
        (3, 224, 224),
        [("predictions/Softmax:0", [1, 20], makes)],
    )


if __name__ == "__main__":
    main()
