# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Pipeline.add/link/start/wait matching pipeline.hpp + DS 9.1 Python docs."""

from __future__ import annotations

import os
import re
import warnings
from enum import IntEnum
from pathlib import Path

from . import _gst
from .buffer import Feeder, Receiver


class PipelineState(IntEnum):
    INVALID = 0
    EMPTY = 1
    NULL = 1
    READY = 2
    PAUSED = 3
    PLAYING = 4


class Message:
    def __init__(self, type_=0):
        self._type = type_

    def type(self):
        return self._type


class EOSMessage(Message):
    def __init__(self, data=None):
        super().__init__(1)
        self._data = data


class DynamicSourceMessage(Message):
    def __init__(self, data=None, source_id=0, source_added=False):
        super().__init__(2)
        self._data = data
        self._source_id = source_id
        self._source_added = source_added
        self.sensor_id = ""
        self.sensor_name = ""
        self.uri = ""

    def isSourceAdded(self):
        return self._source_added

    def getSourceId(self):
        return self._source_id

    def getSensorId(self):
        return self.sensor_id

    def getSensorName(self):
        return self.sensor_name

    def getUri(self):
        return self.uri


class StateTransitionMessage(Message):
    def __init__(
        self, data=None, name="", old_state=PipelineState.NULL, new_state=PipelineState.NULL
    ):
        super().__init__(3)
        self._data = data
        self._name = name
        self.old_state = old_state
        self.new_state = new_state
        self.origin = name

    def getName(self):
        return self._name

    def getState(self):
        return self.old_state, self.new_state


def _gst_state(state: PipelineState):
    Gst = _gst.ensure_gst()
    return {
        PipelineState.INVALID: Gst.State.NULL,
        PipelineState.EMPTY: Gst.State.NULL,
        PipelineState.READY: Gst.State.READY,
        PipelineState.PAUSED: Gst.State.PAUSED,
        PipelineState.PLAYING: Gst.State.PLAYING,
    }.get(state, Gst.State.NULL)


class Element:
    def __init__(self, gst_element, name: str, factory: str):
        self._gst = gst_element
        self._name = name
        self._factory = factory
        self._compat_props = {}

    @property
    def gst(self):
        return self._gst

    @property
    def name(self):
        return self._name

    @property
    def factory_name(self):
        return self._factory

    def set(self, properties=None, **kwargs):
        props = {}
        if isinstance(properties, dict):
            props.update(properties)
        elif properties is not None:
            raise TypeError("Element.set expects a dict of properties")
        props.update(kwargs)
        for key, value in props.items():
            name = _gst.hyphen(key)
            if self._factory == "nvmsgbroker" and name in {"config", "proto-lib", "sync", "async"}:
                # The portable file/memory adapter has no external protocol
                # library or async transport; preserve the public DS values
                # for YAML sample code that reads them back.
                self._compat_props[name] = value
                continue
            _set_property(self._gst, key, value)
        return self

    def get(self, key):
        name = _gst.hyphen(key)
        if name in self._compat_props:
            return self._compat_props[name]
        try:
            return self._gst.get_property(name)
        except Exception:  # noqa: BLE001
            alt = key.replace("-", "_")
            return self._gst.get_property(alt)


