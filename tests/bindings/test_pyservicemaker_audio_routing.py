#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Audio Service Maker routes from the open flow/pipeline audio sample call sites.

Contract: pyservicemaker_sample_apps/{flow_api,pipeline_api}/deepstream_audio_test_app.
The flow chooses nvinferaudio, not video nvinfer; the pipeline API links the
nvurisrcbin sometimes-pad `asrc_%u`; boxed audio-transform is a GstStructure.
A generated WAV checks the dynamic source pad without model/GPU dependencies.
"""

from __future__ import annotations

import sys
import tempfile
import wave
from pathlib import Path
from types import SimpleNamespace

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "src/bindings"))

try:
    import gi

    gi.require_version("Gst", "1.0")
    from gi.repository import Gst
except (ImportError, ValueError, OSError):
    print("SKIP no gi/GStreamer Python bindings")
    raise SystemExit(0)

from pyservicemaker import (  # noqa: E402
    Flow,
    MediaType,
    Pipeline,
    RenderMode,
    _gst,  # noqa: E402
)
from pyservicemaker.metadata import BatchMetadata  # noqa: E402
from pyservicemaker.pipeline import _set_property  # noqa: E402


class RecordingPipeline:
    def __init__(self):
        self.nodes = {}
        self.links = []

    def find(self, name):
        return self.nodes.get(name)

    def add(self, factory, name, properties=None):
        assert name not in self.nodes
        node = SimpleNamespace(
            factory_name=factory, properties=properties or {}, get=lambda key: None
        )
        self.nodes[name] = node
        return self

    def link(self, *args):
        self.links.append(args)
        return self


def test_flow_audio_graph():
    # The unchanged flow sample passes this capture→batch→infer→render shape.
    graph = RecordingPipeline()
    original = _gst.have_factory
    _gst.have_factory = lambda _name: True
    try:
        flow = Flow(graph).capture(["sample.wav"], media_types=MediaType.AUDIO)
        flow.batch(batch_size=1)
        flow.infer(
            "config_infer_audio_sonyc.txt",
            batch_size=1,
            audio_framesize=441000,
            audio_hopsize=110250,
            audio_transform="melsdb,fft_length=2560,hop_size=692",
            audio_caps="audio/x-raw, rate=44100",
        ).render(RenderMode.DISCARD, sync=False)
    finally:
        _gst.have_factory = original

    nodes = list(graph.nodes.values())
    factories = [n.factory_name for n in nodes]
    assert "nvurisrcbin" in factories
    assert "nvstreammux" in factories
    assert "nvinferaudio" in factories, factories
    assert "nvinfer" not in factories, factories
    assert "nvvideoconvert" not in factories, factories
    assert "nvdsosd" not in factories, factories
    source = next(n for n in nodes if n.factory_name == "nvurisrcbin")
    assert source.properties.get("disable-audio") is False
    infer = next(n for n in nodes if n.factory_name == "nvinferaudio")
    assert infer.properties.get("audio-framesize") == 441000
    assert infer.properties.get("audio-hopsize") == 110250
    assert "audio-caps" not in infer.properties
    audio_caps = next(n for n in nodes if n.factory_name == "capsfilter")
    assert audio_caps.properties["caps"].startswith("audio/x-raw(memory:NVMM),")
    assert any(
        len(edge) == 2 and isinstance(edge[1], tuple) and edge[1][0] == "asrc_%u"
        for edge in graph.links
    ), graph.links

    # The same media_types contract also applies to batch_capture.
    batched = RecordingPipeline()
    original = _gst.have_factory
    _gst.have_factory = lambda _name: True
    try:
        Flow(batched).batch_capture(["sample.wav"], media_types=MediaType.AUDIO).infer("cfg")
    finally:
        _gst.have_factory = original
    assert any(n.factory_name == "nvinferaudio" for n in batched.nodes.values())
    assert any(
        len(edge) == 2 and isinstance(edge[1], tuple) and edge[1][0] == "asrc_%u"
        for edge in batched.links
    )


def test_audio_transform_boxed():
    # Gst-nvinferaudio exposes a boxed GstStructure property, while the sample
    # passes the documented melsdb structure as a string.
    Gst.init(None)

    class Element:
        value = None

        def find_property(self, name):
            assert name == "audio-transform"
            return SimpleNamespace(value_type=SimpleNamespace(name="GstStructure"))

        def set_property(self, name, value):
            assert name == "audio-transform"
            self.value = value

    element = Element()
    _set_property(
        element,
        "audio_transform",
        "melsdb,fft_length=2560,hop_size=692,dsp_window=hann,num_mels=128,"
        "sample_rate=44100,p2db_ref=(float)1.0,p2db_min_power=(float)0.0,"
        "p2db_top_db=(float)80.0",
    )
    assert isinstance(element.value, Gst.Structure), type(element.value)
    assert element.value.get_name() == "melsdb"
    assert element.value.get_value("fft_length") == 2560


def test_audio_sample_metadata_contract():
    # Both unchanged SONYC sample printers call BatchMetadata.extract(n).
    # Empty batches must be safe; the live classifier run checks labels.
    batch = SimpleNamespace(frame_meta_list=None)
    assert BatchMetadata(None, batch).extract(1) == []


def test_named_audio_pad_wav():
    Gst.init(None)
    if Gst.ElementFactory.find("nvurisrcbin") is None:
        print("SKIP nvurisrcbin plugin not built; graph/boxed-property contracts passed")
        return
    with tempfile.TemporaryDirectory(prefix="psm-audio-") as temp:
        wav = Path(temp) / "tone.wav"
        with wave.open(str(wav), "wb") as writer:
            writer.setnchannels(1)
            writer.setsampwidth(2)
            writer.setframerate(16000)
            writer.writeframes(b"\x00\x00" * 8000)

        pipeline = Pipeline("named-audio-pad")
        pipeline.add("nvurisrcbin", "source", {"uri": wav.as_uri(), "disable-audio": False})
        pipeline.add("queue", "audio-queue")
        pipeline.add("fakesink", "sink", {"sync": False})
        pipeline.link(("source", "audio-queue"), ("asrc_%u", ""))
        pipeline.link("audio-queue", "sink")
        count = [0]

        def on_buffer(_pad, _info):
            count[0] += 1
            return Gst.PadProbeReturn.OK

        pipeline["sink"].gst.get_static_pad("sink").add_probe(Gst.PadProbeType.BUFFER, on_buffer)
        pipeline.start().wait(timeout_s=15)
        assert count[0] >= 1, "generated WAV must reach audio sink"


if __name__ == "__main__":
    test_flow_audio_graph()
    test_audio_transform_boxed()
    test_audio_sample_metadata_contract()
    test_named_audio_pad_wav()
    print("pyservicemaker audio routing contract passed")
