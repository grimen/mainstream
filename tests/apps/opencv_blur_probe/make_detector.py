#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Pinned detector: one vehicle box, independent of pixel values.

nvinfer's default network size is 640x640 when the sample config omits
infer-dims. Output [1, 8, 1] is cx,cy,w,h plus four class scores. The box
maps through maintain-aspect-ratio=0 onto frame rectangle
(480, 270, 960, 270) of a 1920x1080 frame.
"""
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper


def main():
    out = sys.argv[1]
    uaxes = numpy_helper.from_array(np.array([1, 2], np.int64), "uaxes")
    zero = numpy_helper.from_array(np.zeros((1, 1, 1), np.float32), "zero")
    score = numpy_helper.from_array(np.ones((1, 1, 1), np.float32), "score")
    cx = numpy_helper.from_array(np.array([[[320.0]]], np.float32), "cx")
    cy = numpy_helper.from_array(np.array([[[240.0]]], np.float32), "cy")
    cw = numpy_helper.from_array(np.array([[[320.0]]], np.float32), "cw")
    ch = numpy_helper.from_array(np.array([[[160.0]]], np.float32), "ch")
    z3 = numpy_helper.from_array(np.zeros((1, 3, 1), np.float32), "z3")
    nodes = [
        helper.make_node("ReduceMax", ["input"], ["m"], axes=[1, 2, 3], keepdims=0),
        helper.make_node("Unsqueeze", ["m", "uaxes"], ["m3"]),
        helper.make_node("Mul", ["m3", "zero"], ["z"]),
        helper.make_node("Add", ["score", "z"], ["score0"]),
        helper.make_node(
            "Concat", ["cx", "cy", "cw", "ch", "score0", "z3"], ["output"], axis=1
        ),
    ]
    graph = helper.make_graph(
        nodes,
        "opencv_box",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, 640, 640])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 8, 1])],
        [uaxes, zero, score, cx, cy, cw, ch, z3],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    onnx.checker.check_model(model)
    onnx.save(model, out)


if __name__ == "__main__":
    main()