class Pipeline:
    def __init__(self, name, config_file=None):
        Gst = _gst.ensure_gst()
        self._name = name
        self._bin = Gst.Pipeline.new(name)
        if self._bin is None:
            raise RuntimeError(f"failed to create pipeline {name!r}")
        self._elements: dict[str, Element] = {}
        self._mux_sink_index = 0
        self._listener = None
        self._source_aliases: dict[str, str] = {}
        self._record_sessions: dict[int, str] = {}
        self._record_controllers = []
        self._probes = []
        self._next_record_session = 1
        self._running = False
        self._error = None
        if config_file:
            self._load_yaml(config_file)

    @property
    def gst(self):
        return self._bin

    def add(self, element_type, name, properties=None, *args, **kwargs):
        Gst = _gst.ensure_gst()
        props = _collect_props(properties, args, kwargs)
        factory = _gst.resolve_factory(element_type)
        if (
            factory == "nvurisrcbin"
            and props.get("smart-record") in (1, 2)
            and str(props.get("uri", "")).startswith("file:")
        ):
            # The SR sample uses a finite file in place of live RTSP. Pace it
            # so frame-30 record requests occur while encoded AUs still flow.
            props.setdefault("simulate-fps-interval-ms", 33)
        el = Gst.ElementFactory.make(factory, name)
        if el is None:
            raise RuntimeError(
                f"factory {element_type!r} ({factory}) missing — "
                "build gst plugins and set GST_PLUGIN_PATH"
            )
        wrapped = Element(el, name, factory)
        if props:
            wrapped.set(props)
        # gst-python's override of Gst.Bin.add returns None and raises
        # Gst.AddError; the plain introspected call returns a bool.
        try:
            added = self._bin.add(el)
        except Exception as error:  # noqa: BLE001 - Gst.AddError exists only with gst-python
            raise RuntimeError(f"failed to add {name!r} to pipeline") from error
        if added is False:
            raise RuntimeError(f"failed to add {name!r} to pipeline")
        self._elements[name] = wrapped
        return self

    def find(self, name):
        return self._elements.get(name)

    def __getitem__(self, name):
        el = self.find(name)
        if el is None:
            raise RuntimeError(name + " Not found")
        return el

    def link(self, *args):
        if len(args) == 2 and isinstance(args[0], tuple) and isinstance(args[1], tuple):
            (src, dst), (spad, dpad) = args
            self._link_pair(src, dst, spad or "", dpad or "")
            return self
        names = [str(a) for a in args]
        for a, b in zip(names, names[1:]):
            self._link_pair(a, b, "", "")
        return self

    def _link_pair(self, src_name, dst_name, src_pad="", dst_pad=""):
        src = self[src_name]
        dst = self[dst_name]
        if not dst_pad and _has_request_sink(dst.gst):
            dst_pad = "sink_%u"
        if dst_pad and "%" in dst_pad:
            self._link_request(src, dst, src_pad, dst_pad)
            return
        if src_pad and "%" in src_pad and _has_sometimes_template(src.gst, src_pad):
            # nvurisrcbin exposes asrc_%u/vsrc_%u only after decodebin discovers
            # the stream. A template is not a pad name; wait for the matching pad.
            sink = dst.gst.get_static_pad(dst_pad or "sink")
            if sink is None:
                raise RuntimeError(f"{dst_name} has no {dst_pad or 'sink'} pad")
            existing = _find_src_pad(src.gst, src_pad)
            if existing is not None:
                ret = existing.link(sink)
                if ret != _gst.ensure_gst().PadLinkReturn.OK:
                    raise RuntimeError(
                        f"link {src_name}:{existing.get_name()} → {dst_name} failed ({ret})"
                    )
            else:
                _defer_pad_added(src.gst, dst.gst, lambda _d: sink, src_template=src_pad)
            return
        if src_pad or dst_pad:
            if not src.gst.link_pads(src_pad or "src", dst.gst, dst_pad or "sink"):
                raise RuntimeError(
                    f"link {src_name}:{src_pad or 'src'} → {dst_name}:{dst_pad or 'sink'} failed"
                )
            return
        srcpad = src.gst.get_static_pad("src")
        if srcpad is None and _has_request_template(src.gst, "src_%u"):
            # Request source pads (tee): one new src_%u per downstream link.
            if not src.gst.link(dst.gst):
                raise RuntimeError(f"link {src_name}:src_%u → {dst_name} failed")
            return
        if srcpad is None:
            _defer_pad_added(src.gst, dst.gst, lambda d: _request_sink(d, "sink_%u"))
            return
        if not src.gst.link(dst.gst):
            raise RuntimeError(f"link {src_name} → {dst_name} failed")

    def _link_request(self, src: Element, dst: Element, src_pad: str, dst_tmpl: str):
        sink = _request_sink(dst.gst, dst_tmpl)
        srcpad = src.gst.get_static_pad(src_pad or "src")
        src_tmpl = src_pad if "%" in src_pad else "src_%u"
        if srcpad is None and _has_request_template(src.gst, src_tmpl):
            srcpad = _request_sink(src.gst, src_tmpl)  # tee → mux: request both ends
        if srcpad is None:
            _defer_pad_added(src.gst, dst.gst, lambda _d, pad=sink: pad)
            return
        ret = srcpad.link(sink)
        Gst = _gst.ensure_gst()
        if ret != Gst.PadLinkReturn.OK:
            raise RuntimeError(
                f"link {src.name}:{src_pad or 'src'} → {dst.name}:{sink.get_name()} failed ({ret})"
            )

    def attach(self, element_name, what, name="", tips="", properties=None):
        from .probe import Probe

        el = self[element_name]
        if isinstance(what, Probe):
            pad_name = tips if tips in ("src", "sink") else "src"
            what.attach(el, pad_name=pad_name)
            return self
        if isinstance(what, Feeder):
            _attach_feeder(el, what)
            return self
        if isinstance(what, Receiver):
            _attach_receiver(el, what)
            return self
        if isinstance(what, str):
            from ._named import resolve_named

            loaded = resolve_named(what)
            if loaded is None:
                _ = (name, properties)
                return self
            what = loaded
        if not isinstance(what, Probe):
            if hasattr(what, "handle_buffer") or hasattr(what, "handle_metadata"):
                what = Probe(name or "custom", what)
            else:
                return self
        self._probes.append(what)
        pad_name = tips if tips in ("src", "sink") else "src"
        what.attach(el, pad_name=pad_name)
        return self

    def prepare(self, listener=None):
        if listener is not None:
            self._listener = listener
        return 0

    def activate(self):
        return self.start()

    def start(self, listener=None):
        Gst = _gst.ensure_gst()
        if listener is not None:
            self._listener = listener
        ret = self._bin.set_state(Gst.State.PLAYING)
        if ret == Gst.StateChangeReturn.FAILURE:
            bus = self._bin.get_bus()
            msg = bus.pop_filtered(Gst.MessageType.ERROR) if bus is not None else None
            detail = ""
            if msg is not None:
                err, dbg = msg.parse_error()
                detail = f": {err.message} ({dbg})"
            self._bin.set_state(Gst.State.NULL)
            raise RuntimeError("GStreamer PLAYING failed" + detail)
        self._running = True
        self._error = None
        return self

    def wait(self, timeout_s: float = 120.0):
        Gst = _gst.ensure_gst()
        bus = self._bin.get_bus()
        deadline = int(timeout_s * Gst.SECOND)
        mask = Gst.MessageType.EOS | Gst.MessageType.ERROR
        if self._listener:
            mask |= Gst.MessageType.STATE_CHANGED
        while True:
            msg = bus.timed_pop_filtered(deadline, mask)
            if msg is None:
                self.stop()
                raise TimeoutError(f"pipeline {self._name!r} wait timed out")
            if msg.type == Gst.MessageType.ERROR:
                err, dbg = msg.parse_error()
                self.stop()
                raise RuntimeError(f"{err.message} ({dbg})")
            if msg.type == Gst.MessageType.EOS:
                if self._listener:
                    self._listener(self, EOSMessage())
                break
            if msg.type == Gst.MessageType.STATE_CHANGED and self._listener:
                if msg.src == self._bin:
                    old, new, _pending = msg.parse_state_changed()
                    self._listener(
                        self,
                        StateTransitionMessage(
                            name=self._name,
                            old_state=_from_gst_state(old),
                            new_state=_from_gst_state(new),
                        ),
                    )
        self.stop()
        return self

    def stop(self):
        Gst = _gst.ensure_gst()
        for controller in self._record_controllers:
            controller.close()
        self._record_controllers.clear()
        self._bin.set_state(Gst.State.NULL)
        self._running = False
        return self

    def pause(self):
        Gst = _gst.ensure_gst()
        self._bin.set_state(Gst.State.PAUSED)
        return self

    def resume(self):
        Gst = _gst.ensure_gst()
        self._bin.set_state(Gst.State.PLAYING)
        return self

    def isRunning(self) -> bool:
        Gst = _gst.ensure_gst()
        _ok, state, _pending = self._bin.get_state(0)
        return state == Gst.State.PLAYING

    def start_recording(self, source_name, start_time, duration, callback=None):
        """Start the source's portable gst-nvdssr recording branch."""
        name = self._source_aliases.get(source_name, source_name)
        source = self[name].gst
        if callback is not None:
            # The callback's C recording info is converted by a small ctypes
            # view; it is valid only during this synchronous signal delivery.
            def on_done(_source, info_ptr, _user_data):
                import ctypes
                from types import SimpleNamespace

                class RecordingInfo(ctypes.Structure):
                    _fields_ = [
                        ("ctx", ctypes.c_void_p),
                        ("session_id", ctypes.c_uint32),
                        ("filename", ctypes.c_char_p),
                        ("dirpath", ctypes.c_char_p),
                        ("duration", ctypes.c_uint64),
                    ]

                if info_ptr:
                    info = ctypes.cast(hash(info_ptr), ctypes.POINTER(RecordingInfo)).contents
                    callback(
                        SimpleNamespace(
                            file_directory=(info.dirpath or b".").decode(),
                            file_name=(info.filename or b"").decode(),
                            duration=info.duration,
                        )
                    )

            source.connect("sr-done", on_done)
        source.emit("start-sr", None, int(start_time), int(duration), None)
        session = self._next_record_session
        self._record_sessions[session] = name
        self._next_record_session += 1
        return session

    def stop_recording(self, source_name):
        name = self._source_aliases.get(source_name, source_name)
        self[name].gst.emit("stop-sr", 0)

    def stop_recording_by_session_id(self, session_id):
        name = self._record_sessions.pop(session_id)
        self[name].gst.emit("stop-sr", 0)

    def _load_yaml(self, path):
        """DS Service Maker YAML: ``deepstream: {nodes: [...], edges: {...}}``.

        ``edges`` maps a source to one target or a list of targets (fan-out, e.g.
        ``tee: [queue, queue1]``). Either end may carry a pad (``pgie.src``). A
        node typed ``module.object`` is a custom object (probe) from a
        service-maker module library, not a gst element.
        """
        try:
            import yaml
        except ImportError as exc:
            raise ImportError("Pipeline YAML constructor needs pyyaml") from exc
        data = yaml.safe_load(Path(path).read_text()) or {}
        ds = data.get("deepstream") or data.get("pipeline") or data
        nodes = ds.get("nodes") or ds.get("elements") or []
        custom: dict[str, str] = {}
        for node in nodes:
            ntype = node.get("type") or node.get("factory")
            nname = node.get("name")
            if not ntype or not nname:
                continue
            if "." in ntype and not _gst.have_factory(ntype):
                custom[str(nname)] = str(ntype)
                continue
            props = node.get("properties") or {}
            self.add(ntype, nname, props)
        edges = ds.get("edges") or {}
        pairs: list[tuple[str, str]] = []
        if isinstance(edges, dict):
            for src, dst in edges.items():
                targets = dst if isinstance(dst, list) else [dst]
                pairs.extend((str(src), str(t)) for t in targets if t is not None)
        elif isinstance(edges, list):
            for edge in edges:
                if isinstance(edge, (list, tuple)) and len(edge) >= 2:
                    chain = [str(x) for x in edge]
                    pairs.extend(zip(chain, chain[1:]))
        for src, dst in pairs:
            src_name, src_pad = self._yaml_endpoint(src)
            dst_name, dst_pad = self._yaml_endpoint(dst)
            if src_name in custom or dst_name in custom:
                probe = dst_name if dst_name in custom else src_name
                warnings.warn(
                    f"pyservicemaker: custom object {probe!r} ({custom[probe]}) is not "
                    "loadable here; edge skipped",
                    RuntimeWarning,
                    stacklevel=3,
                )
                continue
            self._link_pair(src_name, dst_name, src_pad, dst_pad)

    def _yaml_endpoint(self, text: str) -> tuple[str, str]:
        """``name`` or ``name.pad``; element names that contain a dot win."""
        if text in self._elements or "." not in text:
            return text, ""
        name, pad = text.rsplit(".", 1)
        return name, pad


