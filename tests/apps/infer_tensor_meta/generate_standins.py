#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Build open ONNX stand-ins for the tensor-meta sample.

These are not TrafficCamNet, VehicleMakeNet, or VehicleTypeNet. Each file
emits the predeclared output names and dims. A tiny input-dependent term keeps
the input in the graph; it does not move the decoded boxes or the winning
class. Run this before pinning hashes. Do not re-run it to chase a GPU log.
"""
import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

FIXTURE = Path(__file__).resolve().parents[2] / "fixtures" / "infer_tensor_meta"
OPSET = 13
GRID_W = 60
GRID_H = 34
GRID = GRID_W * GRID_H
NET_W = 960
NET_H = 544
STRIDE = 16
BBOX_NORM = 35.0
# Three identical class-0 boxes so DBSCAN (minBoxes=3, IoU eps 0.95) keeps one.
CELLS = ((20, 10), (21, 10), (20, 11))
LEFT, TOP, WIDTH, HEIGHT = 200.0, 150.0, 120.0, 100.0
COVERAGE = np.float32(0.95)


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def delta_nodes(const_names, outputs):
    """Broadcast (ReduceMean(input) * 1e-8) onto each constant output."""
    nodes = [
        helper.make_node(
            "ReduceMean", ["input"], ["mean"], axes=[0, 1, 2, 3], keepdims=0
        ),
        helper.make_node(
            "Constant",
            [],
            ["eps"],
            value=numpy_helper.from_array(np.array(1e-8, np.float32)),
        ),
        helper.make_node("Mul", ["mean", "eps"], ["delta"]),
    ]
    for const_name, output in zip(const_names, outputs):
        nodes.append(helper.make_node("Add", [const_name, "delta"], [output]))
    return nodes


def save(model, path):
    onnx.checker.check_model(model)
    path.parent.mkdir(parents=True, exist_ok=True)
    onnx.save(model, path)
    print(f"{path.name} {sha256(path)}")
    for output in model.graph.output:
        dims = [dim.dim_value for dim in output.type.tensor_type.shape.dim]
        print(f"  {output.name} {dims}")


def primary():
    cov = np.zeros((1, 4, GRID_H, GRID_W), np.float32)
    bbox = np.zeros((1, 16, GRID_H, GRID_W), np.float32)
    right = LEFT + WIDTH - 1.0
    bottom = TOP + HEIGHT - 1.0
    for w, h in CELLS:
        cov[0, 0, h, w] = COVERAGE
        gcx = (w * STRIDE + 0.5) / BBOX_NORM
        gcy = (h * STRIDE + 0.5) / BBOX_NORM
        planes = bbox[0, 0:4]
        planes[0, h, w] = np.float32(gcx - LEFT / BBOX_NORM)
        planes[1, h, w] = np.float32(gcy - TOP / BBOX_NORM)
        planes[2, h, w] = np.float32(right / BBOX_NORM - gcx)
        planes[3, h, w] = np.float32(bottom / BBOX_NORM - gcy)
    cov_name = "output_cov/Sigmoid:0"
    bbox_name = "output_bbox/BiasAdd:0"
    graph = helper.make_graph(
        delta_nodes(["cov_const", "bbox_const"], [cov_name, bbox_name]),
        "infer_tensor_meta_primary",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, NET_H, NET_W])],
        [
            helper.make_tensor_value_info(cov_name, TensorProto.FLOAT, [1, 4, GRID_H, GRID_W]),
            helper.make_tensor_value_info(bbox_name, TensorProto.FLOAT, [1, 16, GRID_H, GRID_W]),
        ],
        [
            numpy_helper.from_array(cov, "cov_const"),
            numpy_helper.from_array(bbox, "bbox_const"),
        ],
    )
    save(helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)]), FIXTURE / "primary.onnx")
    simulate_primary(cov[0], bbox[0])


def simulate_primary(cov, bbox):
    """Mirror NvDsInferParseCustomResnet plus the in-tree DBSCAN keep rule."""
    objects = []
    grid_w, grid_h = cov.shape[2], cov.shape[1]
    grid = grid_w * grid_h
    stride_x = (NET_W + grid_w - 1) // grid_w
    stride_y = (NET_H + grid_h - 1) // grid_h
    gcx = np.array([(i * stride_x + 0.5) / BBOX_NORM for i in range(grid_w)])
    gcy = np.array([(i * stride_y + 0.5) / BBOX_NORM for i in range(grid_h)])
    for h in range(grid_h):
        for w in range(grid_w):
            if cov[0, h, w] < 0.2:
                continue
            x1 = (bbox[0, h, w] - gcx[w]) * -BBOX_NORM
            y1 = (bbox[1, h, w] - gcy[h]) * -BBOX_NORM
            x2 = (bbox[2, h, w] + gcx[w]) * BBOX_NORM
            y2 = (bbox[3, h, w] + gcy[h]) * BBOX_NORM
            left = min(max(x1, 0), NET_W - 1)
            top = min(max(y1, 0), NET_H - 1)
            width = min(max(x2, 0), NET_W - 1) - left + 1
            height = min(max(y2, 0), NET_H - 1) - top + 1
            objects.append((left, top, width, height, float(cov[0, h, w])))
    if len(objects) < 3:
        raise SystemExit(f"parser produced {len(objects)} boxes, DBSCAN needs 3")
    area = objects[0][2] * objects[0][3]
    limit = (60.0 * len(objects)) ** 2
    stream_w = objects[0][2] * 1280 / NET_W
    stream_h = objects[0][3] * 720 / NET_H
    print(
        f"  simulated boxes={len(objects)} area={area:.1f} limit={limit:.1f} "
        f"stream={stream_w:.1f}x{stream_h:.1f}"
    )
    if area > limit or stream_w < 64 or stream_h < 64:
        raise SystemExit("simulated box would be dropped or skipped by SGIE")


def classifier(path, classes, winner=0.95):
    scores = np.zeros((1, classes, 1, 1), np.float32)
    scores[0, 0, 0, 0] = np.float32(winner)
    name = "predictions/Softmax:0"
    graph = helper.make_graph(
        delta_nodes(["scores_const"], [name]),
        path.stem,
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, [1, 3, 64, 64])],
        [helper.make_tensor_value_info(name, TensorProto.FLOAT, [1, classes, 1, 1])],
        [numpy_helper.from_array(scores, "scores_const")],
    )
    save(helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)]), path)


def main():
    primary()
    classifier(FIXTURE / "vehicle_make.onnx", 20)
    classifier(FIXTURE / "vehicle_type.onnx", 6)


if __name__ == "__main__":
    main()
