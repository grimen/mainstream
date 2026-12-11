#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Inventory the frozen C ABI and explicitly track CPU-first coverage."""

import argparse
import hashlib
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]

# docs/research/contracts/DECISION-CPU-REFERENCE-PRECONDITIONS.md section 3:
# device-bound public interfaces (measured with the GPU cohort, not on CPU).
DEVICE_BOUND = {
    "nvds_batch_jpegenc": None,  # every method: the context takes a GPU id
    "nvmot_nvdcf": {
        "NvMOT_Init",
        "NvMOT_DeInit",
        "NvMOT_Process",
        "NvMOT_RemoveStreams",
        "NvMOT_RetrieveMiscData",
        "NvMOT_UpdateParams",
    },
}

# Section 4: CPU interfaces for which no documented recipe gives a valid
# NVIDIA reference workload. MainStream keeps its contract tests; the gate
# lists these instead of deciding them, and never turns them into passes.
NO_REFERENCE = {
    "nvds_meta::nvds_remove_user_meta_from_roi": (
        "no Apache call site; reference exits on a complete ROI fixture"
    ),
    "nvbufsurface::NvBufSurface2Raw": (
        "header leaves the supported memory types open; reference copies no SYSTEM bytes"
    ),
    "nvbufsurface::Raw2NvBufSurface": (
        "header leaves the supported memory types open; reference copies no SYSTEM bytes"
    ),
    "gst_helper::gst_nvquery_text_embedding_parse": (
        "reference parse does not return the data the header documents"
    ),
    "gst_helper::gst_nvquery_text_embedding_parse_request": (
        "reference parse does not return the input the header documents"
    ),
    "nvds_yml_parser::nvds_parse_alsasrc": ("reference does not set the configured ALSA device"),
}


def classify_scope(row):
    """Apply the device-bound and no-reference decisions to one row."""
    symbols = DEVICE_BOUND.get(row["library"], ())
    if row["library"] in DEVICE_BOUND and (symbols is None or row["symbol"] in symbols):
        row["scope"] = "gpu"
    if row["id"] in NO_REFERENCE:
        row["scope"] = "no_reference"
        row["reason"] = NO_REFERENCE[row["id"]]
    return row


def generate():
    rows = {}
    sources = {}
    for path in sorted((ROOT / "abi").glob("*.sym")):
        sources[str(path.relative_to(ROOT))] = hashlib.sha256(path.read_bytes()).hexdigest()
        for symbol in path.read_text().split():
            scope = "internal" if path.stem == "provider_migraphx" else "cpu"
            if path.stem == "nvbufsurftransform" and symbol not in (
                "NvBufSurfTransformGetSessionParams",
                "NvBufSurfTransformSetSessionParams",
                "NvBufSurfTransformSetDefaultSession",
            ):
                scope = "gpu"
            rows[path.stem + "::" + symbol] = dict(
                id=path.stem + "::" + symbol, library=path.stem, symbol=symbol, scope=scope
            )
    for filename, library, prefix in [
        (
            "nvbufsurface.h",
            "nvbufsurface",
            r"(?:NvBufSurface|NvBuffer|Raw2NvBufSurface)[A-Za-z0-9_]*",
        ),
        ("nvds_version.h", "nvds_meta", r"nvds_[A-Za-z0-9_]*"),
        ("gstnvdsseimeta.h", "gstnvdsseimeta", r"gst_[A-Za-z0-9_]*"),
        ("nvdsmeta.h", "nvds_meta", r"nvds_[A-Za-z0-9_]*"),
        ("nvds_audio_meta.h", "nvds_meta", r"nvds_[A-Za-z0-9_]*"),
        ("nvds_roi_meta.h", "nvds_meta", r"nvds_[A-Za-z0-9_]*"),
        ("gstnvdsmeta.h", "nvdsgst_meta", r"(?:gst_buffer_|nvds_)[A-Za-z0-9_]*"),
        ("nvds_latency_meta.h", "gst_helper", r"nvds_[A-Za-z0-9_]*"),
        ("nvds_latency_meta_internal.h", "gst_helper", r"nvds_[A-Za-z0-9_]*"),
        *[
            (header, "gst_helper", r"gst_nv[A-Za-z0-9_]*")
            for header in (
                "gst-nvmessage.h",
                "gst-nvdscustommessage.h",
                "gst-nvevent.h",
                "gst-nvcustomevent.h",
                "gst-nvdscustomevent.h",
                "gst-nvquery.h",
                "gst-nvquery-internal.h",
            )
        ],
    ]:
        path = ROOT / "includes" / filename
        sources[str(path.relative_to(ROOT))] = hashlib.sha256(path.read_bytes()).hexdigest()
        text = re.sub(r"/\*.*?\*/", "", path.read_text(), flags=re.S)
        text = re.sub(r'\basm\s*\(\s*"[^"]*"\s*\)', "", text)
        for symbol in sorted(set(re.findall(r"\b(" + prefix + r")\s*\([^;{}]*\)\s*;", text))):
            scope = (
                "gpu"
                if any(
                    word in symbol
                    for word in ("Cuda", "Egl", "Nvmm", "DeviceInfo", "FromFd", "Import")
                )
                else "cpu"
            )
            if library == "nvbufsurface" and symbol in (
                "NvBufSurfaceMap",
                "NvBufSurfaceUnMap",
                "NvBufSurfaceSyncForCpu",
                "NvBufSurfaceSyncForDevice",
                "NvBufSurfaceSyncGpuL2CacheForDevice",
            ):
                # Public header restricts mapping/cache synchronization to hardware memory.
                scope = "gpu"
            rows[library + "::" + symbol] = dict(
                id=library + "::" + symbol, library=library, symbol=symbol, scope=scope
            )
    # Link names emitted by our compiler for the frozen public C++ declarations.
    for name in ("gst_buffer_add_video_sei_meta", "gst_buffer_get_video_sei_meta"):
        rows["gstnvdsseimeta::" + name]["abi_symbol"] = "_Z29" + name + "P10_GstBuffer"
    return dict(
        schema=1,
        sources=sources,
        interfaces=sorted((classify_scope(r) for r in rows.values()), key=lambda row: row["id"]),
        limitations=[
            "Public metadata, surface and GStreamer helper C declarations plus frozen ABI; C++ methods, plugin properties, network services and bindings still require inventory expansion. Missing CPU measurements block coverage completion."
        ],
    )


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("output", type=Path)
    a = p.parse_args()
    a.output.write_text(json.dumps(generate(), indent=2) + "\n")
