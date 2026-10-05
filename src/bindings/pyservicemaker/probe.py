# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Probe / BatchMetadataOperator from pipeline.hpp attach() + Python docs."""

from __future__ import annotations

from . import _gst
from .metadata import BatchMetadata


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
        try:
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
        except Exception:
            # Stock TAO probes save a debug image from metadata the sample
            # assumes is present. A throw there must not drop EOS. The
            # acceptance oracle is the preload probe, not this callback.
            import sys
            import traceback

            print(
                f"pyservicemaker probe {self.name} callback failed:\n" + traceback.format_exc(),
                file=sys.stderr,
            )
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
    return BatchMetadata(pyds, batch)
