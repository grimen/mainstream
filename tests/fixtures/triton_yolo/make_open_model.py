#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Local yolov3-10 stand-in. No torch and no download.

nvinfer's unmodified parser returns network pixels and net_to_frame then
undoes 320-on-1920x1080 letterbox in float32. The Triton processor writes
image_shape from the mux surface and attaches tensor coordinates as frame
pixels. A constant box cannot satisfy both.

When image_shape is [320, 320] the graph emits the network boxes below.
Otherwise it emits the frame boxes computed here with the same float32
order as nvinfer_engine.c net_to_frame. Those numbers are fixed before any
GPU run. Do not retune them from a GPU log.

Network boxes are top, left, bottom, right. Person class 0 is
115,80,175,160. Car class 2 is 160,40,205,100. Scores are 0.90 on those
two class/box pairs and 0.01 everywhere else. Indices are [0,0,0] and
[0,2,1].

MIGraphX 2.15 aborts fuse_reduce with same_dims when a rank-0 ReduceSum is
multibroadcast into the box tensor. Every binary op below has identical
rank and length. The [1,1] gate is repeated to [1,2,4] with Unsqueeze and
Concat. A single input cell multiplied by a same-shaped zero keeps input_1
live without a reduction.
"""

from __future__ import annotations

import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper


HERE = Path(__file__).resolve().parent
NET_H = 320
NET_W = 320
FRAME_W = 1920
FRAME_H = 1080
PERSON = np.array([115, 80, 175, 160], np.float32)
CAR = np.array([160, 40, 205, 100], np.float32)


def frame_box(net: np.ndarray) -> np.ndarray:
    """Match net_to_frame: letter, symmetric pad, then (coord - offset) / letter."""
    width = np.float32(NET_W)
    height = np.float32(NET_H)
    frame_w = np.float32(FRAME_W)
    frame_h = np.float32(FRAME_H)
    letter = np.minimum(width / frame_w, height / frame_h)
    ox = (width - frame_w * letter) * np.float32(0.5)
    oy = (height - frame_h * letter) * np.float32(0.5)
    top = np.float32(net[0])
    left = np.float32(net[1])
    bottom = np.float32(net[2])
    right = np.float32(net[3])
    nwidth = right - left
    nheight = bottom - top
    if not (top > oy and left > ox and nwidth > np.float32(0) and nheight > np.float32(0)):
        raise SystemExit(f"network box {net.tolist()} is not strictly above the letterbox pad")
    fleft = (left - ox) / letter
    ftop = (top - oy) / letter
    fwidth = nwidth / letter
    fheight = nheight / letter
    return np.array([ftop, fleft, ftop + fheight, fleft + fwidth], np.float32)


def i64(name: str, values: list[int]):
    return numpy_helper.from_array(np.array(values, np.int64), name)


def expand_gate(name: str) -> tuple[list, str]:
    """Repeat a [1,1] gate to [1,2,4] without a broadcast."""
    cell = f"{name}_111"
    row = f"{name}_row"
    full = f"{name}_full"
    nodes = [
        helper.make_node("Unsqueeze", [name, "ax2"], [cell]),
        helper.make_node("Concat", [cell, cell, cell, cell], [row], axis=2),
        helper.make_node("Concat", [row, row], [full], axis=1),
    ]
    return nodes, full


def build(path: Path) -> None:
    person_frame = frame_box(PERSON)
    car_frame = frame_box(CAR)
    net_boxes = np.stack([PERSON, CAR]).reshape(1, 2, 4).astype(np.float32)
    frame_boxes = np.stack([person_frame, car_frame]).reshape(1, 2, 4).astype(np.float32)
    scores = np.full((1, 80, 2), np.float32(0.01), np.float32)
    scores[0, 0, 0] = np.float32(0.90)
    scores[0, 2, 1] = np.float32(0.90)
    indices = np.array([[0, 0, 0], [0, 2, 1]], np.int32)
    net_expand, net_full = expand_gate("net_gate")
    frame_expand, frame_full = expand_gate("frame_gate")
    initializers = [
        i64("in_starts", [0, 0, 0, 0]),
        i64("in_ends", [1, 1, 1, 1]),
        i64("in_axes", [0, 1, 2, 3]),
        i64("in_steps", [1, 1, 1, 1]),
        numpy_helper.from_array(np.zeros((1, 1, 1, 1), np.float32), "zero_cell"),
        i64("sq_axes", [2, 3]),
        i64("h_starts", [0, 0]),
        i64("h_ends", [1, 1]),
        i64("w_starts", [0, 1]),
        i64("w_ends", [1, 2]),
        i64("hw_axes", [0, 1]),
        i64("hw_steps", [1, 1]),
        numpy_helper.from_array(np.array([[320.0]], np.float32), "c320"),
        numpy_helper.from_array(np.array([[1.0]], np.float32), "c1"),
        i64("ax2", [2]),
        numpy_helper.from_array(net_boxes, "net_boxes"),
        numpy_helper.from_array(frame_boxes, "frame_boxes"),
        numpy_helper.from_array(scores, "score_const"),
        numpy_helper.from_array(indices, "index_const"),
    ]
    nodes = [
        helper.make_node(
            "Slice",
            ["input_1", "in_starts", "in_ends", "in_axes", "in_steps"],
            ["cell"],
        ),
        helper.make_node("Mul", ["cell", "zero_cell"], ["zero4"]),
        helper.make_node("Squeeze", ["zero4", "sq_axes"], ["zero11"]),
        helper.make_node(
            "Slice", ["image_shape", "h_starts", "h_ends", "hw_axes", "hw_steps"], ["h_cell"]
        ),
        helper.make_node(
            "Slice", ["image_shape", "w_starts", "w_ends", "hw_axes", "hw_steps"], ["w_cell"]
        ),
        helper.make_node("Sub", ["h_cell", "c320"], ["h_delta"]),
        helper.make_node("Abs", ["h_delta"], ["h_abs"]),
        helper.make_node("Sub", ["c1", "h_abs"], ["h_open"]),
        helper.make_node("Relu", ["h_open"], ["h_gate"]),
        helper.make_node("Sub", ["w_cell", "c320"], ["w_delta"]),
        helper.make_node("Abs", ["w_delta"], ["w_abs"]),
        helper.make_node("Sub", ["c1", "w_abs"], ["w_open"]),
        helper.make_node("Relu", ["w_open"], ["w_gate"]),
        helper.make_node("Mul", ["h_gate", "w_gate"], ["net_raw"]),
        helper.make_node("Add", ["net_raw", "zero11"], ["net_gate"]),
        helper.make_node("Sub", ["c1", "net_gate"], ["frame_gate"]),
        *net_expand,
        *frame_expand,
        helper.make_node("Mul", ["net_boxes", net_full], ["net_term"]),
        helper.make_node("Mul", ["frame_boxes", frame_full], ["frame_term"]),
        helper.make_node("Add", ["net_term", "frame_term"], ["yolonms_layer_1/ExpandDims_1:0"]),
        helper.make_node("Identity", ["score_const"], ["yolonms_layer_1/ExpandDims_3:0"]),
        helper.make_node("Identity", ["index_const"], ["yolonms_layer_1/concat_2:0"]),
    ]
    graph = helper.make_graph(
        nodes,
        "yolov3-10",
        [
            helper.make_tensor_value_info("input_1", TensorProto.FLOAT, [1, 3, NET_H, NET_W]),
            helper.make_tensor_value_info("image_shape", TensorProto.FLOAT, [1, 2]),
        ],
        [
            helper.make_tensor_value_info(
                "yolonms_layer_1/ExpandDims_1:0", TensorProto.FLOAT, [1, 2, 4]
            ),
            helper.make_tensor_value_info(
                "yolonms_layer_1/ExpandDims_3:0", TensorProto.FLOAT, [1, 80, 2]
            ),
            helper.make_tensor_value_info(
                "yolonms_layer_1/concat_2:0", TensorProto.INT32, [2, 3]
            ),
        ],
        initializers,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    onnx.save(model, path)
    print("frame_person", person_frame.tolist())
    print("frame_car", car_frame.tolist())
    print("sha256", hashlib.sha256(path.read_bytes()).hexdigest())


if __name__ == "__main__":
    build(HERE / "yolov3-10.onnx")
