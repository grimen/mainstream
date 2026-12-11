#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""pyservicemaker remainder contract tests (PARITY §11).

Derived from the GREEN DS 9.1 Service Maker Python samples and their YAML
configs (``src/service-maker/sources/apps/python/**``), the open
``includes/nvdsmeta.h`` layout and the public pyservicemaker API docs. These
tests do not mirror this tree's implementation.

  * Flow.fork(): later ops branch off the fork point in parallel. The test5
    flow calls ``flow = flow.fork(); flow.publish(...); flow.render(...);
    flow()``, and the tao det/seg samples call
    ``flow = flow.fork(); flow = flow.render(...); flow = flow.encode(...)``.
    Every terminal branch receives buffers.
  * Pipeline(name, yaml) ``edges``: a list value fans out
    (``tee: [queue, queue1]``). A ``name.src`` key names the source pad. A node
    whose type is ``module.object`` is a custom probe, not an element.
  * BatchMetadataOperator (deepstream_test1 pipeline_api):
    ``batch_meta.acquire_object_meta()``; set ``class_id`` / ``confidence`` /
    ``rect_params.*`` (``border_color = osd.Color(...)``);
    ``frame_meta.append(object_meta)``. Downstream ``frame_meta.object_items``
    sees the object. ``batch_meta.n_frames`` (audio samples).
  * DisplayMetadata: ``add_text`` keeps font name/size/color and bg color.
    ``add_rect(osd.Rect)`` / ``add_line(osd.Line)`` land in the NvDsDisplayMeta
    slots (checked through the pyds contract, i.e. pyds_lite).

CPU only: videotestsrc / appsrc → nvstreammux → nvdsosd → fakesink/appsink.
Tests SKIP when the gst plugins or the pyds_lite shim are missing.
"""

from __future__ import annotations

import os
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "src" / "bindings"))

fails = 0
W = 160
H = 120


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def skip(msg):
    print(f"SKIP {msg}")
    sys.exit(0)


def _gst():
    try:
        import gi

        gi.require_version("Gst", "1.0")
        from gi.repository import Gst
    except (ImportError, ValueError, OSError):
        skip("no gi/GStreamer Python bindings")
    plugin = REPO / "build" / "gst-plugins"
    env = [p for p in os.environ.get("GST_PLUGIN_PATH", "").split(os.pathsep) if p]
    if plugin.is_dir() and str(plugin) not in env:
        env.append(str(plugin))
    if env:
        os.environ["GST_PLUGIN_PATH"] = os.pathsep.join(env)
    Gst.init(None)
    return Gst


def _count_sink_buffers(Gst, gst_pipeline):
    """Attach a raw buffer counter to every sink element's sink pad."""
    counts = {}
    it = gst_pipeline.iterate_sinks()
    while True:
        ok, el = it.next()
        if ok != Gst.IteratorResult.OK:
            break
        name = el.get_name()
        counts[name] = 0
        pad = el.get_static_pad("sink")

        def on_buf(_pad, _info, n=name):
            counts[n] += 1
            return Gst.PadProbeReturn.OK

        pad.add_probe(Gst.PadProbeType.BUFFER, on_buf)
    return counts


# --------------------------------------------------------------------- F1 fork
def test_flow_fork(Gst, psm):
    class Frames(psm.BufferProvider):
        def __init__(self):
            super().__init__()
            self.width = W
            self.height = H
            self.format = "NV12"
            self.framerate = 30
            self.n = 0

        def generate(self, size):
            _ = size
            if self.n >= 4:
                return psm.Buffer()
            self.n += 1
            return psm.Buffer(bytes([0x10] * (W * H) + [0x80] * (W * H // 2)))

    class Rx(psm.BufferRetriever):
        def __init__(self):
            super().__init__()
            self.n = 0

        def consume(self, buffer):
            _ = buffer
            self.n += 1
            return 1

    # test5 shape: fork, then two terminal ops on the SAME forked flow.
    pipeline = psm.Pipeline("fork-two-retrievers")
    rx0, rx1 = Rx(), Rx()
    flow = psm.Flow(pipeline).inject([Frames()]).batch(width=W, height=H)
    flow = flow.fork()
    flow.retrieve(rx0)
    flow.retrieve(rx1)
    try:
        flow(timeout_s=20)
    except Exception as exc:  # noqa: BLE001
        check(False, f"fork → retrieve ×2 ran: {exc}")
    check(rx0.n >= 1, f"fork branch 0 received buffers (got {rx0.n})")
    check(rx1.n >= 1, f"fork branch 1 received buffers (got {rx1.n})")

    # tao det/seg shape: flow = flow.fork(); flow = flow.render(...); flow = flow.retrieve(...)
    pipeline = psm.Pipeline("fork-render-retrieve")
    rx = Rx()
    flow = psm.Flow(pipeline).inject([Frames()]).batch(width=W, height=H)
    flow = flow.fork()
    flow = flow.render(mode=psm.RenderMode.DISCARD, enable_osd=False, sync=False)
    flow = flow.retrieve(rx)
    counts = _count_sink_buffers(Gst, pipeline.gst)
    check(len(counts) >= 2, f"fork render+retrieve builds ≥2 sinks (got {sorted(counts)})")
    try:
        flow(timeout_s=20)
    except Exception as exc:  # noqa: BLE001
        check(False, f"fork → render + retrieve ran: {exc}")
    check(rx.n >= 1, f"fork retrieve branch received buffers (got {rx.n})")
    for name, n in counts.items():
        check(n >= 1, f"fork sink {name} received buffers (got {n})")
    print(f"flow fork: retrievers={rx0.n},{rx1.n} render+retrieve sinks={counts}")


# ------------------------------------------------------------------ Y1–Y3 YAML
YAML_TEMPLATE = """\
deepstream:
  nodes:
  - type: videotestsrc
    name: src
    properties:
      num-buffers: 4
  - type: capsfilter
    name: cf
    properties:
      caps: video/x-raw,format=NV12,width={w},height={h},framerate=30/1
  - type: nvstreammux
    name: mux
    properties:
      batch-size: 1
      width: {w}
      height: {h}
      batched-push-timeout: 40000
  - type: nvdsosd
    name: osd
  - type: tee
    name: tee
  - type: queue
    name: queue
  - type: queue
    name: queue1
  - type: fakesink
    name: sink0
    properties:
      sync: false
  - type: fakesink
    name: sink1
    properties:
      sync: false
  - type: sample_video_probe.sample_video_probe
    name: samplevideoprobe
    properties:
      font-size: 15
  edges:
    src: cf
    cf: mux
    mux.src: osd
    osd:
    - tee
    - samplevideoprobe
    tee:
    - queue
    - queue1
    queue.src: sink0
    queue1: sink1
"""


def test_yaml_edges(Gst, psm):
    try:
        import yaml  # noqa: F401 — Pipeline(name, yaml) needs pyyaml
    except ImportError:
        print("yaml edges: SKIP (no pyyaml)")
        return
    with tempfile.TemporaryDirectory(prefix="psm-yaml-") as td:
        cfg = Path(td) / "pipeline.yaml"
        cfg.write_text(YAML_TEMPLATE.format(w=W, h=H))
        try:
            pipeline = psm.Pipeline("yaml-edges", str(cfg))
        except Exception as exc:  # noqa: BLE001
            check(False, f"Pipeline(name, yaml) with list/pad-qualified/probe edges: {exc}")
            return
    for name in ("queue", "queue1"):
        el = pipeline.find(name)
        check(el is not None, f"yaml node {name} exists")
        if el is None:
            continue
        peer = el.gst.get_static_pad("sink").get_peer()
        parent = peer.get_parent_element() if peer is not None else None
        check(
            parent is not None and parent.get_name() == "tee",
            f"yaml list edge fans out: {name} is fed by tee "
            f"(got {parent.get_name() if parent else None})",
        )
    osd = pipeline.find("osd")
    if osd is not None:
        peer = osd.gst.get_static_pad("sink").get_peer()
        parent = peer.get_parent_element() if peer is not None else None
        check(
            parent is not None and parent.get_name() == "mux",
            "yaml 'mux.src: osd' links mux src → osd",
        )
    check(pipeline.find("samplevideoprobe") is None, "module.object node is not a gst element")
    counts = _count_sink_buffers(Gst, pipeline.gst)
    try:
        pipeline.start().wait(timeout_s=20)
    except Exception as exc:  # noqa: BLE001
        check(False, f"yaml pipeline PLAYING→EOS: {exc}")
        return
    for name in ("sink0", "sink1"):
        check(counts.get(name, 0) >= 1, f"yaml fan-out {name} received buffers ({counts})")
    print(f"yaml edges: sinks={counts}")


NVDSLOGGER_YAML = """deepstream:
  nodes:
  - type: videotestsrc
    name: src
    properties:
      num-buffers: 3
  - type: nvdslogger
    name: logger
    properties:
      show-fps: true
      fps-measurement-interval-sec: 2
      silent: true
      show-latency: false
      latency: 0
  - type: fakesink
    name: sink
  edges:
    src: logger
    logger: sink
"""


def test_yaml_nvdslogger(Gst, psm):
    """A YAML nvdslogger node is the nvdslogger element (Gst-nvdslogger guide)
    with its documented properties, never an identity stand-in."""
    from pyservicemaker import _gst

    check("nvdslogger" not in _gst.FACTORY_ALIASES, "no factory alias for nvdslogger")
    check("gstnvdslogger.so" in _gst.PLUGIN_SO, "pyservicemaker loads the nvdslogger plugin module")
    try:
        import yaml  # noqa: F401 — Pipeline(name, yaml) needs pyyaml
    except ImportError:
        print("yaml nvdslogger: SKIP (no pyyaml)")
        return
    with tempfile.TemporaryDirectory(prefix="psm-logger-") as td:
        cfg = Path(td) / "pipeline.yaml"
        cfg.write_text(NVDSLOGGER_YAML)
        try:
            pipeline = psm.Pipeline("yaml-logger", str(cfg))
        except Exception as exc:  # noqa: BLE001
            check(False, f"Pipeline with an nvdslogger node and its properties: {exc}")
            return
    el = pipeline.find("logger")
    check(el is not None, "nvdslogger node exists")
    if el is not None:
        name = el.gst.get_factory().get_name()
        check(name == "nvdslogger", f"nvdslogger node factory is {name}")
    pipeline.start().wait(timeout_s=20)


# -------------------------------------------------------------- M1–M4 metadata
def test_metadata(Gst, psm):
    try:
        import pyds_lite as pyds

        pyds._load()
    except ImportError as exc:
        print(f"metadata: SKIP ({exc})")
        return
    osd = psm.osd

    class Writer(psm.BatchMetadataOperator):
        """deepstream_test1 pipeline_api ObjectCounterMarker, tensor branch."""

        def __init__(self):
            super().__init__()
            self.errors = []
            self.n_frames = []

        def handle_metadata(self, batch_meta):
            try:
                self.n_frames.append(batch_meta.n_frames)
            except Exception as exc:  # noqa: BLE001
                self.errors.append(f"n_frames: {exc!r}")
            for frame_meta in batch_meta.frame_items:
                try:
                    object_meta = batch_meta.acquire_object_meta()
                    object_meta.class_id = 2
                    object_meta.confidence = 0.75
                    object_meta.label = "person"
                    object_meta.rect_params.left = 10
                    object_meta.rect_params.top = 20
                    object_meta.rect_params.width = 30
                    object_meta.rect_params.height = 40
                    object_meta.rect_params.border_width = 1
                    object_meta.rect_params.border_color = osd.Color(1.0, 0, 0, 1.0)
                    frame_meta.append(object_meta)
                except Exception as exc:  # noqa: BLE001
                    self.errors.append(f"object: {exc!r}")
                try:
                    display_meta = batch_meta.acquire_display_meta()
                    text = osd.Text()
                    text.display_text = "Person=1".encode("ascii")
                    text.x_offset = 10
                    text.y_offset = 12
                    text.font.name = osd.FontFamily.Serif
                    text.font.size = 12
                    text.font.color = osd.Color(1.0, 1.0, 1.0, 1.0)
                    text.set_bg_color = True
                    text.bg_color = osd.Color(0.0, 0.0, 0.0, 1.0)
                    display_meta.add_text(text)
                    rect = osd.Rect()
                    rect.left = 5
                    rect.top = 6
                    rect.width = 50
                    rect.height = 40
                    rect.border_width = 2
                    rect.border_color = osd.Color(0.0, 1.0, 0.0, 1.0)
                    display_meta.add_rect(rect)
                    line = osd.Line()
                    line.x1 = 1
                    line.y1 = 2
                    line.x2 = 100
                    line.y2 = 80
                    line.width = 3
                    line.color = osd.Color(0.0, 0.0, 1.0, 1.0)
                    display_meta.add_line(line)
                    frame_meta.append(display_meta)
                except Exception as exc:  # noqa: BLE001
                    self.errors.append(f"display: {exc!r}")

    class Reader(psm.BatchMetadataOperator):
        def __init__(self):
            super().__init__()
            self.frames = []
            self.objects = []
            self.errors = []

        def handle_metadata(self, batch_meta):
            for frame_meta in batch_meta.frame_items:
                self.frames.append((frame_meta.frame_number, frame_meta.pad_index))
                for object_meta in frame_meta.object_items:
                    try:
                        rp = object_meta.rect_params
                        self.objects.append(
                            {
                                "class_id": object_meta.class_id,
                                "confidence": object_meta.confidence,
                                "label": object_meta.label,
                                "rect": (rp.left, rp.top, rp.width, rp.height),
                                "border_width": rp.border_width,
                                "border_red": rp.border_color.red,
                            }
                        )
                    except Exception as exc:  # noqa: BLE001
                        self.errors.append(repr(exc))

    display = []

    def raw_display_probe(_pad, info):
        """pyds contract oracle: NvDsDisplayMeta slots on the frame."""
        buf = info.get_buffer()
        batch = pyds.gst_buffer_get_nvds_batch_meta(hash(buf))
        node = batch.frame_meta_list if batch is not None else None
        while node:
            frame = pyds.NvDsFrameMeta.cast(node.data)
            dnode = frame.display_meta_list
            while dnode:
                d = pyds.NvDsDisplayMeta.cast(dnode.data)
                entry = {"labels": d.num_labels, "rects": d.num_rects, "lines": d.num_lines}
                if d.num_labels:
                    tp = d.text_params[0]
                    fp = tp.font_params
                    entry["text"] = tp.display_text
                    entry["font_size"] = fp.font_size
                    entry["font_name"] = fp.font_name
                    entry["font_white"] = fp.font_color.red
                    # pyds exposes set_bg_clr/text_bg_clr on text_params; pyds_lite
                    # keeps the raw NvOSD_TextParams behind its view.
                    raw = getattr(tp, "_raw", tp)
                    entry["bg"] = raw.set_bg_clr
                    entry["bg_alpha"] = raw.text_bg_clr.alpha
                if d.num_rects:
                    r = d.rect_params[0]
                    entry["rect"] = (r.left, r.top, r.width, r.height, r.border_width)
                    entry["rect_green"] = r.border_color.green
                if d.num_lines:
                    ln = d.line_params[0]
                    entry["line"] = (ln.x1, ln.y1, ln.x2, ln.y2, ln.line_width)
                    entry["line_blue"] = ln.line_color.blue
                display.append(entry)
                dnode = dnode.next
            node = node.next
        return Gst.PadProbeReturn.OK

    writer, reader = Writer(), Reader()
    pipeline = psm.Pipeline("metadata")
    pipeline.add("videotestsrc", "src", {"num-buffers": 4, "is-live": False})
    pipeline.add(
        "capsfilter", "cf", {"caps": f"video/x-raw,format=NV12,width={W},height={H},framerate=30/1"}
    )
    pipeline.add(
        "nvstreammux",
        "mux",
        {"batch-size": 1, "width": W, "height": H, "batched-push-timeout": 40000},
    )
    pipeline.add("nvdsosd", "osd", {"process-mode": 0})
    pipeline.add("fakesink", "sink", {"sync": False})
    pipeline.link("src", "cf")
    pipeline.link(("cf", "mux"), ("", "sink_%u"))
    pipeline.link("mux", "osd", "sink")
    pipeline.attach("mux", psm.Probe("writer", writer))
    pipeline.attach("sink", psm.Probe("reader", reader), tips="sink")
    pipeline["sink"].gst.get_static_pad("sink").add_probe(
        Gst.PadProbeType.BUFFER, raw_display_probe
    )
    try:
        pipeline.start().wait(timeout_s=20)
    except Exception as exc:  # noqa: BLE001
        check(False, f"metadata pipeline PLAYING→EOS: {exc}")
        return

    check(not writer.errors, f"documented writer API raised: {writer.errors[:3]}")
    check(writer.n_frames and all(n == 1 for n in writer.n_frames), f"n_frames {writer.n_frames}")
    check(len(reader.frames) >= 1, "reader saw frames")
    check(not reader.errors, f"object_items read raised: {reader.errors[:3]}")
    check(
        len(reader.objects) == len(reader.frames) and reader.objects,
        f"one appended object per frame downstream "
        f"(frames={len(reader.frames)} objects={len(reader.objects)})",
    )
    if reader.objects:
        o = reader.objects[0]
        check(o["class_id"] == 2, f"object class_id round-trip ({o['class_id']})")
        check(abs(o["confidence"] - 0.75) < 1e-6, f"object confidence ({o['confidence']})")
        check(o["label"] == "person", f"object label ({o['label']!r})")
        check(o["rect"] == (10, 20, 30, 40), f"object rect_params ({o['rect']})")
        check(o["border_width"] == 1, f"object border_width ({o['border_width']})")
        check(abs(o["border_red"] - 1.0) < 1e-6, f"object border_color.red ({o['border_red']})")

    check(len(display) >= 1, "display meta attached downstream")
    if display:
        d = display[0]
        check(d["labels"] == 1 and d.get("text") == "Person=1", f"add_text label ({d})")
        check(d.get("font_size") == 12, f"add_text font.size ({d.get('font_size')})")
        check(d.get("font_name") in (b"Serif", "Serif"), f"font.name ({d.get('font_name')!r})")
        check(abs((d.get("font_white") or 0) - 1.0) < 1e-6, "add_text font.color")
        check(d.get("bg") == 1, f"add_text set_bg_color ({d.get('bg')})")
        check(abs((d.get("bg_alpha") or 0) - 1.0) < 1e-6, "add_text bg_color")
        check(d["rects"] == 1 and d.get("rect") == (5, 6, 50, 40, 2), f"add_rect ({d})")
        check(abs((d.get("rect_green") or 0) - 1.0) < 1e-6, "add_rect border_color")
        check(d["lines"] == 1 and d.get("line") == (1, 2, 100, 80, 3), f"add_line ({d})")
        check(abs((d.get("line_blue") or 0) - 1.0) < 1e-6, "add_line color")
    print(
        f"metadata: frames={len(reader.frames)} objects={len(reader.objects)} display={display[:1]}"
    )


def main():
    Gst = _gst()
    import pyservicemaker as psm

    for name in ("Rect", "Line"):
        check(hasattr(psm.osd, name), f"pyservicemaker.osd.{name}")
    missing = [
        n for n in ("nvstreammux", "nvdsosd", "nvvideoconvert") if not Gst.ElementFactory.find(n)
    ]
    if missing:
        skip("gst plugins missing on GST_PLUGIN_PATH: " + ", ".join(missing))

    test_flow_fork(Gst, psm)
    test_yaml_edges(Gst, psm)
    test_yaml_nvdslogger(Gst, psm)
    test_metadata(Gst, psm)

    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print("pyservicemaker remainder API conformance passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
