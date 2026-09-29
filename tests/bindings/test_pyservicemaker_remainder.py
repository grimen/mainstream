#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""T1/T2/C1 remainder. Imports pyservicemaker and reads the real meta/pipeline."""

from __future__ import annotations

import importlib.util
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "src" / "bindings"))


def _gst():
    import gi

    gi.require_version("Gst", "1.0")
    from gi.repository import Gst

    Gst.init(None)
    return Gst


def check_tensor_and_user():
    import pyds_lite
    from pyservicemaker.metadata import BatchMetadata

    buf = pyds_lite._test_gst_buffer_with_batch(1)
    try:
        batch = pyds_lite.gst_buffer_get_nvds_batch_meta(buf)
        frame = pyds_lite.nvds_acquire_frame_meta_from_pool(batch)
        pyds_lite.nvds_add_frame_meta_to_batch(batch, frame)
        tensor = pyds_lite._test_alloc_tensor()
        user = pyds_lite.nvds_acquire_user_meta_from_pool(batch)
        user.user_meta_data = tensor
        user.base_meta.meta_type = pyds_lite.NvDsMetaType.NVDSINFER_TENSOR_OUTPUT_META
        pyds_lite.nvds_add_user_meta_to_frame(frame, user)
        seg = pyds_lite._alloc_segmentation_meta(4, 3, 2)
        pyds_lite._seg_set_class(seg, 1, 2, 7)
        seg_user = pyds_lite.nvds_acquire_user_meta_from_pool(batch)
        seg_user.user_meta_data = seg
        seg_user.base_meta.meta_type = pyds_lite.NvDsMetaType.NVDSINFER_SEGMENTATION_META
        pyds_lite.nvds_add_user_meta_to_frame(frame, seg_user)
        custom = pyds_lite.nvds_acquire_user_meta_from_pool(batch)
        custom.base_meta.meta_type = pyds_lite.NvDsMetaType.NVDS_START_USER_META
        pyds_lite.nvds_add_user_meta_to_frame(frame, custom)

        view = next(BatchMetadata(pyds_lite, batch).frame_items)
        tensors = list(view.tensor_items)
        assert len(tensors) == 1, tensors
        layer = tensors[0].layer(0)
        assert tensors[0].as_tensor_output() is not None
        vals = [pyds_lite.get_detections(layer.buffer, i) for i in range(3)]
        assert [abs(v - e) < 1e-6 for v, e in zip(vals, (0.25, 0.5, 0.75))] == [True, True, True]
        segs = list(view.segmentation_items)
        assert len(segs) == 1
        mask = segs[0].masks()
        addr = mask.__array_interface__["data"][0]
        import ctypes

        got = ctypes.c_int.from_address(addr + (1 * 4 + 2) * ctypes.sizeof(ctypes.c_int)).value
        assert got == 7, got
        types = {item.meta_type for item in view.user_meta_items}
        assert pyds_lite.NvDsMetaType.NVDS_START_USER_META in types
    finally:
        pyds_lite._test_gst_buffer_unref(buf)


def check_classifier_analytics_extract():
    import pyds_lite
    from pyservicemaker.metadata import BatchMetadata

    buf = pyds_lite._test_gst_buffer_with_batch(1)
    try:
        batch = pyds_lite.gst_buffer_get_nvds_batch_meta(buf)
        frame = pyds_lite.nvds_acquire_frame_meta_from_pool(batch)
        pyds_lite.nvds_add_frame_meta_to_batch(batch, frame)
        obj = pyds_lite.nvds_acquire_obj_meta_from_pool(batch)
        pyds_lite.nvds_add_obj_meta_to_frame(frame, obj)
        clf = pyds_lite.nvds_acquire_classifier_meta_from_pool(batch)
        label = pyds_lite.nvds_acquire_label_info_meta_from_pool(batch)
        label.result_label = "horn"
        pyds_lite.nvds_add_label_info_meta_to_classifier(clf, label)
        pyds_lite.nvds_add_classifier_meta_to_object(obj, clf)
        user = pyds_lite.nvds_acquire_user_meta_from_pool(batch)
        user.user_meta_data = pyds_lite._test_analytics_frame()
        user.base_meta.meta_type = pyds_lite.NvDsMetaType.NVDS_FRAME_META_NVDSANALYTICS
        pyds_lite.nvds_add_user_meta_to_frame(frame, user)
        batch.base_meta.meta_type = pyds_lite.NvDsMetaType.NVDS_AUDIO_BATCH_META

        bm = BatchMetadata(pyds_lite, batch)
        fm = next(bm.frame_items)
        obj_view = next(fm.object_items)
        labels = []
        for item in obj_view.classifier_items:
            labels.extend(item.labels())
        assert labels == ["horn"], labels
        frames = list(fm.nvdsanalytics_frame_items)
        assert frames and frames[0].as_nvdsanalytics_frame().unique_id == 9
        extracted = bm.extract(1)
        assert extracted and "horn" in extracted[0]["labels"][0], extracted
    finally:
        pyds_lite._test_gst_buffer_unref(buf)


