#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Build the open 3D-action ONNX the unmodified infer config names.

The file is not a downloaded NGC model and is not produced by torch. The only
input is input_rgb float32 [1, 3, 32, 224, 224], the per-ROI shape nvinfer
compiles when input-tensor-from-meta is set. Slice keeps one input element
live. That element times zero is added to the constant scores
[0.01, 0.01, 0.95, 0.01, 0.01], so the classifier argmax is class 2 (walk)
from labels.txt. Run this before pinning model_onnx. Do not re-run it after
a counting GPU acceptance log.
"""
import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

FIXTURE = Path(__file__).resolve().parent
OPSET = 13


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> None:
    scores = np.array([0.01, 0.01, 0.95, 0.01, 0.01], np.float32)
    nodes = [
        helper.make_node("Slice", ["input_rgb", "starts", "ends", "axes", "steps"], ["cell"]),
        helper.make_node("ReduceSum", ["cell", "reduce_axes"], ["total"], keepdims=0),
        helper.make_node("Mul", ["total", "zero"], ["delta"]),
        helper.make_node("Add", ["scores", "delta"], ["action_scores"]),
    ]
    initializers = [
        numpy_helper.from_array(np.array([0, 0, 0, 0, 0], np.int64), "starts"),
        numpy_helper.from_array(np.array([1, 1, 1, 1, 1], np.int64), "ends"),
        numpy_helper.from_array(np.array([0, 1, 2, 3, 4], np.int64), "axes"),
        numpy_helper.from_array(np.array([1, 1, 1, 1, 1], np.int64), "steps"),
        numpy_helper.from_array(np.array([0, 1, 2, 3, 4], np.int64), "reduce_axes"),
        numpy_helper.from_array(np.array(0.0, np.float32), "zero"),
        numpy_helper.from_array(scores, "scores"),
    ]
    graph = helper.make_graph(
        nodes,
        "servicemaker_action_3d_action_open",
        [helper.make_tensor_value_info("input_rgb", TensorProto.FLOAT, [1, 3, 32, 224, 224])],
        [helper.make_tensor_value_info("action_scores", TensorProto.FLOAT, [5])],
        initializers,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    path = FIXTURE / "resnet18_3d_rgb_hmdb5_32.onnx"
    onnx.save(model, path)
    print(f"{path.name} {sha256(path)}")


if __name__ == "__main__":
    main()
