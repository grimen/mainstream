#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Local open ONNX graphs and a 4-frame clip for the Triton ensemble sample.

Primary_Detector reads output_cov/Sigmoid:0 and output_bbox/BiasAdd:0.
Class 0 coverage is 0.90 and its box is cx,cy,w,h = 0.50 as frame fractions.
The two classifiers read predictions/Softmax:0. Make peaks at ford (index 6)
and type peaks at coupe (index 0), both 0.80. Every other class stays below
the processor's 0.51 gate. Each graph consumes input_1:0 so MIGraphX keeps
the parameter, then adds that consumed value times 0 onto a constant.
No torch and no download.
"""

from __future__ import annotations

import subprocess
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper


HERE = Path(__file__).resolve().parent


def constant_model(path: Path, height: int, width: int, outputs: list[tuple[str, np.ndarray]]) -> None:
    starts = numpy_helper.from_array(np.array([0, 0, 0, 0], np.int64), "slice_starts")
    ends = numpy_helper.from_array(np.array([1, 1, 1, 1], np.int64), "slice_ends")
    axes = numpy_helper.from_array(np.array([0, 1, 2, 3], np.int64), "slice_axes")
    steps = numpy_helper.from_array(np.array([1, 1, 1, 1], np.int64), "slice_steps")
    reduce_axes = numpy_helper.from_array(np.array([0], np.int64), "reduce_axes")
    zero = numpy_helper.from_array(np.array(0.0, np.float32), "zero_f")
    nodes = [
        helper.make_node(
            "Slice",
            ["input_1:0", "slice_starts", "slice_ends", "slice_axes", "slice_steps"],
            ["cell"],
        ),
        helper.make_node("ReduceSum", ["cell", "reduce_axes"], ["cell_sum"], keepdims=0),
        helper.make_node("Mul", ["cell_sum", "zero_f"], ["input_zero"]),
    ]
    initializers = [starts, ends, axes, steps, reduce_axes, zero]
    graph_outputs = []
    for index, (name, values) in enumerate(outputs):
        const_name = f"const_{index}"
        initializers.append(numpy_helper.from_array(np.ascontiguousarray(values), const_name))
        nodes.append(helper.make_node("Add", [const_name, "input_zero"], [name]))
        graph_outputs.append(
            helper.make_tensor_value_info(name, TensorProto.FLOAT, list(values.shape))
        )
    graph = helper.make_graph(
        nodes,
        path.stem,
        [helper.make_tensor_value_info("input_1:0", TensorProto.FLOAT, [1, 3, height, width])],
        graph_outputs,
        initializers,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    onnx.save(model, path)


def primary() -> None:
    cov = np.array([0.90, 0.01, 0.01, 0.01], np.float32).reshape(1, 4, 1, 1)
    bbox = np.zeros((1, 16, 1, 1), np.float32)
    bbox[0, 0, 0, 0] = 0.50
    bbox[0, 1, 0, 0] = 0.50
    bbox[0, 2, 0, 0] = 0.50
    bbox[0, 3, 0, 0] = 0.50
    constant_model(
        HERE / "primary.onnx",
        32,
        32,
        [("output_cov/Sigmoid:0", cov), ("output_bbox/BiasAdd:0", bbox)],
    )


def classifier(path: Path, length: int, peak: int) -> None:
    values = np.full((1, length), 0.01 if length > 6 else 0.04, np.float32)
    values[0, peak] = 0.80
    constant_model(path, 224, 224, [("predictions/Softmax:0", values)])


def media() -> None:
    destination = HERE / "sample_1080p_h264.mp4"
    subprocess.run(
        [
            "ffmpeg",
            "-y",
            "-f",
            "lavfi",
            "-i",
            "testsrc=size=1280x720:rate=10",
            "-frames:v",
            "4",
            "-c:v",
            "libx264",
            "-pix_fmt",
            "yuv420p",
            "-g",
            "1",
            "-bf",
            "0",
            str(destination),
        ],
        check=True,
    )


def main() -> None:
    primary()
    classifier(HERE / "vehicle_make.onnx", 20, 6)
    classifier(HERE / "vehicle_type.onnx", 6, 0)
    media()


if __name__ == "__main__":
    main()
