#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import argparse
from pathlib import Path

CELLS = ((1, 1, False), (4, 4, False), (8, 8, False), (4, 4, True), (16, 16, False))


def generate(runtime, output_root, path_root, model="yolo11n.onnx"):
    output_root = output_root.resolve()
    assets = path_root / "assets"
    for sources, batch, tracker in CELLS:
        name = f"n{sources}_b{batch}_tracker{int(tracker)}"
        cell = output_root / runtime / name
        cell.mkdir(parents=True, exist_ok=True)
        engine = (
            path_root / runtime / name / ("model.engine" if runtime == "nvidia" else "model.mxr")
        )
        pgie = f"""[property]
gpu-id=0
net-scale-factor=0.00392156862745098
model-color-format=0
onnx-file={assets / model}
labelfile-path={assets / "labels_coco.txt"}
model-engine-file={engine}
custom-lib-path={assets / "libnvdsinfer_custom_impl_Yolo.so"}
parse-bbox-func-name=NvDsInferParseYoloV11
batch-size={batch}
network-mode=2
network-type=0
num-detected-classes=80
interval=0
gie-unique-id=1
infer-dims=3;640;640
cluster-mode=2
maintain-aspect-ratio=1
symmetric-padding=1
process-mode=1

[class-attrs-all]
pre-cluster-threshold=0.25
topk=300
nms-iou-threshold=0.45
"""
        (cell / "pgie.txt").write_text(pgie)
        tracker_cfg = ""
        if tracker:
            if runtime == "nvidia":
                tracker_cfg = """[tracker]
enable=1
tracker-width=960
tracker-height=544
gpu-id=0
ll-lib-file=/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so
ll-config-file=/opt/nvidia/deepstream/deepstream/samples/configs/deepstream-app/config_tracker_IOU.yml
"""
            else:
                tracker_cfg = """[tracker]
enable=1
tracker-width=960
tracker-height=544
gpu-id=0
ll-lib-file=
"""
        app = f"""[application]
enable-perf-measurement=1
perf-measurement-interval-sec=1

[source0]
enable=1
type=3
uri=file://{assets / "sample_1080p_h264_x8.mp4"}
num-sources={sources}
gpu-id=0
nvbuf-memory-type=0

[streammux]
gpu-id=0
live-source=0
batch-size={batch}
batched-push-timeout=33333
width=1920
height=1080
enable-padding=0
nvbuf-memory-type=0

[primary-gie]
enable=1
gpu-id=0
batch-size={batch}
interval=0
gie-unique-id=1
config-file=pgie.txt

{tracker_cfg}
[sink0]
enable=1
type=1
sync=0
gpu-id=0

[tests]
file-loop=1
"""
        (cell / "app.txt").write_text(app)
        if sources == 1 and not tracker:
            preflight = app.replace(
                "enable-perf-measurement=1",
                "enable-perf-measurement=1\ngie-kitti-output-dir=kitti",
            ).replace("sync=0", "sync=1")
            (cell / "preflight.txt").write_text(preflight)
        print(cell)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("runtime", choices=("nvidia", "amd"))
    parser.add_argument("root", type=Path)
    parser.add_argument("--path-root", type=Path)
    parser.add_argument("--model", default="yolo11n.onnx")
    args = parser.parse_args()
    generate(args.runtime, args.root, args.path_root or args.root.resolve(), args.model)


if __name__ == "__main__":
    main()
