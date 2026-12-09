#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Build the public PyTorch SuperResolutionNet graph locally.

The architecture matches the PyTorch super-resolution tutorial: Y input
[1,1,224,224], conv 1→64 k5, 64→64 k3, 64→32 k3, 32→9 k3, then DepthToSpace
blocksize 3 (PixelShuffle) to output [1,1,672,672] named "output". Weights are
a fixed local seed, not a downloaded checkpoint. The secondary file is a tiny
open classifier stand-in so the sample's second nvinfer can load without
TrafficCamNet. Run this before pinning hashes. Do not re-run it after a GPU log.
"""
import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

APP = Path(__file__).resolve().parents[3] / "src/apps/reference_apps/deepstream-ipc-test-sr"
FIXTURE = Path(__file__).resolve().parent
OPSET = 13
RNG = np.random.RandomState(465)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def conv(name, cin, cout, k, pads):
    weight = RNG.standard_normal((cout, cin, k, k)).astype(np.float32) * 0.02
    bias = np.zeros((cout,), np.float32)
    return (
        numpy_helper.from_array(weight, f"{name}_w"),
        numpy_helper.from_array(bias, f"{name}_b"),
        helper.make_node(
            "Conv",
            [name if name != "conv1" else "input", f"{name}_w", f"{name}_b"],
            [f"{name}_y"],
            name=name,
            kernel_shape=[k, k],
            pads=pads,
        ),
    )


def super_resolution():
    c1w, c1b, c1 = conv("conv1", 1, 64, 5, [2, 2, 2, 2])
    c2w, c2b, c2 = conv("conv2", 64, 64, 3, [1, 1, 1, 1])
    c3w, c3b, c3 = conv("conv3", 64, 32, 3, [1, 1, 1, 1])
    c4w, c4b, c4 = conv("conv4", 32, 9, 3, [1, 1, 1, 1])
    # conv() wires conv1's input name itself. Later convs take the previous relu.
    c2.input[0] = "relu1"
    c3.input[0] = "relu2"
    c4.input[0] = "relu3"
    nodes = [
        c1,
        helper.make_node("Relu", ["conv1_y"], ["relu1"]),
        c2,
        helper.make_node("Relu", ["conv2_y"], ["relu2"]),
        c3,
        helper.make_node("Relu", ["conv3_y"], ["relu3"]),
        c4,
        helper.make_node("DepthToSpace", ["conv4_y"], ["output"], blocksize=3, mode="CRD"),
    ]
    graph = helper.make_graph(
        nodes,
        "SuperResolutionNet",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 1, 224, 224])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 1, 672, 672])],
        [c1w, c1b, c2w, c2b, c3w, c3b, c4w, c4b],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    path = APP / "super_resolution.onnx"
    onnx.save_model(
        model,
        path,
        save_as_external_data=True,
        all_tensors_to_one_file=True,
        location="super_resolution.onnx.data",
        size_threshold=0,
        convert_attribute=False,
    )
    data = APP / "super_resolution.onnx.data"
    print(f"super_resolution.onnx {sha256(path)}")
    print(f"super_resolution.onnx.data {sha256(data)}")


def sgie_standin():
    scores = np.zeros((1, 1, 1, 1), np.float32)
    scores[0, 0, 0, 0] = np.float32(1.0)
    graph = helper.make_graph(
        [
            helper.make_node("ReduceMean", ["input"], ["mean"], axes=[0, 1, 2, 3], keepdims=1),
            helper.make_node("Mul", ["mean", "zero"], ["delta"]),
            helper.make_node("Add", ["scores", "delta"], ["output"]),
        ],
        "ipc_super_resolution_sgie_standin",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, 16, 16])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 1, 1, 1])],
        [
            numpy_helper.from_array(scores, "scores"),
            numpy_helper.from_array(np.zeros((1, 1, 1, 1), np.float32), "zero"),
        ],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    path = FIXTURE / "sgie_standin.onnx"
    onnx.save(model, path)
    print(f"sgie_standin.onnx {sha256(path)}")


if __name__ == "__main__":
    super_resolution()
    sgie_standin()
