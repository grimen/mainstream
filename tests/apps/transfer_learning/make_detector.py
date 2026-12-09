#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Tiny primary detector for the unmodified transfer-learning app.

Output layout is YOLO [1, 8, 1]: cx, cy, w, h, then four class scores.
num-detected-classes=4, so the built-in nvinfer parser reads class 0
(vehicle) from channel 4. The box is a constant in the 96x54 network.

The vehicle score is 0.5 * ReduceMax(input). A compiled MIGraphX program
has to run on the frame. A white frame, after net-scale-factor 1/255,
scores about 0.5, which sits strictly inside the app's open interval
(min-confidence, max-confidence). A score of exactly 1.0 would miss that
interval when max-confidence is 1.0 or 0.95.

With maintain-aspect-ratio off, nvinfer maps that box onto the app's
1920x1080 mux as left=800, top=440, width=320, height=200.
"""
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

INFER_W = 96
INFER_H = 54
CX = 48.0
CY = 27.0
BW = 16.0
BH = 10.0
SCORE_SCALE = 0.5


def build():
    uaxes = numpy_helper.from_array(np.array([1, 2], np.int64), "uaxes")
    half = numpy_helper.from_array(np.array(SCORE_SCALE, np.float32), "half")
    cx = numpy_helper.from_array(np.array([[[CX]]], np.float32), "cx")
    cy = numpy_helper.from_array(np.array([[[CY]]], np.float32), "cy")
    cw = numpy_helper.from_array(np.array([[[BW]]], np.float32), "cw")
    ch = numpy_helper.from_array(np.array([[[BH]]], np.float32), "ch")
    z3 = numpy_helper.from_array(np.zeros((1, 3, 1), np.float32), "z3")
    nodes = [
        helper.make_node("ReduceMax", ["input"], ["m"], axes=[1, 2, 3], keepdims=0),
        helper.make_node("Mul", ["m", "half"], ["scaled"]),
        helper.make_node("Unsqueeze", ["scaled", "uaxes"], ["score0"]),
        helper.make_node("Concat", ["cx", "cy", "cw", "ch", "score0", "z3"], ["output"], axis=1),
    ]
    graph = helper.make_graph(
        nodes,
        "transfer_learning_one_vehicle",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, INFER_H, INFER_W])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 8, 1])],
        [uaxes, half, cx, cy, cw, ch, z3],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    return model


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} detector.onnx")
    onnx.save(build(), sys.argv[1])


if __name__ == "__main__":
    main()
