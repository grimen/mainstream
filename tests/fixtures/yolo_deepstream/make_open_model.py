#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper


def main():
    output = Path(__file__).with_name("yolov4_boxes_scores.onnx")
    boxes = np.array(
        [[[[0.10, 0.10, 0.30, 0.40]], [[0.50, 0.15, 0.90, 0.55]]]],
        dtype=np.float32,
    )
    scores = np.full((1, 2, 80), 0.01, dtype=np.float32)
    scores[0, 0, 0] = 0.90
    scores[0, 1, 2] = 0.90
    graph = helper.make_graph(
        [
            helper.make_node(
                "ReduceMean", ["input"], ["input_mean"], axes=[0, 1, 2, 3], keepdims=0
            ),
            helper.make_node("Mul", ["input_mean", "zero"], ["live_zero"]),
            helper.make_node("Add", ["box_const", "live_zero"], ["boxes"]),
            helper.make_node("Add", ["score_const", "live_zero"], ["scores"]),
        ],
        "yolo_deepstream_yolov4_boxes_scores",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, 416, 416])],
        [
            helper.make_tensor_value_info("boxes", TensorProto.FLOAT, [1, 2, 1, 4]),
            helper.make_tensor_value_info("scores", TensorProto.FLOAT, [1, 2, 80]),
        ],
        [
            numpy_helper.from_array(boxes, "box_const"),
            numpy_helper.from_array(scores, "score_const"),
            numpy_helper.from_array(np.array(0.0, dtype=np.float32), "zero"),
        ],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 11)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    onnx.save(model, output)
    print(output)


if __name__ == "__main__":
    main()
