# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Probe / BatchMetadataOperator from pipeline.hpp attach() + Python docs."""

from __future__ import annotations

from . import _gst


class BatchMetadataOperator:
    def handle_metadata(self, batch_meta):
        _ = batch_meta


class BufferOperator:
    def handle_buffer(self, buffer):
        _ = buffer
        return True


class Probe:
    def __init__(self, name, operator):
        self.name = name
        self.operator = operator
        self._probe_id = None
        self._element = None

    def attach(self, element, pad_name="src"):
        Gst = _gst.ensure_gst()
        gst_el = element.gst if hasattr(element, "gst") else element
        pad = gst_el.get_static_pad(pad_name or "src")
        if pad is None:
            pad = gst_el.get_static_pad("sink")
        if pad is None:
            raise RuntimeError(f"probe {self.name}: no pad {pad_name!r} on {gst_el.get_name()}")
        self._element = gst_el
        self._probe_id = pad.add_probe(Gst.PadProbeType.BUFFER, self._on_buffer)
        return self

    def _on_buffer(self, pad, info):
        Gst = _gst.ensure_gst()
        op = self.operator
        buf = info.get_buffer()
        if buf is None:
            return Gst.PadProbeReturn.OK
        if isinstance(op, BufferOperator):
            keep = op.handle_buffer(_GstBufferView(buf))
            if keep is False:
                return Gst.PadProbeReturn.DROP
            return Gst.PadProbeReturn.OK
        if isinstance(op, BatchMetadataOperator):
            meta = _batch_meta_from_gst(buf)
            if meta is not None:
                op.handle_metadata(meta)
            return Gst.PadProbeReturn.OK
        if hasattr(op, "handle_metadata"):
            meta = _batch_meta_from_gst(buf)
            if meta is not None:
                op.handle_metadata(meta)
        elif hasattr(op, "handle_buffer"):
            op.handle_buffer(_GstBufferView(buf))
        _ = pad
        return Gst.PadProbeReturn.OK


class _GstBufferView:
    def __init__(self, gst_buffer):
        self._buf = gst_buffer
        pts = gst_buffer.pts
        self.timestamp = int(pts) if pts is not None else 0

    def extract(self, batch_id=0):
        _ = batch_id
        return None


def _batch_meta_from_gst(gst_buffer):
    try:
        import pyds_lite as pyds
    except ImportError:
        return None
    try:
        batch = pyds.gst_buffer_get_nvds_batch_meta(hash(gst_buffer))
    except Exception:  # noqa: BLE001
        return None
    if batch is None:
        return None
    return _BatchMetaView(pyds, batch)


class _BatchMetaView:
    def __init__(self, pyds, batch):
        self._pyds = pyds
        self._batch = batch

    @property
    def frame_items(self):
        node = getattr(self._batch, "frame_meta_list", None)
        while node:
            data = getattr(node, "data", None)
            if data:
                frame = self._pyds.NvDsFrameMeta.cast(data)
                yield _FrameMetaView(self._pyds, self._batch, frame)
            node = getattr(node, "next", None)

    def acquire_display_meta(self):
        fn = getattr(self._pyds, "nvds_acquire_display_meta_from_pool", None)
        if fn is None:
            return _DisplayMetaStub()
        return _DisplayMetaView(self._pyds, fn(self._batch))

    def acquire_object_meta(self):
        fn = getattr(self._pyds, "nvds_acquire_obj_meta_from_pool", None)
        if fn is None:
            return None
        return fn(self._batch)


class _FrameMetaView:
    def __init__(self, pyds, batch, frame):
        self._pyds = pyds
        self._batch = batch
        self._frame = frame
        self.pad_index = int(getattr(frame, "pad_index", 0) or 0)
        self.frame_number = int(getattr(frame, "frame_num", 0) or 0)
        self.source_id = int(getattr(frame, "source_id", 0) or 0)
        self.batch_id = int(getattr(frame, "batch_id", 0) or 0)
        self.buffer_pts = int(getattr(frame, "buf_pts", 0) or 0)
        self.ntp_timestamp = int(getattr(frame, "ntp_timestamp", 0) or 0)

    @property
    def object_items(self):
        node = getattr(self._frame, "obj_meta_list", None)
        while node:
            data = getattr(node, "data", None)
            if data:
                obj = self._pyds.NvDsObjectMeta.cast(data)
                yield obj
            node = getattr(node, "next", None)

    @property
    def tensor_items(self):
        return iter(())

    def append(self, meta):
        if isinstance(meta, _DisplayMetaView):
            add = getattr(self._pyds, "nvds_add_display_meta_to_frame", None)
            if add:
                add(self._frame, meta._meta)
            return
        add = getattr(self._pyds, "nvds_add_obj_meta_to_frame", None)
        if add and meta is not None:
            add(self._frame, meta, None)


class _DisplayMetaView:
    def __init__(self, pyds, meta):
        self._pyds = pyds
        self._meta = meta

    def add_text(self, text):
        if self._meta is None:
            return
        raw = text.display_text
        if isinstance(raw, bytes):
            raw = raw.decode("ascii", "replace")
        n = int(getattr(self._meta, "num_labels", 0) or 0)
        params = self._meta.text_params
        params[n].display_text = raw
        params[n].x_offset = int(text.x_offset)
        params[n].y_offset = int(text.y_offset)
        self._meta.num_labels = n + 1


class _DisplayMetaStub:
    def add_text(self, text):
        _ = text

    def add_rect(self, rect):
        _ = rect
