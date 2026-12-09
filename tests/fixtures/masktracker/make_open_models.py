#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Open clip, PeopleNet, and SAM2 graphs for the MaskTracker sample.

No torch and no downloaded weights. PeopleNet is a 3x544x960 detector whose
center follows a bright rectangle: a same-rank conv, a same-shape scale, and
Gemm. The three SAM2 graphs are tiny and each input is an operand. Numbers
are fixed before any acceptance run. MIGraphX sees no rank-0 reduction.
"""

from __future__ import annotations

import hashlib
import subprocess
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

REPO = Path(__file__).resolve().parents[3]
FIXTURE = Path(__file__).resolve().parent
PEOPLE = REPO / "src/apps/reference_apps/deepstream-masktracker/models/PeopleNet"
CLIP = REPO / "src/apps/reference_apps/deepstream-masktracker/streams/bodypose.mp4"

FRAME_W = 1920
FRAME_H = 1080
FPS = 10
NFRAMES = 8
RECT_W = 160
RECT_H = 200
RECT_X0 = 100
RECT_Y0 = 400
RECT_DX = 24
NET_C, NET_H, NET_W = 3, 544, 960
BIN = 10
NBINS = NET_W // BIN


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save_model(model: onnx.ModelProto, path: Path) -> str:
    onnx.checker.check_model(model)
    path.parent.mkdir(parents=True, exist_ok=True)
    onnx.save(model, path)
    digest = sha256(path)
    print(f"{digest}  {path.relative_to(REPO)}")
    return digest


def f32(name: str, array: np.ndarray):
    return numpy_helper.from_array(np.ascontiguousarray(array, dtype=np.float32), name)


def i64(name: str, values: list[int]):
    return numpy_helper.from_array(np.array(values, np.int64), name)


def peoplenet() -> None:
    """[1,3,544,960] -> [1,3,7] YOLO rows whose cx tracks the bright mass."""
    ramp = (np.arange(NBINS, dtype=np.float32) + 0.5).reshape(NBINS, 1)
    ones = np.ones((NBINS, 1), np.float32)
    scale = np.full((1, NBINS), 4096.0, np.float32)
    weight = np.ones((1, NET_C, NET_H, BIN), np.float32)
    nodes = [
        helper.make_node(
            "Conv",
            ["input_1", "conv_w"],
            ["profile"],
            kernel_shape=[NET_H, BIN],
            strides=[NET_H, BIN],
        ),
        helper.make_node("Reshape", ["profile", "prof_shape"], ["prof2"]),
        helper.make_node("Div", ["prof2", "scale"], ["scaled"]),
        helper.make_node("Gemm", ["scaled", "ramp"], ["weighted"]),
        helper.make_node("Gemm", ["scaled", "ones"], ["mass"]),
        helper.make_node("Add", ["mass", "eps"], ["denom"]),
        helper.make_node("Div", ["weighted", "denom"], ["bin"]),
        helper.make_node("Mul", ["bin", "ten"], ["cx"]),
        helper.make_node("Sub", ["cx", "two"], ["cx0"]),
        helper.make_node("Add", ["cx", "two"], ["cx2"]),
        helper.make_node(
            "Concat",
            ["cx0", "cy", "bw", "bh", "score", "z", "z"],
            ["row0"],
            axis=1,
        ),
        helper.make_node(
            "Concat",
            ["cx", "cy", "bw", "bh", "score", "z", "z"],
            ["row1"],
            axis=1,
        ),
        helper.make_node(
            "Concat",
            ["cx2", "cy", "bw", "bh", "score", "z", "z"],
            ["row2"],
            axis=1,
        ),
        helper.make_node("Concat", ["row0", "row1", "row2"], ["rows"], axis=0),
        helper.make_node("Unsqueeze", ["rows", "axes0"], ["output"]),
    ]
    inits = [
        f32("conv_w", weight),
        i64("prof_shape", [1, NBINS]),
        f32("scale", scale),
        f32("ramp", ramp),
        f32("ones", ones),
        f32("eps", np.array([[1e-3]], np.float32)),
        f32("ten", np.array([[float(BIN)]], np.float32)),
        f32("two", np.array([[2.0]], np.float32)),
        f32("cy", np.array([[252.0]], np.float32)),
        f32("bw", np.array([[80.0]], np.float32)),
        f32("bh", np.array([[100.8]], np.float32)),
        f32("score", np.array([[0.95]], np.float32)),
        f32("z", np.array([[0.0]], np.float32)),
        i64("axes0", [0]),
    ]
    graph = helper.make_graph(
        nodes,
        "peoplenet_open",
        [helper.make_tensor_value_info("input_1", TensorProto.FLOAT, [1, NET_C, NET_H, NET_W])],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 3, 7])],
        inits,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    save_model(model, PEOPLE / "resnet34_peoplenet.onnx")
    engine = PEOPLE / "resnet34_peoplenet.onnx_b1_gpu0_fp16.engine"
    engine.write_bytes((PEOPLE / "resnet34_peoplenet.onnx").read_bytes())
    (PEOPLE / "labels.txt").write_text("person\nbag\nface\n")
    print(f"labels  {(PEOPLE / 'labels.txt').relative_to(REPO)}")


def gemm_model(
    path: Path,
    graph_name: str,
    in_name: str,
    in_n: int,
    out_name: str,
    out_shape: list[int],
    weight: np.ndarray,
    bias: np.ndarray,
) -> None:
    nodes = [
        helper.make_node("Gemm", [in_name, "W"], ["gemm"]),
        helper.make_node("Add", ["gemm", "B"], ["flat"]),
        helper.make_node("Reshape", ["flat", "out_shape"], [out_name]),
    ]
    inits = [
        f32("W", weight),
        f32("B", bias),
        i64("out_shape", out_shape),
    ]
    graph = helper.make_graph(
        nodes,
        graph_name,
        [helper.make_tensor_value_info(in_name, TensorProto.FLOAT, [1, in_n])],
        [helper.make_tensor_value_info(out_name, TensorProto.FLOAT, out_shape)],
        inits,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    save_model(model, path)


def sam2() -> None:
    eye = np.zeros((4, 8), np.float32)
    eye[np.arange(4), np.arange(4)] = 1.0
    gemm_model(
        FIXTURE / "sam2_image_encoder.onnx",
        "sam2_image_encoder",
        "bbox",
        4,
        "embedding",
        [1, 8],
        eye,
        np.zeros((1, 8), np.float32),
    )
    # Memory update keeps the new embedding (the second half of the packed state).
    nodes = [
        helper.make_node(
            "Slice",
            ["memory_in", "starts", "ends", "axes", "steps"],
            ["memory_out"],
        )
    ]
    inits = [
        i64("starts", [0, 8]),
        i64("ends", [1, 16]),
        i64("axes", [0, 1]),
        i64("steps", [1, 1]),
    ]
    graph = helper.make_graph(
        nodes,
        "sam2_memory",
        [helper.make_tensor_value_info("memory_in", TensorProto.FLOAT, [1, 16])],
        [helper.make_tensor_value_info("memory_out", TensorProto.FLOAT, [1, 8])],
        inits,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    save_model(model, FIXTURE / "sam2_memory.onnx")

    # Decoder: live Gemm plus a constant ones mask. Output stays above 0.5.
    weight = np.full((8, 64), 1e-6, np.float32)
    bias = np.ones((1, 64), np.float32)
    gemm_model(
        FIXTURE / "sam2_mask_decoder.onnx",
        "sam2_mask_decoder",
        "memory",
        8,
        "mask",
        [1, 1, 8, 8],
        weight,
        bias,
    )


def expected_centers() -> list[float]:
    sx = NET_W / FRAME_W
    centers = []
    for frame in range(NFRAMES):
        left = (RECT_X0 + frame * RECT_DX) * sx
        centers.append(left + (RECT_W * sx) / 2.0)
    if not all(centers[i + 1] - centers[i] > 8.0 for i in range(len(centers) - 1)):
        raise SystemExit(f"clip centers do not move: {centers}")
    print("network_cx", " ".join(f"{c:.2f}" for c in centers))
    return centers


def write_clip() -> None:
    expected_centers()
    CLIP.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        "ffmpeg",
        "-y",
        "-loglevel",
        "error",
        "-f",
        "rawvideo",
        "-pix_fmt",
        "rgb24",
        "-s",
        f"{FRAME_W}x{FRAME_H}",
        "-r",
        str(FPS),
        "-i",
        "-",
        "-an",
        "-c:v",
        "libx264",
        "-qp",
        "0",
        "-pix_fmt",
        "yuv420p",
        "-movflags",
        "+faststart",
        str(CLIP),
    ]
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    assert proc.stdin is not None
    for frame in range(NFRAMES):
        image = np.zeros((FRAME_H, FRAME_W, 3), np.uint8)
        x = RECT_X0 + frame * RECT_DX
        y = RECT_Y0
        image[y : y + RECT_H, x : x + RECT_W, :] = 255
        proc.stdin.write(image.tobytes())
    proc.stdin.close()
    if proc.wait() != 0:
        raise SystemExit("ffmpeg failed")
    print(f"{sha256(CLIP)}  {CLIP.relative_to(REPO)}  {FRAME_W}x{FRAME_H} fps={FPS}")


def main() -> None:
    peoplenet()
    sam2()
    write_clip()


if __name__ == "__main__":
    main()
