#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Tiny detector whose score is the max normalized input pixel.

Output layout is [1, 8, 1] = cx,cy,w,h plus 4 class scores. Class 0's score
is ReduceMax(input). A dark tensor stays under the shipped 0.2 threshold.
A white pixel normalized by 1/255 scores about 1 and emits one box at the
network center, which nvinfer maps back into the ROI.
"""
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper


def main():
    out = sys.argv[1]
    uaxes = numpy_helper.from_array(np.array([1, 2], np.int64), "uaxes")
    cx = numpy_helper.from_array(np.array([[[480.0]]], np.float32), "cx")
    cy = numpy_helper.from_array(np.array([[[272.0]]], np.float32), "cy")
    cw = numpy_helper.from_array(np.array([[[200.0]]], np.float32), "cw")
    ch = numpy_helper.from_array(np.array([[[160.0]]], np.float32), "ch")
    z3 = numpy_helper.from_array(np.zeros((1, 3, 1), np.float32), "z3")
    # Opset 13: ReduceMax axes is an attribute; Unsqueeze axes is an input.
    nodes = [
        helper.make_node("ReduceMax", ["input"], ["m"], axes=[1, 2, 3], keepdims=0),
        helper.make_node("Unsqueeze", ["m", "uaxes"], ["score0"]),
        helper.make_node("Concat", ["cx", "cy", "cw", "ch", "score0", "z3"], ["output"], axis=1),
    ]
    graph = helper.make_graph(
        nodes,
        "roi_max_detector",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, 544, 960])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 8, 1])],
        [uaxes, cx, cy, cw, ch, z3],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    onnx.checker.check_model(model)
    onnx.save(model, out)
    print(f"detector_onnx: {out}")


if __name__ == "__main__":
    main()
