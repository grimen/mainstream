#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Local PointPillars stand-in and two XYZI clouds for the lidar app.

The unmodified custom_postprocess.cpp reads output_boxes as rows of
centerX, centerY, centerZ, dx, dy, dz, yaw, class id, score, and keeps a
row only when score - postprocess_score_thresh > 1e-6 (threshold 0.4).
num_boxes is the row count. One box with score 0.9 and positive size
survives NMS. Inputs are consumed so MIGraphX keeps both parameters.
No torch and no download.
"""

from __future__ import annotations

import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper


HERE = Path(__file__).resolve().parent
BOX = np.array(
    [1.0, 2.0, 3.0, 4.0, 2.0, 1.5, 0.1, 0.0, 0.9], dtype=np.float32
).reshape(1, 1, 9)


def write_cloud(path: Path, seed: int) -> None:
    rng = np.random.default_rng(seed)
    points = rng.uniform(0.0, 30.0, size=(16, 4)).astype(np.float32)
    points[:, 3] = rng.uniform(1.0, 40.0, size=(16,)).astype(np.float32)
    path.write_bytes(points.tobytes())


def build_onnx(path: Path) -> None:
    starts = numpy_helper.from_array(np.array([0, 0, 0], np.int64), "slice_starts")
    ends = numpy_helper.from_array(np.array([1, 1, 1], np.int64), "slice_ends")
    axes = numpy_helper.from_array(np.array([0, 1, 2], np.int64), "slice_axes")
    steps = numpy_helper.from_array(np.array([1, 1, 1], np.int64), "slice_steps")
    reduce_axes = numpy_helper.from_array(np.array([0, 1, 2], np.int64), "reduce_axes")
    zero_f = numpy_helper.from_array(np.array(0.0, np.float32), "zero_f")
    box = numpy_helper.from_array(BOX, "box_const")
    zero_i = numpy_helper.from_array(np.array([0], np.int32), "zero_i")
    one_i = numpy_helper.from_array(np.array([1], np.int32), "one_i")
    nodes = [
        helper.make_node(
            "Slice",
            ["points", "slice_starts", "slice_ends", "slice_axes", "slice_steps"],
            ["cell"],
        ),
        helper.make_node("ReduceSum", ["cell", "reduce_axes"], ["cell_sum"], keepdims=0),
        helper.make_node("Mul", ["cell_sum", "zero_f"], ["point_zero"]),
        helper.make_node("Add", ["box_const", "point_zero"], ["output_boxes"]),
        helper.make_node("Mul", ["num_points", "zero_i"], ["count_zero"]),
        helper.make_node("Add", ["count_zero", "one_i"], ["num_boxes"]),
    ]
    graph = helper.make_graph(
        nodes,
        "pointpillars_open",
        [
            helper.make_tensor_value_info("points", TensorProto.FLOAT, [1, 204800, 4]),
            helper.make_tensor_value_info("num_points", TensorProto.INT32, [1]),
        ],
        [
            helper.make_tensor_value_info("output_boxes", TensorProto.FLOAT, [1, 1, 9]),
            helper.make_tensor_value_info("num_boxes", TensorProto.INT32, [1]),
        ],
        [starts, ends, axes, steps, reduce_axes, zero_f, box, zero_i, one_i],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    onnx.save(model, path)


def main() -> None:
    write_cloud(HERE / "102.bin", 102)
    write_cloud(HERE / "103.bin", 103)
    build_onnx(HERE / "pointpillars.onnx")
    for name in ("102.bin", "103.bin", "pointpillars.onnx"):
        data = (HERE / name).read_bytes()
        print(f"{name} {len(data)} {hashlib.sha256(data).hexdigest()}")


if __name__ == "__main__":
    main()
