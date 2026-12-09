#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Build lawful open PeopleNet and BodyPose3DNet stand-ins locally.

Neither file is a downloaded NGC model. onnx + numpy only. PeopleNet's first
graph output is output_bbox/BiasAdd:0 with shape [1, 7, 1]: one class-0 box in
network pixels (cx=480, cy=272, w=480, h=272 on the 960x544 input) so
maintain-aspect-ratio=0 maps it to the center half of whatever frame nvinfer
sees. The second output exists so output-blob-names resolves. BodyPose3DNet
emits pose2d, pose2d_org_img, pose25d, pose3d. pose25d is 34 joints of
x,y,z,confidence in the 192x256 crop, spread so recoverScale stays finite.
A zero times the input mean keeps each graph input live without moving those
constants. Run this before pinning hashes. Do not re-run it after a GPU log.
"""
import hashlib
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

FIXTURE = Path(__file__).resolve().parent
OPSET = 13


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    digest.update(path.read_bytes())
    return digest.hexdigest()


def save(model, path: Path) -> None:
    model.ir_version = 8
    onnx.checker.check_model(model)
    onnx.save(model, path)
    print(f"{path.name} {sha256(path)}")


def constant_graph(graph_name, input_shape, outputs):
    nodes = [
        helper.make_node(
            "ReduceMean", ["input"], ["mean"], axes=[0, 1, 2, 3], keepdims=0
        ),
        helper.make_node("Mul", ["mean", "zero"], ["delta"]),
    ]
    initializers = [numpy_helper.from_array(np.array(0.0, np.float32), "zero")]
    value_infos = []
    for name, array in outputs:
        init_name = "c_" + name.replace("/", "_").replace(":", "_")
        initializers.append(
            numpy_helper.from_array(np.ascontiguousarray(array, dtype=np.float32), init_name)
        )
        nodes.append(helper.make_node("Add", [init_name, "delta"], [name]))
        value_infos.append(
            helper.make_tensor_value_info(name, TensorProto.FLOAT, list(array.shape))
        )
    graph = helper.make_graph(
        nodes,
        graph_name,
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, list(input_shape))],
        value_infos,
        initializers,
    )
    return helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)])


def peoplenet():
    bbox = np.zeros((1, 7, 1), np.float32)
    bbox[0, 0, 0] = 480.0
    bbox[0, 1, 0] = 272.0
    bbox[0, 2, 0] = 480.0
    bbox[0, 3, 0] = 272.0
    bbox[0, 4, 0] = 0.95
    cov = np.zeros((1, 1, 1), np.float32)
    save(
        constant_graph(
            "bodypose_3d_peoplenet_open",
            (1, 3, 544, 960),
            [("output_bbox/BiasAdd:0", bbox), ("output_cov/Sigmoid:0", cov)],
        ),
        FIXTURE / "peoplenet_open.onnx",
    )


def bodypose():
    pose25d = np.zeros((1, 34, 4), np.float32)
    for index in range(34):
        pose25d[0, index, 0] = np.float32(10 + index * 4)
        pose25d[0, index, 1] = np.float32(20 + index * 3)
        pose25d[0, index, 2] = np.float32(0.01 * index)
        pose25d[0, index, 3] = np.float32(0.9)
    dummy = np.zeros((1, 1), np.float32)
    save(
        constant_graph(
            "bodypose_3d_bodypose3dnet_open",
            (1, 3, 256, 192),
            [
                ("pose2d", dummy),
                ("pose2d_org_img", dummy.copy()),
                ("pose25d", pose25d),
                ("pose3d", pose25d.copy()),
            ],
        ),
        FIXTURE / "bodypose3dnet_open.onnx",
    )


if __name__ == "__main__":
    peoplenet()
    bodypose()
