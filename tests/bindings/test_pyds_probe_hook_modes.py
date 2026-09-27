# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Sample hooks target the promised pads, caps, sink and output encoder."""

import os
import pathlib
import runpy
import subprocess
import sys
import tempfile


def check_mode(mode):
    import gi

    gi.require_version("Gst", "1.0")
    from gi.repository import Gst

    Gst.init(None)
    os.environ["MAINSTREAM_PYDS_PROBE_META"] = mode
    with tempfile.TemporaryDirectory() as tmp:
        os.environ["MAINSTREAM_PYDS_FLOW_DIR"] = tmp
        check_loaded_mode(mode, Gst)


def check_loaded_mode(mode, Gst):
    probes = []
    callbacks = []
    original_add_probe = Gst.Pad.add_probe

    def add_probe(pad, probe_type, callback, *args):
        probes.append((pad.get_parent_element().get_name(), probe_type, callback.__name__))
        callbacks.append(callback)
        return original_add_probe(pad, probe_type, callback, *args)

    Gst.Pad.add_probe = add_probe
    original_make = Gst.ElementFactory.make

    def make(factory, name=None):
        return original_make("identity" if factory in ("nvinfer", "nvof") else factory, name)

    Gst.ElementFactory.make = staticmethod(make)
    hook = runpy.run_path(str(pathlib.Path(__file__).parent / "pyds_probe_meta_hook.py"))
    target = {
        "opticalflow": ("queue", "q_after_ofvisual"),
        "preprocess": ("nvinfer", "primary-inference"),
        "imagedata": ("nvinfer", "primary-inference"),
    }[mode]
    target_element = Gst.ElementFactory.make(*target)
    expected = [(target[1], Gst.PadProbeType.BUFFER, "adapt")]
    if mode == "imagedata":
        expected.insert(0, (target[1], Gst.PadProbeType.BUFFER, "capture_image"))
    assert probes == expected
    if mode == "preprocess":
        encoder = Gst.ElementFactory.make("nvv4l2h264enc", "encoder")
        assert encoder.get_factory().get_name() == "x264enc"
        encoder.set_property("bitrate", 4000000)
        encoder.set_property("insert-sps-pps", 1)
        assert encoder.get_property("bitrate") == 4000
        filter_ = Gst.ElementFactory.make("capsfilter", "filter")
        filter_.set_property("caps", Gst.Caps.from_string("video/x-raw(memory:NVMM),format=I420"))
        assert filter_.get_property("caps").is_equal(
            Gst.Caps.from_string("video/x-raw,format=I420")
        )
    elif mode == "imagedata":
        import ctypes
        import gc

        import numpy as np
        import pyds

        renderer = Gst.ElementFactory.make("nveglglessink", "nvvideo-renderer")
        assert renderer.get_factory().get_name() == "fakesink"
        filter_ = Gst.ElementFactory.make("capsfilter", "filter1")
        filter_.set_property("caps", Gst.Caps.from_string("video/x-raw(memory:NVMM),format=RGBA"))
        assert filter_.get_property("caps").is_equal(
            Gst.Caps.from_string("video/x-raw,format=RGBA")
        )
        caps = Gst.Caps.from_string("video/x-raw,format=RGBA,width=2,height=1,framerate=15/1")
        buffer = Gst.Buffer.new_wrapped(bytes(range(16)))
        first = hook["rgba_from_buffer"](buffer, caps, 0)
        second = hook["rgba_from_buffer"](buffer, caps, 1)
        assert first.shape == (1, 2, 4) and second.shape == (1, 2, 4)
        assert np.array_equal(first.reshape(-1), np.arange(8, dtype=np.uint8))
        assert np.array_equal(second.reshape(-1), np.arange(8, 16, dtype=np.uint8))
        state = hook["get_image_surface"].__globals__
        state["image_buffers"][hash(buffer)] = (buffer, caps)
        copied = pyds.get_nvds_buf_surface(hash(buffer), 1)
        state["image_buffers"].clear()
        del buffer
        gc.collect()
        assert np.array_equal(copied.reshape(-1), np.arange(8, 16, dtype=np.uint8))
        buffer = Gst.Buffer.new_wrapped(bytes(range(16)))
        try:
            hook["rgba_from_buffer"](buffer, caps, 2)
        except ValueError:
            pass
        else:
            raise AssertionError("accepted an out-of-range RGBA batch_id")
        tiler = Gst.ElementFactory.make("identity", "nvtiler")

        def tiler_sink_pad_buffer_probe(_pad, _info, _data):
            return Gst.PadProbeReturn.OK

        tiler.get_static_pad("sink").add_probe(
            Gst.PadProbeType.BUFFER, tiler_sink_pad_buffer_probe, None
        )
        assert probes[-1] == ("nvtiler", Gst.PadProbeType.BUFFER, "safe_image_probe")

        class EmptyInfo:
            def get_buffer(self):
                return None

        assert (
            callbacks[-1](tiler.get_static_pad("sink"), EmptyInfo(), None) == Gst.PadProbeReturn.OK
        )
        fixture = ctypes.CDLL(os.environ["PYDS_SUITE_FIXTURE"])
        fixture.pyds_suite_test_attach_nv12_batch.argtypes = [ctypes.c_void_p]
        fixture.pyds_suite_test_attach_nv12_batch.restype = ctypes.c_uint
        batch_buffer = Gst.Buffer.new()
        assert fixture.pyds_suite_test_attach_nv12_batch(hash(batch_buffer)) == 2
        tiler_buffer = batch_buffer.copy_deep()
        assert hash(tiler_buffer) != hash(batch_buffer)

        def tiler_sink_pad_buffer_probe(_pad, info, _data):
            first_frame = pyds.get_nvds_buf_surface(hash(info.get_buffer()), 0)
            second_frame = pyds.get_nvds_buf_surface(hash(info.get_buffer()), 1)
            assert first_frame.shape == second_frame.shape == (2, 4, 4)
            assert int(second_frame[0, 0, 0]) - int(first_frame[0, 0, 0]) > 100
            return Gst.PadProbeReturn.OK

        tiler.get_static_pad("sink").add_probe(
            Gst.PadProbeType.BUFFER, tiler_sink_pad_buffer_probe, None
        )

        class BatchInfo:
            def get_buffer(self):
                return tiler_buffer

        class SourceInfo:
            def get_buffer(self):
                return batch_buffer

        assert (
            callbacks[0](target_element.get_static_pad("sink"), SourceInfo(), None)
            == Gst.PadProbeReturn.OK
        )
        assert (
            callbacks[-1](tiler.get_static_pad("sink"), BatchInfo(), None) == Gst.PadProbeReturn.OK
        )
    elif mode == "opticalflow":
        Gst.ElementFactory.make("nvof", "nvopticalflow")
        assert probes[-1] == ("nvopticalflow", Gst.PadProbeType.BUFFER, "capture")
        actual_pipeline = Gst.Pipeline.new("flow-lifecycle-test")
        actual_pipeline.set_state(Gst.State.PLAYING)
        assert hook["pipeline_set_state"].__globals__["flow_pipeline"] is actual_pipeline
        actual_pipeline.set_state(Gst.State.NULL)
        with tempfile.TemporaryDirectory() as tmp:
            os.environ["MAINSTREAM_PYDS_FLOW_DIR"] = tmp
            state = hook["end_flow_after_image"].__globals__

            class Pipeline:
                def __init__(self):
                    self.events = []

                def get_by_name(self, name):
                    assert name == "q_after_ofvisual"
                    return self

                def get_static_pad(self, name):
                    assert name == "src"
                    return self

                def push_event(self, event):
                    self.events.append(event.type)
                    return True

            pipeline = Pipeline()
            state["flow_pipeline"] = pipeline
            state["flow_meta_seen"] = 1
            assert hook["end_flow_after_image"]() is True
            image = pathlib.Path(tmp) / "stream_0" / "frame_1.jpg"
            image.parent.mkdir()
            image.write_bytes(b"bad")
            assert hook["end_flow_after_image"]() is True
            image.write_bytes(b"\xff\xd8\xff\xd9")
            assert hook["end_flow_after_image"]() is False
            assert pipeline.events == [Gst.EventType.EOS]
            live = Gst.parse_launch(
                "videotestsrc is-live=true ! queue name=q_after_ofvisual ! fakesink sync=false"
            )
            try:
                live.set_state(Gst.State.PLAYING)
                live.get_state(2 * Gst.SECOND)
                assert hook["end_flow_after_image"]() is False
                message = live.get_bus().timed_pop_filtered(
                    2 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR
                )
                assert message is not None and message.type == Gst.MessageType.EOS
            finally:
                live.set_state(Gst.State.NULL)


def main():
    if len(sys.argv) > 1:
        check_mode(sys.argv[1])
        return
    for mode in ("opticalflow", "preprocess", "imagedata"):
        subprocess.run([sys.executable, __file__, mode], env=os.environ, check=True, timeout=10)
    print("sample-specific probe metadata hook modes passed")


if __name__ == "__main__":
    main()
