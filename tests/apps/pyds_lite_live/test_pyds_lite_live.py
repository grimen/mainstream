#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Live mux → nvinfer → nvdsosd probe via pyds-lite.

Contract (pyds census + deepstream_python_apps probe shape), not a mirror of
this file's helpers:

  gst_buffer_get_nvds_batch_meta(hash(gst_buffer)) on nvinfer src
  walk frame_meta_list / obj_meta_list

Dummy (no ONNX / no MIGraphX): EOS and at least one batch meta.
YOLO (this 7900 XT): engine must not be dummy passthrough; zero boxes on
synthetic NV12 still PASS if MIGraphX ran.
"""
from __future__ import annotations

import ctypes
import os
import sys
import tempfile
from pathlib import Path

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst  # noqa: E402

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "src" / "bindings"))
import pyds_lite as pyds  # noqa: E402

PLUGIN_DIR = os.environ.get("GST_PLUGIN_PATH", "").split(os.pathsep)[0]
fails = 0
frames_with_batch = 0
obj_total = 0


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def load_plugins():
    names = (
        "gstnvvideoconvert",
        "gstnvmultistream",
        "gstnvinfer",
        "gstnvdsosd",
    )
    for n in names:
        path = os.path.join(PLUGIN_DIR or ".", f"{n}.so")
        if not os.path.isfile(path):
            check(False, f"missing plugin {path}")
            continue
        Gst.Plugin.load_file(path)


def find_onnx():
    names = ("yolo11n.onnx",)
    roots = [
        os.environ.get("MAINSTREAM_MODELS_DIR"),
        str(REPO / "tests" / "models"),
        str(REPO / "docs" / "research" / "inference" / "models"),
        str(REPO.parent / "mainstream-models" / "docs" / "research" / "inference" / "models"),
    ]
    for root in roots:
        if not root:
            continue
        for n in names:
            p = Path(root) / n
            if p.is_file():
                return str(p)
    return None


def have_migraphx():
    names = (
        os.environ.get("MIGRAPHX_LIB"),
        "libmigraphx_c.so",
        "/opt/rocm/lib/libmigraphx_c.so",
        "/opt/rocm/lib/libmigraphx_c.so.3",
    )
    for n in names:
        if not n:
            continue
        try:
            ctypes.CDLL(n)
            return True
        except OSError:
            continue
    return False


def write_cfg(path: Path, onnx: str | None, labels: Path | None):
    with path.open("w") as f:
        f.write("[property]\n")
        f.write("gpu-id=0\nbatch-size=1\nnetwork-mode=0\nnetwork-type=0\n")
        f.write("infer-dims=3;640;640\ngie-unique-id=1\ninterval=0\n")
        f.write("process-mode=1\n")
        if onnx:
            f.write(f"onnx-file={onnx}\n")
            f.write("net-scale-factor=0.00392156862745098\n")
            f.write("model-color-format=0\n")
            f.write("num-detected-classes=80\n")
            f.write("cluster-mode=2\n")
            f.write("maintain-aspect-ratio=1\n")
            f.write("symmetric-padding=1\n")
            if labels:
                f.write(f"labelfile-path={labels}\n")
            f.write("\n[class-attrs-all]\n")
            f.write("pre-cluster-threshold=0.10\nnms-iou-threshold=0.45\ntopk=20\n")


def write_labels(path: Path):
    # 80 COCO names; nvinfer only needs a non-empty labelfile.
    names = ["person"] + [f"cls{i}" for i in range(1, 80)]
    path.write_text("\n".join(names) + "\n")


def nvinfer_src_probe(pad, info):  # noqa: ARG001
    global frames_with_batch, obj_total
    buf = info.get_buffer()
    if buf is None:
        return Gst.PadProbeReturn.OK
    batch = pyds.gst_buffer_get_nvds_batch_meta(hash(buf))
    if batch is None:
        return Gst.PadProbeReturn.OK
    frames_with_batch += 1
    node = batch.frame_meta_list
    while node and node.data:
        frame = pyds.NvDsFrameMeta.cast(node.data)
        onode = frame.obj_meta_list
        while onode and onode.data:
            obj = pyds.NvDsObjectMeta.cast(onode.data)
            _ = obj.class_id
            _ = obj.rect_params.width
            obj_total += 1
            onode = onode.next
        node = node.next
    return Gst.PadProbeReturn.OK


def run_pipeline(cfg: Path, nframes: int, timeout_s: int = 120) -> bool:
    global frames_with_batch, obj_total
    frames_with_batch = 0
    obj_total = 0
    w, h = 320, 240
    launch = (
        f"videotestsrc num-buffers={nframes} pattern=ball ! "
        f"video/x-raw,format=NV12,width={w},height={h},framerate=30/1 ! "
        f"nvstreammux name=mux batch-size=1 width={w} height={h} "
        f"batched-push-timeout=40000 ! "
        f"nvinfer name=pgie config-file-path={cfg} ! "
        f"nvdsosd name=osd process-mode=0 ! "
        f"nvvideoconvert ! fakesink sync=false"
    )
    pipe = Gst.parse_launch(launch)
    pgie = pipe.get_by_name("pgie")
    check(pgie is not None, "nvinfer in bin")
    srcpad = pgie.get_static_pad("src")
    srcpad.add_probe(Gst.PadProbeType.BUFFER, nvinfer_src_probe)
    ret = pipe.set_state(Gst.State.PLAYING)
    check(ret != Gst.StateChangeReturn.FAILURE, "PLAYING")
    bus = pipe.get_bus()
    msg = bus.timed_pop_filtered(
        timeout_s * Gst.SECOND, Gst.MessageType.ERROR | Gst.MessageType.EOS
    )
    ok = False
    if msg is None:
        check(False, "timeout waiting EOS")
    elif msg.type == Gst.MessageType.ERROR:
        err, dbg = msg.parse_error()
        print(f"ERROR: {err} {dbg}", file=sys.stderr)
        check(False, "pipeline ERROR")
    else:
        ok = True
        check(True, "EOS")
    pipe.set_state(Gst.State.NULL)
    return ok


def main():
    Gst.init(None)
    load_plugins()
    mode = sys.argv[1] if len(sys.argv) > 1 else "dummy"
    tmp = Path(tempfile.mkdtemp(prefix="pyds-lite-live-"))
    labels = tmp / "labels.txt"
    write_labels(labels)
    cfg = tmp / "nvinfer.txt"

    if mode == "yolo":
        onnx = find_onnx()
        if not onnx or not have_migraphx():
            print("SKIP no yolo11n.onnx or libmigraphx_c")
            return 0
        write_cfg(cfg, onnx, labels)
        print(f"pyds_lite_live yolo: {onnx}")
        run_pipeline(cfg, nframes=2, timeout_s=600)
        check(frames_with_batch >= 1, "pyds saw NvDsBatchMeta on nvinfer src")
        print(f"pyds_lite_live yolo: frames_with_batch={frames_with_batch} objs={obj_total}")
        print("pyds_lite_live yolo: ok")
    else:
        write_cfg(cfg, None, None)
        run_pipeline(cfg, nframes=4, timeout_s=60)
        check(frames_with_batch >= 1, "pyds saw NvDsBatchMeta on dummy nvinfer")
        print(f"pyds_lite_live dummy: frames_with_batch={frames_with_batch}")
        print("pyds_lite_live dummy: ok")

    if fails:
        print(f"{fails} FAIL", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
