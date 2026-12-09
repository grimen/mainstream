"""Open four-camera videos, calibrations, and the PeopleNet stand-in ONNX."""
import shutil
import subprocess
import sys
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

from hash_assets import dataset_sha256, file_sha256

ROOT = Path(__file__).resolve().parents[3]
FIXTURE = ROOT / "tests/fixtures/tracker_3d_multi_view/open"
POSE_SRC = ROOT / "tests/fixtures/tracker_3d/models"
CAM_SRC = ROOT / "src/apps/reference_apps/deepstream-tracker-3d/configs/camInfo.yml"


def write_video(path):
    path.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            "ffmpeg", "-y", "-f", "lavfi", "-i", "color=c=gray:s=64x64:r=10:d=1.6",
            "-frames:v", "16", "-pix_fmt", "yuv420p", "-c:v", "libx264", "-g", "16",
            str(path),
        ],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )


def write_detector(path):
    def conv(name, bias):
        # 1e-4 stays nonzero in FP16. 1e-8 flushes to zero and lets MIGraphX drop the input.
        weight = numpy_helper.from_array(np.full((4, 3, 1, 1), np.float32(1e-4)), name + "_w")
        bias_t = numpy_helper.from_array(np.asarray(bias, dtype=np.float32), name + "_b")
        axes = numpy_helper.from_array(np.asarray([1], dtype=np.int64), name + "_axes")
        nodes = [
            helper.make_node("Conv", ["pooled", weight.name, bias_t.name], [name + "_nchw"]),
            helper.make_node("Flatten", [name + "_nchw"], [name + "_flat"], axis=1),
            helper.make_node("Unsqueeze", [name + "_flat", axes.name], [name]),
        ]
        return nodes, [weight, bias_t, axes]

    box_nodes, box_init = conv("pred_boxes", [0.5, 0.55, 0.2, 0.35])
    logit_nodes, logit_init = conv("pred_logits", [-8.0, 6.0, -8.0, -8.0])
    nodes = [helper.make_node("GlobalAveragePool", ["images"], ["pooled"])]
    nodes.extend(box_nodes)
    nodes.extend(logit_nodes)
    graph = helper.make_graph(
        nodes,
        "peoplenet_open",
        [helper.make_tensor_value_info("images", TensorProto.FLOAT, ["N", 3, 544, 960])],
        [
            helper.make_tensor_value_info("pred_boxes", TensorProto.FLOAT, ["N", 1, 4]),
            helper.make_tensor_value_info("pred_logits", TensorProto.FLOAT, ["N", 1, 4]),
        ],
        box_init + logit_init,
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    path.parent.mkdir(parents=True, exist_ok=True)
    onnx.save(model, path)


def main():
    videos = FIXTURE / "videos"
    cams = FIXTURE / "camInfo"
    models = FIXTURE / "models"
    videos.mkdir(parents=True, exist_ok=True)
    cams.mkdir(parents=True, exist_ok=True)
    models.mkdir(parents=True, exist_ok=True)
    first = videos / "Warehouse_Synthetic_Cam001.mp4"
    write_video(first)
    for index in range(2, 5):
        shutil.copyfile(first, videos / f"Warehouse_Synthetic_Cam00{index}.mp4")
    for index in range(1, 5):
        shutil.copyfile(CAM_SRC, cams / f"Warehouse_Synthetic_Cam00{index}.yml")
    detector = models / "peoplenet_transformer_model_op17.onnx"
    write_detector(detector)
    pose = models / "bodypose3dnet_accuracy.onnx"
    engine = models / "bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine"
    shutil.copyfile(POSE_SRC / pose.name, pose)
    shutil.copyfile(POSE_SRC / engine.name, engine)
    if pose.read_bytes() != engine.read_bytes():
        raise SystemExit("pose engine is not a byte copy of the ONNX")
    print("dataset_sha256", dataset_sha256(FIXTURE))
    print("detector_sha256", file_sha256(detector))
    print("pose_model_sha256", file_sha256(pose))


if __name__ == "__main__":
    sys.exit(main())