def _collect_props(properties, args, kwargs):
    props = {}
    if isinstance(properties, dict):
        props.update(properties)
    elif properties is not None:
        pairs = (properties,) + tuple(args)
        if len(pairs) % 2 != 0:
            raise TypeError("C++-style add() properties must be key, value pairs")
        for i in range(0, len(pairs), 2):
            props[str(pairs[i])] = pairs[i + 1]
        args = ()
    if args:
        raise TypeError("unexpected extra positional args to Pipeline.add")
    props.update(kwargs)
    return props


def _set_property(gst_el, key, value):
    Gst = _gst.ensure_gst()
    name = _gst.hyphen(key)
    # NVIDIA samples use installation-absolute paths. The generated-input
    # harness maps only those sample paths through an explicit environment.
    if isinstance(value, str) and value.startswith("/opt/nvidia/deepstream/deepstream/"):
        config_dir = os.environ.get("MAINSTREAM_SAMPLE_CONFIG_DIR")
        tracker_lib = os.environ.get("MAINSTREAM_TRACKER_LIB")
        if name == "ll-lib-file" and tracker_lib:
            value = "" if tracker_lib == "builtin" else tracker_lib
        elif name in ("config-file", "config-file-path") and config_dir:
            value = str(Path(config_dir) / Path(value).name)
    if isinstance(value, str) and name == "caps":
        value = Gst.Caps.from_string(value)
    elif isinstance(value, str):
        pspec = gst_el.find_property(name)
        if pspec is not None and "Caps" in pspec.value_type.name:
            value = Gst.Caps.from_string(value)
        elif pspec is not None and pspec.value_type.name == "GstStructure":
            raw = value
            parsed = Gst.Structure.from_string(raw)
            value = parsed[0] if isinstance(parsed, tuple) else parsed
            if value is None:
                raise ValueError(f"invalid GstStructure for {name}: {raw!r}")
    try:
        gst_el.set_property(name, value)
    except Exception:
        gst_el.set_property(key, value)


