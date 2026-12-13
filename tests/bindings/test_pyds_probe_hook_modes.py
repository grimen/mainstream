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
    Gst.ElementFactory.make(*target)
    expected = [(target[1], Gst.PadProbeType.BUFFER, "adapt")]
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
        import pyds

        # Headless: only the EGL renderer becomes a fakesink.
        renderer = Gst.ElementFactory.make("nveglglessink", "nvvideo-renderer")
        assert renderer.get_factory().get_name() == "fakesink"
        # The sample's NVMM RGBA capsfilter and pyds.get_nvds_buf_surface are
        # what DS runs: the hook leaves both alone, so the probe reads the
        # converter's batch surface itself.
        filter_ = Gst.ElementFactory.make("capsfilter", "filter1")
        nvmm_rgba = Gst.Caps.from_string("video/x-raw(memory:NVMM),format=RGBA")
        filter_.set_property("caps", nvmm_rgba)
        assert filter_.get_property("caps").is_equal(nvmm_rgba)
        assert pyds.get_nvds_buf_surface.__module__ == "pyds_lite"
        tiler = Gst.ElementFactory.make("identity", "nvtiler")

        def tiler_sink_pad_buffer_probe(_pad, _info, _data):
            return Gst.PadProbeReturn.OK

        tiler.get_static_pad("sink").add_probe(
            Gst.PadProbeType.BUFFER, tiler_sink_pad_buffer_probe, None
        )
        assert probes[-1] == ("nvtiler", Gst.PadProbeType.BUFFER, "tiler_sink_pad_buffer_probe")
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