def check_encode(Gst):
    from pyservicemaker import Flow, Pipeline

    if Gst.ElementFactory.find("x264enc") is None or Gst.ElementFactory.find("mp4mux") is None:
        raise AssertionError("x264enc and mp4mux are required for Flow.encode")
    with tempfile.TemporaryDirectory(prefix="psm-enc-") as tmp:
        dest = str(Path(tmp) / "out.mp4")
        pipeline = Pipeline("enc")
        pipeline.add("videotestsrc", "src", {"num-buffers": 12, "pattern": 0})
        flow = Flow(pipeline)
        flow._tail = "src"
        flow.encode(dest)
        names = {el.factory_name for el in pipeline._elements.values()}
        assert "x264enc" in names and "mp4mux" in names, names
        flow(timeout_s=30)
        data = Path(dest).read_bytes()
        assert data[4:8] == b"ftyp", data[:16]


def check_stream(Gst):
    from pyservicemaker import Flow, Pipeline, RenderMode

    pipeline = Pipeline("rtsp")
    pipeline.add("videotestsrc", "src", {"is-live": True, "pattern": 0})
    flow = Flow(pipeline)
    flow._tail = "src"
    flow.render(RenderMode.STREAM)
    assert flow.rtsp_url.startswith("rtsp://127.0.0.1:"), flow.rtsp_url
    pipeline.start()
    try:
        client = Gst.parse_launch(
            f"rtspsrc location={flow.rtsp_url} latency=200 protocols=tcp ! "
            "rtph264depay ! h264parse ! fakesink name=sink"
        )
        sink = client.get_by_name("sink")
        seen = {"n": 0}

        def probe(_pad, _info):
            seen["n"] += 1
            return Gst.PadProbeReturn.OK

        sink.get_static_pad("sink").add_probe(Gst.PadProbeType.BUFFER, probe)
        client.set_state(Gst.State.PLAYING)
        bus = client.get_bus()
        deadline = Gst.SECOND * 12
        while seen["n"] < 1:
            msg = bus.timed_pop_filtered(deadline, Gst.MessageType.ERROR | Gst.MessageType.EOS)
            if msg is None:
                break
            if msg.type == Gst.MessageType.ERROR:
                err, dbg = msg.parse_error()
                raise AssertionError(f"rtsp client: {err.message} ({dbg})")
            break
        assert seen["n"] >= 1, f"no RTP from {flow.rtsp_url}"
    finally:
        client.set_state(Gst.State.NULL)
        pipeline.stop()
        if flow._rtsp_loop is not None:
            flow._rtsp_loop.quit()


def check_named_and_perf(Gst):
    from pyservicemaker import CommonFactory, Flow, Pipeline, utils

    with tempfile.TemporaryDirectory(prefix="psm-mod-") as tmp:
        path = Path(tmp) / "psmprobe.py"
        path.write_text(
            "class Counter:\n"
            "    seen = 0\n"
            "    def handle_buffer(self, buffer):\n"
            "        Counter.seen += 1\n"
            "        return True\n"
        )
        spec = importlib.util.spec_from_file_location("psmprobe", path)
        module = importlib.util.module_from_spec(spec)
        sys.modules["psmprobe"] = module
        spec.loader.exec_module(module)
        made = CommonFactory.create("psmprobe.Counter", "counter")
        assert type(made).__name__ == "Counter"
        pipeline = Pipeline("probe")
        pipeline.add("videotestsrc", "src", {"num-buffers": 6, "pattern": 0})
        pipeline.add("fakesink", "sink", {"sync": False})
        pipeline.link("src", "sink")
        flow = Flow(pipeline)
        flow._tail = "src"
        flow.attach("psmprobe.Counter")
        mon = utils.PerfMonitor()
        mon.apply(pipeline, "src")
        flow._ended = True
        flow(timeout_s=20)
        assert module.Counter.seen >= 1, module.Counter.seen
        assert mon.frame_count() >= 1, mon.frame_count()


def check_dynamic():
    from pyservicemaker import Flow, Pipeline

    pipeline = Pipeline("dyn")
    flow = Flow(pipeline)
    flow.capture(["/tmp/psm-a.mp4"])
    before = len(flow._sources)
    flow.add_source("/tmp/psm-b.mp4")
    assert len(flow._sources) == before + 1
    blob = []
    for el in pipeline._elements.values():
        for key in ("uri", "location"):
            try:
                blob.append(str(el.get(key) or ""))
            except Exception:
                continue
    assert any("psm-b.mp4" in item for item in blob), blob


def main():
    Gst = _gst()
    check_tensor_and_user()
    check_classifier_analytics_extract()
    check_encode(Gst)
    check_stream(Gst)
    check_named_and_perf(Gst)
    check_dynamic()
    print("pyservicemaker T1 T2 C1 remainder passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
