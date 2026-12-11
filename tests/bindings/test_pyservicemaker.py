#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""pyservicemaker contract tests (PARITY §11).

Derived from the GREEN Service Maker surface — `src/service-maker/includes/pipeline.hpp`
and public DS 9.1 Pipeline/Flow docs — not from this tree's implementation:

  * ``import pyservicemaker`` exposes Pipeline / Flow (and Probe / BufferProvider).
  * Pipeline.add / link / start / wait build a gst graph from OUR factories:
    nvstreammux, nvvideoconvert, nvdsosd (nvinfer / nvv4l2decoder when present).
  * Request-pad form ``link((src, mux), ("", "sink_%u"))`` from the C++/Python docs.
  * PLAYING → EOS and ≥1 buffer on a generated clip (videotestsrc) or appsrc.
  * SKIP without those gst plugins on GST_PLUGIN_PATH. No NGC container.

v1 does not require CUDA lidar modules or compiling NVIDIA service-maker apps.
"""

from __future__ import annotations

import os
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "src" / "bindings"))

fails = 0
FRAME_W = 160
FRAME_H = 120
NUM_BUFFERS = 8


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def skip(msg):
    print(f"SKIP {msg}")
    sys.exit(0)


def _import_gi():
    try:
        import gi

        gi.require_version("Gst", "1.0")
        from gi.repository import Gst
    except (ImportError, ValueError, OSError):
        skip("no gi/GStreamer Python bindings")
    return Gst


def _prepend_plugin_path():
    plugin = REPO / "build" / "gst-plugins"
    extra = []
    env = os.environ.get("GST_PLUGIN_PATH", "")
    extra.extend(p for p in env.split(os.pathsep) if p)
    if plugin.is_dir():
        extra.append(str(plugin))
    merged = []
    seen = set()
    for p in extra:
        if p not in seen:
            seen.add(p)
            merged.append(p)
    if merged:
        os.environ["GST_PLUGIN_PATH"] = os.pathsep.join(merged)


def main():
    Gst = _import_gi()
    _prepend_plugin_path()
    # Without an AMD render device, nvvideoconvert's device output needs the
    # opt-in host-backed NVMM alias that every CPU-CI sample run sets. With a
    # device the alias is unused: device allocation stays the first choice.
    if not Path("/dev/dri/renderD128").exists():
        os.environ.setdefault("MAINSTREAM_CPU_NVMM_ALIAS", "1")

    import pyservicemaker as psm

    Gst.init(None)

    for name in (
        "Pipeline",
        "Flow",
        "Probe",
        "BatchMetadataOperator",
        "BufferOperator",
        "BufferProvider",
        "Buffer",
        "RenderMode",
    ):
        check(hasattr(psm, name), f"pyservicemaker.{name}")

    from pyservicemaker import (
        BatchMetadataOperator,
        Buffer,
        BufferOperator,
        BufferProvider,
        Flow,
        Pipeline,
        Probe,
        RenderMode,
    )

    # Public Flow/Pipeline names from DS 9.1 docs (must exist even if unused here).
    flow_methods = ("batch_capture", "capture", "inject", "infer", "render", "attach")
    dummy_flow = Flow(Pipeline("names"))
    for meth in flow_methods:
        check(callable(getattr(dummy_flow, meth, None)), f"Flow.{meth}")
    check(hasattr(RenderMode, "DISCARD"), "RenderMode.DISCARD")
    check(hasattr(RenderMode, "DISPLAY"), "RenderMode.DISPLAY")
    check(callable(Pipeline.add), "Pipeline.add")
    check(callable(Pipeline.link), "Pipeline.link")
    check(callable(Pipeline.start), "Pipeline.start")
    check(callable(Pipeline.wait), "Pipeline.wait")

    required = ("nvstreammux", "nvvideoconvert", "nvdsosd")
    missing = [n for n in required if Gst.ElementFactory.find(n) is None]
    if missing:
        skip("gst plugins missing on GST_PLUGIN_PATH: " + ", ".join(missing))

    for extra in ("nvinfer", "nvv4l2decoder"):
        fac = Gst.ElementFactory.find(extra)
        print(f"factory {extra}: {'yes' if fac is not None else 'no'}")

    test_pipeline_mux_convert_osd(psm, Gst, Pipeline, Probe, BufferOperator)
    test_pipeline_request_pad_and_props(Pipeline)
    test_nvosdbin_alias(Pipeline)
    test_flow_inject_appsrc(
        Flow, Pipeline, Buffer, BufferProvider, Probe, BufferOperator, RenderMode
    )
    if Gst.ElementFactory.find("nvinfer") is not None:
        test_nvinfer_dummy(Pipeline, Probe, BufferOperator)
    test_batch_metadata_operator_shape(BatchMetadataOperator)

    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print("pyservicemaker contract conformance passed")
    return 0


def test_pipeline_mux_convert_osd(psm, Gst, Pipeline, Probe, BufferOperator):
    """videotestsrc → mux sink_%u → convert → osd → fakesink, PLAYING→EOS, ≥1 buf."""
    _ = psm
    _ = Gst

    class Counter(BufferOperator):
        def __init__(self):
            super().__init__()
            self.n = 0

        def handle_buffer(self, buffer):
            self.n += 1
            return True

    counter = Counter()
    caps = f"video/x-raw,format=NV12,width={FRAME_W},height={FRAME_H},framerate=30/1"
    pipeline = Pipeline("pyservicemaker-mux-convert-osd")
    pipeline.add("videotestsrc", "src", {"num-buffers": NUM_BUFFERS, "is-live": False})
    pipeline.add("capsfilter", "cf", {"caps": caps})
    pipeline.add(
        "nvstreammux",
        "mux",
        {
            "batch-size": 1,
            "width": FRAME_W,
            "height": FRAME_H,
            "batched-push-timeout": 40000,
        },
    )
    pipeline.add("nvvideoconvert", "conv")
    pipeline.add("nvdsosd", "osd", {"process-mode": 0})
    pipeline.add("fakesink", "sink", {"sync": False})
    pipeline.link("src", "cf")
    pipeline.link(("cf", "mux"), ("", "sink_%u"))
    pipeline.link("mux", "conv", "osd", "sink")
    pipeline.attach("osd", Probe("counter", counter), tips="src")

    check(pipeline["mux"].get("batch-size") == 1, "mux batch-size property")
    check(int(pipeline["mux"].get("width")) == FRAME_W, "mux width property")
    check(int(pipeline["mux"].get("height")) == FRAME_H, "mux height property")

    try:
        pipeline.start().wait()
    except Exception as exc:  # noqa: BLE001 — contract: wait raises on ERROR
        check(False, f"Pipeline.start/wait mux→convert→osd: {exc}")
        return
    check(counter.n >= 1, f"≥1 buffer through mux→convert→osd (got {counter.n})")
    print(f"pipeline mux→convert→osd: buffers={counter.n}")


def test_pipeline_request_pad_and_props(Pipeline):
    """link((src, mux), ('', 'sink_%u')) is the documented request-pad form."""
    p = Pipeline("pad-form")
    p.add("videotestsrc", "src", {"num-buffers": 1})
    p.add("nvstreammux", "mux", batch_size=1, width=FRAME_W, height=FRAME_H)
    p.link(("src", "mux"), ("", "sink_%u"))
    mux = p["mux"]
    check(mux is not None, "Pipeline['mux']")
    check(int(mux.get("batch_size")) == 1 or int(mux.get("batch-size")) == 1, "kwargs batch_size")


def test_nvosdbin_alias(Pipeline):
    """NVIDIA samples add nvosdbin; our factory is nvdsosd."""
    p = Pipeline("alias")
    try:
        p.add("nvosdbin", "osd")
    except Exception as exc:  # noqa: BLE001
        check(False, f"add nvosdbin (alias to nvdsosd): {exc}")
        return
    check(p["osd"] is not None, "nvosdbin alias created an element")


def test_flow_inject_appsrc(
    Flow, Pipeline, Buffer, BufferProvider, Probe, BufferOperator, RenderMode
):
    """Flow.inject (appsrc) → render DISCARD uses mux/convert/osd when enable_osd."""

    class Frames(BufferProvider):
        def __init__(self):
            super().__init__()
            self.width = FRAME_W
            self.height = FRAME_H
            self.format = "NV12"
            self.framerate = 30
            self.n = 0
            self.want = 4

        def generate(self, size):
            _ = size
            if self.n >= self.want:
                return Buffer()
            self.n += 1
            y = FRAME_W * FRAME_H
            return Buffer(bytes([0x10] * y + [0x80] * (y // 2)))

    class Counter(BufferOperator):
        def __init__(self):
            super().__init__()
            self.n = 0

        def handle_buffer(self, buffer):
            self.n += 1
            return True

    counter = Counter()
    pipeline = Pipeline("flow-inject")
    flow = (
        Flow(pipeline)
        .inject([Frames()])
        .render(mode=RenderMode.DISCARD, enable_osd=True, sync=False)
    )
    # Count on osd src so the probe is downstream of mux→convert→osd, not appsrc.
    pipeline.attach("osd", Probe("counter", counter), tips="src")
    try:
        flow()
    except Exception as exc:  # noqa: BLE001
        check(False, f"Flow.inject/render: {exc}")
        return
    check(counter.n >= 1, f"Flow inject ≥1 buffer (got {counter.n})")
    print(f"flow inject→render DISCARD: buffers={counter.n}")


def test_nvinfer_dummy(Pipeline, Probe, BufferOperator):
    """Optional: mux → nvinfer dummy → osd → fakesink (no NGC / no ONNX)."""

    class Counter(BufferOperator):
        def __init__(self):
            super().__init__()
            self.n = 0

        def handle_buffer(self, buffer):
            self.n += 1
            return True

    counter = Counter()
    caps = f"video/x-raw,format=NV12,width={FRAME_W},height={FRAME_H},framerate=30/1"
    with tempfile.TemporaryDirectory(prefix="psm-nvinfer-") as td:
        cfg = Path(td) / "dummy.txt"
        cfg.write_text(
            "[property]\n"
            "gpu-id=0\nbatch-size=1\nnetwork-mode=0\nnetwork-type=0\n"
            "infer-dims=3;640;640\ngie-unique-id=1\ninterval=0\nprocess-mode=1\n"
        )
        pipeline = Pipeline("nvinfer-dummy")
        pipeline.add("videotestsrc", "src", {"num-buffers": 4, "is-live": False})
        pipeline.add("capsfilter", "cf", {"caps": caps})
        pipeline.add(
            "nvstreammux",
            "mux",
            {"batch-size": 1, "width": FRAME_W, "height": FRAME_H, "batched-push-timeout": 40000},
        )
        pipeline.add("nvinfer", "infer", {"config-file-path": str(cfg)})
        pipeline.add("nvdsosd", "osd", {"process-mode": 0})
        pipeline.add("fakesink", "sink", {"sync": False})
        pipeline.link("src", "cf")
        pipeline.link(("cf", "mux"), ("", "sink_%u"))
        pipeline.link("mux", "infer", "osd", "sink")
        pipeline.attach("infer", Probe("counter", counter), tips="src")
        try:
            pipeline.start().wait()
        except Exception as exc:  # noqa: BLE001
            check(False, f"nvinfer dummy PLAYING→EOS: {exc}")
            return
        check(counter.n >= 1, f"nvinfer dummy ≥1 buffer (got {counter.n})")
        print(f"pipeline mux→nvinfer dummy→osd: buffers={counter.n}")


def test_batch_metadata_operator_shape(BatchMetadataOperator):
    class Marker(BatchMetadataOperator):
        def handle_metadata(self, batch_meta):
            _ = batch_meta

    m = Marker()
    check(callable(m.handle_metadata), "BatchMetadataOperator.handle_metadata")


if __name__ == "__main__":
    sys.exit(main())