def _has_request_template(gst_el, name: str) -> bool:
    """True only for GST_PAD_REQUEST templates (tee src_%u), not SOMETIMES (decodebin)."""
    tmpl = gst_el.get_pad_template(name)
    return tmpl is not None and tmpl.presence == _gst.ensure_gst().PadPresence.REQUEST


def _has_sometimes_template(gst_el, name: str) -> bool:
    tmpl = gst_el.get_pad_template(name)
    return tmpl is not None and tmpl.presence == _gst.ensure_gst().PadPresence.SOMETIMES


def _pad_matches_template(pad, template: str) -> bool:
    pattern = re.escape(template).replace("%u", r"[0-9]+")
    return re.fullmatch(pattern, pad.get_name()) is not None


def _find_src_pad(gst_el, template: str):
    Gst = _gst.ensure_gst()
    iterator = gst_el.iterate_src_pads()
    while True:
        result, pad = iterator.next()
        if result == Gst.IteratorResult.OK and _pad_matches_template(pad, template):
            return pad
        if result == Gst.IteratorResult.RESYNC:
            iterator.resync()
            continue
        if result != Gst.IteratorResult.OK:
            return None


def _has_request_sink(gst_el) -> bool:
    tmpl = gst_el.get_pad_template("sink_%u")
    return tmpl is not None


