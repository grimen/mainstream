#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Open detector for the committed ROI preprocess clips.

The preprocess config scales each ROI to 960x544 with symmetric padding, so
the network center (480, 272) maps back to the ROI center. This graph emits
one YOLO box there. Class 0's score is ReduceMax of the input. A black tensor
stays under the shipped 0.2 threshold. A white pixel, the geometric target
drawn at each ROI center, scores about 1 after the configured 1/255
normalization and about 255 before it. Either value clears 0.2. The red
outsiders sit outside the ROI crops and never enter this tensor.

The box is not fitted to a GPU run. Width and height are the 48px target
size from the clip generator, placed at the analytic network center.
"""
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper


def build():
    uaxes = numpy_helper.from_array(np.array([1, 2], np.int64), "uaxes")
    cx = numpy_helper.from_array(np.array([[[480.0]]], np.float32), "cx")
    cy = numpy_helper.from_array(np.array([[[272.0]]], np.float32), "cy")
    cw = numpy_helper.from_array(np.array([[[48.0]]], np.float32), "cw")
    ch = numpy_helper.from_array(np.array([[[48.0]]], np.float32), "ch")
    z3 = numpy_helper.from_array(np.zeros((1, 3, 1), np.float32), "z3")
    nodes = [
        helper.make_node("ReduceMax", ["input"], ["m"], axes=[1, 2, 3], keepdims=0),
        helper.make_node("Unsqueeze", ["m", "uaxes"], ["score0"]),
        helper.make_node("Concat", ["cx", "cy", "cw", "ch", "score0", "z3"], ["output"], axis=1),
    ]
    graph = helper.make_graph(
        nodes,
        "roi_preprocess_roi_center",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, 544, 960])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 8, 1])],
        [uaxes, cx, cy, cw, ch, z3],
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
