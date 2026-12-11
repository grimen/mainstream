# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""pyservicemaker — Pipeline/Flow over mainstream gst factories.

NVIDIA: ``from pyservicemaker import Pipeline, Flow``
GREEN ``src/service-maker/**`` is the read-only contract. This package does not
compile NVIDIA CUDA service-maker apps or lidar modules.

v1: Pipeline.add/link/start/wait and Flow.batch_capture/inject/infer/render
using nvstreammux, nvvideoconvert, nvinfer, nvdsosd, nvv4l2decoder.
Flow.fork (tee fan-out), YAML list/pad-qualified edges, and the
BatchMetadataOperator write surface (acquire_object_meta, append, add_rect/…).
"""

# osd is a module (samples: `from pyservicemaker import osd` then osd.Text).
from . import osd as osd  # noqa: F401
from .buffer import (
    Buffer,
    BufferProvider,
    BufferRetriever,
    ColorFormat,
    Feeder,
    Receiver,
    as_tensor,
)
from .flow import Flow, MediaType, RenderMode
from .metadata import BatchMetadata, DisplayMetadata, FrameMetadata, ObjectMetadata
from .osd import Color, Font, FontFamily, Line, Rect, Text
from .pipeline import (
    DynamicSourceMessage,
    Element,
    EOSMessage,
    Message,
    Pipeline,
    PipelineState,
    StateTransitionMessage,
)
from .probe import BatchMetadataOperator, BufferOperator, Probe


class postprocessing:
    class ObjectDetectorOutputConverter:
        def __call__(self, output_layers):
            _ = output_layers
            return []


class CommonFactory:
    @staticmethod
    def create(plugin_name, object_name):
        _ = object_name
        if plugin_name == "smart_recording_action":
            from ._smart_record import SmartRecordingAction

            return SmartRecordingAction()
        from ._named import resolve_named

        return resolve_named(plugin_name)


class SensorInfo:
    def __init__(self, sensor_id="", sensor_name="", uri=""):
        self.sensor_id = sensor_id
        self.sensor_name = sensor_name
        self.uri = uri


class SourceConfig:
    def __init__(self):
        self.sensor_list = []
        self.camera_list = []
        self.source_type = ""
        self.source_properties = {}

    def load(self, path):
        from pathlib import Path

        import yaml

        config = yaml.safe_load(Path(path).read_text()) or {}
        source = config.get("source-config") or {}
        self.source_type = str(source.get("source-bin") or "")
        self.source_properties = dict(source.get("properties") or {})
        self.sensor_list = [
            SensorInfo(
                sensor_id=str(item.get("sensor-id") or ""),
                sensor_name=str(item.get("sensor-name") or ""),
                uri=str(item.get("uri") or ""),
            )
            for item in config.get("source-list") or []
            if isinstance(item, dict)
        ]
        self.camera_list = list(config.get("camera-list") or [])
        return self


class RecordConfig:
    def __init__(self, recording_type="local", **kwargs):
        self.recording_type = recording_type
        for key, value in kwargs.items():
            setattr(self, key, value)


class utils:  # noqa: N801 — NVIDIA import is `from pyservicemaker import utils`
    class EngineFileMonitor:
        def __init__(self, element, engine_file):
            self.element = element
            self.engine_file = engine_file
            self.started = False

        def start(self):
            self.started = True

    class PerfMonitor:
        def __init__(self, *args, **kwargs):
            _ = (args, kwargs)
            self._frames = 0
            self._streams = set()
            self._probe = None

        def handle_buffer(self, buffer):
            _ = buffer
            self._frames += 1
            return True

        def apply(self, pipeline, element_name=None):
            from .pipeline import Element
            from .probe import Probe

            if isinstance(pipeline, Element):
                # DS form, as deepstream_test5 calls it: apply(element, pad name).
                self._probe = Probe("perf", self)
                self._probe.attach(pipeline, element_name or "sink")
                return self
            if element_name is None:
                if not pipeline._elements:
                    raise RuntimeError("PerfMonitor.apply: pipeline has no elements")
                element_name = next(reversed(pipeline._elements))
            self._probe = Probe("perf", self)
            self._probe.attach(pipeline[element_name])
            pipeline._probes.append(self._probe)
            return self

        def frame_count(self):
            return self._frames

        def add_stream(self, *args, **kwargs):
            if args:
                self._streams.add(args[0])

        def remove_stream(self, *args, **kwargs):
            if args:
                self._streams.discard(args[0])


class signal:  # noqa: N801
    class Emitter:
        def attach(self, *args, **kwargs):
            _ = (args, kwargs)

        def set(self, properties=None):
            _ = properties


__all__ = [
    "BatchMetadata",
    "BatchMetadataOperator",
    "Buffer",
    "BufferOperator",
    "BufferProvider",
    "BufferRetriever",
    "Color",
    "ColorFormat",
    "CommonFactory",
    "DisplayMetadata",
    "DynamicSourceMessage",
    "EOSMessage",
    "Element",
    "Feeder",
    "Flow",
    "Font",
    "FontFamily",
    "FrameMetadata",
    "Line",
    "MediaType",
    "Message",
    "ObjectMetadata",
    "Pipeline",
    "PipelineState",
    "Probe",
    "Receiver",
    "Rect",
    "RecordConfig",
    "RenderMode",
    "SensorInfo",
    "SourceConfig",
    "StateTransitionMessage",
    "Text",
    "as_tensor",
    "osd",
    "postprocessing",
    "signal",
    "utils",
]