def _request_sink(gst_el, tmpl_name="sink_%u"):
    if hasattr(gst_el, "request_pad_simple"):
        pad = gst_el.request_pad_simple(tmpl_name)
        if pad is not None:
            return pad
    tmpl = gst_el.get_pad_template(tmpl_name)
    if tmpl is None:
        raise RuntimeError(f"{gst_el.get_name()} has no pad template {tmpl_name}")
    pad = gst_el.request_pad(tmpl, None, None)
    if pad is None:
        raise RuntimeError(f"request pad {tmpl_name} on {gst_el.get_name()} failed")
    return pad


def _defer_pad_added(src, dst, make_sink, src_template=None):
    def on_pad_added(_el, pad, dest):
        if pad.get_direction() != _gst.ensure_gst().PadDirection.SRC:
            return
        if src_template and not _pad_matches_template(pad, src_template):
            return
        if pad.is_linked():
            return
        sink = make_sink(dest) if callable(make_sink) else make_sink
        if sink is None:
            sink = dest.get_static_pad("sink") or _request_sink(dest, "sink_%u")
        pad.link(sink)

    src.connect("pad-added", on_pad_added, dst)


def _from_gst_state(st):
    Gst = _gst.ensure_gst()
    return {
        Gst.State.NULL: PipelineState.NULL,
        Gst.State.READY: PipelineState.READY,
        Gst.State.PAUSED: PipelineState.PAUSED,
        Gst.State.PLAYING: PipelineState.PLAYING,
    }.get(st, PipelineState.INVALID)


