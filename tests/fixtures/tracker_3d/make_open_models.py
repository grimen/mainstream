#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Open PeopleNet, ReID, and BodyPose graphs for the unmodified tracker-3d sample.

No torch and no downloaded weights. PeopleNet is a 3x544x960 detector whose
center follows the bright mass of Retail02. ReID and pose are small crops the
3D tracker compiles once. Numbers are fixed before any acceptance run.
MIGraphX sees no rank-0 reduction.
"""

from __future__ import annotations

import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

REPO = Path(__file__).resolve().parents[3]
FIXTURE = Path(__file__).resolve().parent
PEOPLE = REPO / "src/apps/reference_apps/deepstream-tracker-3d/models/PeopleNet"
TRACKER = FIXTURE / "models"

NET_C, NET_H, NET_W = 3, 544, 960
BIN = 10
NBINS = NET_W // BIN


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save_model(model: onnx.ModelProto, path: Path) -> None:
    onnx.checker.check_model(model)
    path.parent.mkdir(parents=True, exist_ok=True)
    onnx.save(model, path)
    print(f"{sha256(path)}  {path.relative_to(REPO)}")


def f32(name: str, array: np.ndarray):
    return numpy_helper.from_array(np.ascontiguousarray(array, dtype=np.float32), name)


def i64(name: str, values: list[int]):
    return numpy_helper.from_array(np.array(values, np.int64), name)


def peoplenet() -> None:
    """[1,3,544,960] -> [1,3,7] rows. Class 0 score is 0.95; cx tracks brightness."""
    ramp = (np.arange(NBINS, dtype=np.float32) + 0.5).reshape(NBINS, 1)
    ones = np.ones((NBINS, 1), np.float32)
    scale = np.full((1, NBINS), 4096.0, np.float32)
    weight = np.ones((1, NET_C, NET_H, BIN), np.float32)
    nodes = [
        helper.make_node(
            "Conv",
            ["input", "conv_w"],
            ["profile"],
            kernel_shape=[NET_H, BIN],
            strides=[NET_H, BIN],
        ),
        helper.make_node("Reshape", ["profile", "prof_shape"], ["prof2"]),
        helper.make_node("Div", ["prof2", "scale"], ["scaled"]),
        helper.make_node("Gemm", ["scaled", "ramp"], ["weighted"]),
        helper.make_node("Gemm", ["scaled", "ones"], ["mass"]),
        helper.make_node("Add", ["mass", "eps"], ["denom"]),
        helper.make_node("Div", ["weighted", "denom"], ["bin"]),
        helper.make_node("Mul", ["bin", "ten"], ["cx"]),
        helper.make_node("Sub", ["cx", "two"], ["cx0"]),
        helper.make_node("Add", ["cx", "two"], ["cx2"]),
        helper.make_node("Concat", ["cx0", "cy", "bw", "bh", "score", "z", "z"], ["row0"], axis=1),
        helper.make_node("Concat", ["cx", "cy", "bw", "bh", "score", "z", "z"], ["row1"], axis=1),
        helper.make_node("Concat", ["cx2", "cy", "bw", "bh", "score", "z", "z"], ["row2"], axis=1),
        helper.make_node("Concat", ["row0", "row1", "row2"], ["rows"], axis=0),
        helper.make_node("Unsqueeze", ["rows", "axes0"], ["output"]),
    ]
    inits = [
        f32("conv_w", weight),
        i64("prof_shape", [1, NBINS]),
        f32("scale", scale),
        f32("ramp", ramp),
        f32("ones", ones),
        f32("eps", np.array([[1e-3]], np.float32)),
        f32("ten", np.array([[float(BIN)]], np.float32)),
        f32("two", np.array([[2.0]], np.float32)),
        f32("cy", np.array([[300.0]], np.float32)),
        f32("bw", np.array([[70.0]], np.float32)),
        f32("bh", np.array([[160.0]], np.float32)),
        f32("score", np.array([[0.95]], np.float32)),
        f32("z", np.array([[0.0]], np.float32)),
        i64("axes0", [0]),
    ]
    graph = helper.make_graph(
        nodes,
        "peoplenet_tracker3d",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, NET_C, NET_H, NET_W])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 3, 7])],
        inits,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    save_model(model, PEOPLE / "resnet34_peoplenet.onnx")
    engine = PEOPLE / "resnet34_peoplenet.onnx_b1_gpu0_fp16.engine"
    engine.write_bytes((PEOPLE / "resnet34_peoplenet.onnx").read_bytes())
    print(f"{sha256(engine)}  {engine.relative_to(REPO)}")
    labels = PEOPLE / "labels.txt"
    labels.write_text("person\nbag\nface\n")
    print(f"{sha256(labels)}  {labels.relative_to(REPO)}")


def crop_graph(path: Path, name: str, height: int, width: int, out_n: int, bias: np.ndarray) -> None:
    reduced_h = height // 16
    reduced_w = width // 16
    flat = reduced_h * reduced_w
    weight = np.full((flat, out_n), 1.0e-6, np.float32)
    nodes = [
        helper.make_node(
            "Conv",
            ["input", "conv_w"],
            ["reduced"],
            kernel_shape=[16, 16],
            strides=[16, 16],
        ),
        helper.make_node("Reshape", ["reduced", "flat_shape"], ["flat"]),
        helper.make_node("Gemm", ["flat", "W", "B"], ["output"]),
    ]
    inits = [
        f32("conv_w", np.ones((1, 3, 16, 16), np.float32)),
        i64("flat_shape", [1, flat]),
        f32("W", weight),
        f32("B", bias.reshape(1, out_n)),
    ]
    graph = helper.make_graph(
        nodes,
        name,
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, height, width])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, out_n])],
        inits,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    save_model(model, path)


def main() -> None:
    peoplenet()
    pose = TRACKER / "bodypose3dnet_accuracy.onnx"
    pose_engine = TRACKER / "bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine"
    reid = TRACKER / "resnet50_market1501.etlt"
    reid_engine = TRACKER / "resnet50_market1501.etlt_b100_gpu0_fp16.engine"
    crop_graph(pose, "bodypose3dnet_open", 256, 192, 2, np.array([4.0, 1.0], np.float32))
    pose_engine.write_bytes(pose.read_bytes())
    print(f"{sha256(pose_engine)}  {pose_engine.relative_to(REPO)}")
    crop_graph(reid, "reid_market1501_open", 256, 128, 256, np.full(256, 0.01, np.float32))
    reid_engine.write_bytes(reid.read_bytes())
    print(f"{sha256(reid_engine)}  {reid_engine.relative_to(REPO)}")


if __name__ == "__main__":
    main()
