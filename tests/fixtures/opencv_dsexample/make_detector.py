#!/usr/bin/env python3
"""Open detector for the committed OpenCV dsexample clip.

The sample config's net-scale-factor maps RGB bytes onto 0..1. In
textured-traffic.mp4 the vehicle block is red-dominant (R-G = 50) and the
surround is blue-green (R-G = -45). This graph emits one YOLO box around
pixels where R exceeds G and B by 0.08, which is that gap with margin and
is fixed before any GPU run. It is not TrafficCamNet and it does not invent
an NvDsObjectMeta.
"""
import sys

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

SIZE = 640
MARGIN = np.float32(0.08)


def _const(name, array):
    return numpy_helper.from_array(np.asarray(array), name)


def build():
    xrow = np.arange(SIZE, dtype=np.float32).reshape(1, 1, 1, SIZE)
    ycol = np.arange(SIZE, dtype=np.float32).reshape(1, 1, SIZE, 1)
    xinv = np.float32(SIZE - 1) - xrow
    yinv = np.float32(SIZE - 1) - ycol
    nodes = [
        helper.make_node("Slice", ["input", "r0", "r1", "axis_c"], ["r"]),
        helper.make_node("Slice", ["input", "g0", "g1", "axis_c"], ["g"]),
        helper.make_node("Slice", ["input", "b0", "b1", "axis_c"], ["b"]),
        helper.make_node("Add", ["g", "margin"], ["g2"]),
        helper.make_node("Add", ["b", "margin"], ["b2"]),
        helper.make_node("Greater", ["r", "g2"], ["rg"]),
        helper.make_node("Greater", ["r", "b2"], ["rb"]),
        helper.make_node("And", ["rg", "rb"], ["mask_b"]),
        helper.make_node("Cast", ["mask_b"], ["mask"], to=TensorProto.FLOAT),
        helper.make_node("Expand", ["xrow", "grid_shape"], ["xgrid"]),
        helper.make_node("Expand", ["ycol", "grid_shape"], ["ygrid"]),
        helper.make_node("Expand", ["xinv", "grid_shape"], ["xinvg"]),
        helper.make_node("Expand", ["yinv", "grid_shape"], ["yinvg"]),
        helper.make_node("Mul", ["mask", "xgrid"], ["mxw"]),
        helper.make_node("Mul", ["mask", "ygrid"], ["myw"]),
        helper.make_node("Mul", ["mask", "xinvg"], ["ixw"]),
        helper.make_node("Mul", ["mask", "yinvg"], ["iyw"]),
        helper.make_node("ReduceMax", ["mask"], ["score11"], axes=[2, 3], keepdims=0),
        helper.make_node("ReduceMax", ["mxw"], ["maxx"], axes=[2, 3], keepdims=0),
        helper.make_node("ReduceMax", ["myw"], ["maxy"], axes=[2, 3], keepdims=0),
        helper.make_node("ReduceMax", ["ixw"], ["maxix"], axes=[2, 3], keepdims=0),
        helper.make_node("ReduceMax", ["iyw"], ["maxiy"], axes=[2, 3], keepdims=0),
        helper.make_node("Sub", ["limit", "maxix"], ["minx"]),
        helper.make_node("Sub", ["limit", "maxiy"], ["miny"]),
        helper.make_node("Sub", ["maxx", "minx"], ["spanx0"]),
        helper.make_node("Sub", ["maxy", "miny"], ["spany0"]),
        helper.make_node("Add", ["spanx0", "one11"], ["spanx"]),
        helper.make_node("Add", ["spany0", "one11"], ["spany"]),
        helper.make_node("Add", ["minx", "maxx"], ["sumx"]),
        helper.make_node("Add", ["miny", "maxy"], ["sumy"]),
        helper.make_node("Mul", ["sumx", "half11"], ["cx0"]),
        helper.make_node("Mul", ["sumy", "half11"], ["cy0"]),
        helper.make_node("Mul", ["cx0", "score11"], ["cx11"]),
        helper.make_node("Mul", ["cy0", "score11"], ["cy11"]),
        helper.make_node("Mul", ["spanx", "score11"], ["w11"]),
        helper.make_node("Mul", ["spany", "score11"], ["h11"]),
        helper.make_node("Unsqueeze", ["cx11", "u2"], ["cx"]),
        helper.make_node("Unsqueeze", ["cy11", "u2"], ["cy"]),
        helper.make_node("Unsqueeze", ["w11", "u2"], ["w"]),
        helper.make_node("Unsqueeze", ["h11", "u2"], ["h"]),
        helper.make_node("Unsqueeze", ["score11", "u2"], ["score"]),
        helper.make_node(
            "Concat", ["cx", "cy", "w", "h", "score", "z", "z", "z"], ["output"], axis=1
        ),
    ]
    graph = helper.make_graph(
        nodes,
        "opencv_dsexample_red_region",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, SIZE, SIZE])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 8, 1])],
        [
            _const("r0", np.array([0], np.int64)),
            _const("r1", np.array([1], np.int64)),
            _const("g0", np.array([1], np.int64)),
            _const("g1", np.array([2], np.int64)),
            _const("b0", np.array([2], np.int64)),
            _const("b1", np.array([3], np.int64)),
            _const("axis_c", np.array([1], np.int64)),
            _const("margin", np.array([MARGIN], np.float32)),
            _const("xrow", xrow),
            _const("ycol", ycol),
            _const("xinv", xinv),
            _const("yinv", yinv),
            _const("grid_shape", np.array([1, 1, SIZE, SIZE], np.int64)),
            _const("limit", np.array([[np.float32(SIZE - 1)]], np.float32)),
            _const("one11", np.array([[np.float32(1)]], np.float32)),
            _const("half11", np.array([[np.float32(0.5)]], np.float32)),
            _const("u2", np.array([2], np.int64)),
            _const("z", np.zeros((1, 1, 1), np.float32)),
        ],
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