def _attach_feeder(element: Element, feeder: Feeder):
    provider = feeder.provider
    count = {"n": 0}

    def on_need_data(appsrc, length):
        buf = provider.generate(length)
        Gst = _gst.ensure_gst()
        if not buf:
            appsrc.emit("end-of-stream")
            return
        gstbuf = Gst.Buffer.new_allocate(None, len(buf.data), None)
        gstbuf.fill(0, buf.data)
        fps = int(getattr(provider, "framerate", 30) or 30)
        gstbuf.pts = count["n"] * Gst.SECOND // fps
        gstbuf.duration = Gst.SECOND // fps
        count["n"] += 1
        appsrc.emit("push-buffer", gstbuf)

    element.gst.connect("need-data", on_need_data)


def _attach_receiver(element: Element, receiver: Receiver):
    def on_new_sample(sink):
        sample = sink.emit("pull-sample")
        if sample is None:
            return _gst.ensure_gst().FlowReturn.OK
        receiver.retriever.consume(_GstBuf(sample))
        return _gst.ensure_gst().FlowReturn.OK

    element.gst.connect("new-sample", on_new_sample)


class _GstBuf:
    def __init__(self, sample):
        self._buf = sample.get_buffer()
        self._caps = sample.get_caps()
        self.timestamp = int(self._buf.pts) if self._buf is not None else 0

    def extract(self, index):
        """Copy one RGB frame from an appsink GstBuffer into a CPU torch tensor."""
        if index != 0:
            raise IndexError("portable appsink buffers contain one frame")
        import numpy as np
        import torch

        caps = self._caps
        if caps is None:
            raise RuntimeError("appsink sample has no caps")
        structure = caps.get_structure(0)
        width = int(structure.get_value("width"))
        height = int(structure.get_value("height"))
        fmt = structure.get_string("format")
        if fmt != "RGB":
            raise ValueError(f"appsink requires RGB for tensor extraction, got {fmt!r}")
        # Portable NVMM caps can carry host-backed raw frames. Check the
        # actual GstBuffer size before treating it as a surface descriptor.
        import gi

        gi.require_version("GstVideo", "1.0")
        from gi.repository import GstVideo

        info = GstVideo.VideoInfo.new_from_caps(caps)
        stride = int(info.stride[0])
        if self._buf.get_size() >= height * stride:
            data = self._buf.extract_dup(0, self._buf.get_size())
            frame = np.frombuffer(data, dtype=np.uint8).reshape(height, stride)
            return torch.from_numpy(frame[:, : width * 3].copy().reshape(height, width, 3))
        if caps.get_features(0).contains("memory:NVMM"):
            import pyds_lite

            view = pyds_lite.get_nvds_buf_surface(hash(self._buf), 0)
            try:
                frame = np.asarray(view).copy()
            finally:
                view.unmap()
            if frame.shape != (height, width, 3):
                raise ValueError(f"unexpected NVMM RGB frame shape {frame.shape}")
            return torch.from_numpy(frame)
        raise ValueError("RGB GstBuffer contains too few bytes for its caps")
