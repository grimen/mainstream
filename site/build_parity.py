#!/usr/bin/env python3
"""Render the feature, module, and example/app coverage matrix in site/index.html.

    python3 site/build_parity.py                           # from features.tsv + coverage baselines
    just parity                                            # writes build/parity.json
    python3 site/build_parity.py --report build/parity.json

Replaces everything between <!-- parity:start --> and <!-- parity:end --> with a
static HTML table, so search engines and agents read every row without JavaScript.
The page script adds fuzzy filtering, section selection, and status chips on top.

Without --report, every row's test mapping comes from tests/parity/features.tsv
and every GPU/CPU line coverage percentage comes directly from the locked ratchet
baselines (tests/coverage/baseline-gpu.json and tests/coverage/baseline.json).
With --report, live CTest pass/fail/not-proven verdicts from that run are
overlaid onto every feature and example/app row.
Standard library only.
"""

from __future__ import annotations

import argparse
import configparser
import html
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "site"))
sys.path.insert(0, str(ROOT / "tools" / "parity"))

PAGE = ROOT / "site" / "index.html"
FEATURES = ROOT / "tests" / "parity" / "features.tsv"
DOCS_TSV = ROOT / "tests" / "parity" / "ds-docs-9.1.tsv"
COV_GPU = ROOT / "tests" / "coverage" / "baseline-gpu.json"
COV_CPU = ROOT / "tests" / "coverage" / "baseline.json"
REPO = "https://github.com/grimen/mainstream"
DOCS_URL = "https://archive.docs.nvidia.com/metropolis/deepstream/9.1/text/"
START, END = "<!-- parity:start -->", "<!-- parity:end -->"

# Full-suite line totals from the locked coverage baseline runs (PR #1255).
GPU_LINE_SUMMARY = "99.95%"
CPU_LINE_SUMMARY = "97.33%"

# Report verdict -> (css key, label, glyph)
REPORT_STATE = {
    "pass": ("done", "pass", "●"),
    "not proven": ("progress", "not proven", "◐"),
    "fail": ("fail", "fail", "✕"),
    "no test": ("planned", "no test", "○"),
}
STATIC_STATE = {
    "tested": ("done", "tested", "●"),
    "no test": ("planned", "no test", "○"),
}
OUT = ("out", "out of scope", "–")

# Logical section grouping for DeepStream 9.1 documentation pages.
DOC_GROUPS: list[tuple[str, str, set[str]]] = [
    (
        "doc-core",
        "DeepStream 9.1: Core APIs & metadata",
        {"DS_API_Guide.html", "DS_plugin_metadata.html"},
    ),
    (
        "doc-infer",
        "DeepStream 9.1: Inference (nvinfer & nvinferserver)",
        {
            "DS_plugin_gst-nvinfer.html",
            "DS_plugin_gst-nvinferserver.html",
            "DS_plugin_gst-nvdspreprocess.html",
            "DS_plugin_gst-nvdspostprocess.html",
            "DS_using_custom_model.html",
            "DS_on_the_fly_model.html",
        },
    ),
    (
        "doc-track",
        "DeepStream 9.1: Tracking",
        {"DS_plugin_gst-nvtracker.html", "DS_MV3DT.html"},
    ),
    (
        "doc-video",
        "DeepStream 9.1: Stream graph, video & OSD",
        {
            "DS_plugin_gst-nvstreammux.html",
            "DS_plugin_gst-nvstreammux2.html",
            "DS_plugin_gst-nvstreamdemux.html",
            "DS_plugin_gst-nvmultistreamtiler.html",
            "DS_plugin_gst-nvdsosd.html",
            "DS_plugin_gst-nvvideoconvert.html",
            "DS_plugin_gst-nvdewarper.html",
            "DS_plugin_gst-nvof.html",
            "DS_plugin_gst-nvofvisual.html",
            "DS_plugin_gst-nvsegvisual.html",
            "DS_plugin_gst-nvdsanalytics.html",
            "DS_plugin_gst-nvdsmetautils.html",
            "DS_plugin_gst-nvdsmetamux.html",
            "DS_plugin_gst-nvdsvideotemplate.html",
            "DS_plugin_gst-nvdsdynamicsrcbin.html",
            "DS_plugin_gst-nvmultiurisrcbin.html",
            "DS_plugin_gst-nvurisrcbin.html",
            "DS_plugin_gst-nvreplay.html",
            "DS_plugin_gst-nvvideotestsrc.html",
            "DS_sample_custom_gstream.html",
            "DS_Smart_video.html",
            "DS_NTP_Timestamp.html",
        },
    ),
    (
        "doc-codec",
        "DeepStream 9.1: Codecs & transport",
        {
            "DS_plugin_gst-nvvideo4linux2.html",
            "DS_plugin_gst-nvjpegdec.html",
            "DS_plugin_gst-nvjpegenc.html",
            "DS_plugin_gst-nvimagedec.html",
            "DS_plugin_gst-nvimageenc.html",
            "DS_plugin_gst-nvdsudpsrc.html",
            "DS_plugin_gst-nvdsudpsink.html",
            "DS_plugin_gst-nvdsucx.html",
            "DS_plugin_gst-nvdsxfer.html",
            "DS_plugin_gst-nvunixfd.html",
        },
    ),
    (
        "doc-iot",
        "DeepStream 9.1: Messaging, REST, NMOS & observability",
        {
            "DS_plugin_gst-nvmsgconv.html",
            "DS_plugin_gst-nvmsgbroker.html",
            "DS_IoT.html",
            "DS_RestServer.html",
            "DS_OpenTelemetry.html",
            "DS_library_nvdsnmos.html",
        },
    ),
    (
        "doc-3d",
        "DeepStream 9.1: 3D & multimodal",
        {
            "DS_3D_Custom_Manual.html",
            "DS_3D_Action.html",
            "DS_3D_Lidar_Inference.html",
            "DS_3D_MultiModal_Lidar_Sensor_Fusion.html",
            "DS_3D_MultiModal_Lidar_Camera_BEVFusion.html",
            "DS_3D_MultiModal_Lidar_Camera_V2XFusion.html",
            "DS_Can_Orientation.html",
            "DS_plugin_gst-nvds3dfilter.html",
            "DS_plugin_gst-nvds3dbridge.html",
            "DS_plugin_gst-nvds3dmixer.html",
        },
    ),
    (
        "doc-sdk",
        "DeepStream 9.1: Service Maker, Python & apps",
        {
            "DS_C_Sample_Apps.html",
            "DS_Python_Sample_Apps.html",
            "DS_ref_app_deepstream.html",
            "DS_ref_app_test5.html",
            "DS_ref_app_nmos.html",
            "DS_ref_app_vllm_plugin.html",
            "DS_TAO_integration.html",
            "DS_service_maker_cpp.html",
            "DS_service_maker_python.html",
            "DS_service_maker_python_quick_start.html",
            "DS_service_maker_python_intro_to_flow_api.html",
            "DS_service_maker_python_intro_to_pipeline_api.html",
            "DS_service_maker_python_advanced_features.html",
            "DS_service_maker_traditional_app_migration.html",
            "DS_service_maker_plugin.html",
            "DS_Libraries.html",
        },
    ),
    (
        "doc-tools",
        "DeepStream 9.1: Tooling & tuning",
        {
            "DS_Performance.html",
            "DS_Accuracy.html",
            "Pipetuner-guide.html",
            "DS_Inference_Builder.html",
            "DS_AI_Agent.html",
            "DS_AI_Agent_MCP.html",
            "DS_AutoMagicCalib.html",
        },
    ),
]

APP_TREES: list[tuple[str, str, str]] = [
    ("app-sdk", "Apps: SDK sample apps", "src/apps/sample_apps"),
    ("app-sm", "Apps: Service Maker apps", "src/service-maker/sources/apps"),
    ("app-ref", "Apps: Reference apps", "examples/nvidia/deepstream_reference_apps"),
    ("app-py", "Apps: Python apps", "examples/nvidia/deepstream_python_apps"),
    ("app-tao", "Apps: TAO apps", "src/apps/tao_apps"),
    ("app-yolo", "Apps: YOLO DeepStream", "examples/nvidia/yolo_deepstream"),
    ("app-savant", "Apps: Savant samples", "examples/savant"),
]

# Explicit feature/page/app -> runtime coverage area(s) in tests/coverage/baseline*.json.
DOC_FEATURE_AREAS: dict[tuple[str, str], list[str]] = {
    ("docs:DS_API_Guide.html", "NvBufSurface API"): ["src/libs/surface", "src/libs/fdmap"],
    ("docs:DS_API_Guide.html", "NvDsMemoryAllocator / buffer pool"): [
        "src/libs/mem_allocator",
        "src/libs/gst_helper",
    ],
    ("docs:DS_API_Guide.html", "NvDsYamlParser"): ["src/libs/yml_parser"],
    ("docs:DS_API_Guide.html", "Device and platform info"): ["src/libs/ms_cudart"],
    ("docs:DS_plugin_metadata.html", "NvDsBatchMeta and meta lists"): ["src/libs/nvds_meta"],
    ("docs:DS_plugin_metadata.html", "GstBuffer meta attach / extract"): ["src/libs/nvdsgst_meta"],
    ("docs:DS_plugin_metadata.html", "User / custom metadata"): [
        "src/libs/nvds_meta",
        "src/bindings",
    ],
    ("docs:DS_plugin_metadata.html", "Metadata upstream of nvstreammux"): [
        "src/libs/nvdsgst_meta",
        "src/libs/gstelements/mux",
    ],
    ("docs:DS_plugin_gst-nvinfer.html", "Gst-nvinfer element and config file"): [
        "src/libs/gstelements/nvinfer",
        "src/libs/infer",
    ],
    ("docs:DS_plugin_gst-nvinfer.html", "Secondary inference on objects"): [
        "src/libs/gstelements/nvinfer",
        "src/libs/roi_gather",
    ],
    ("docs:DS_plugin_gst-nvinfer.html", "INT8 calibration"): [
        "src/libs/gstelements/nvinfer",
        "src/libs/infer",
    ],
    ("docs:DS_plugin_gst-nvinfer.html", "Device-resident input"): [
        "src/libs/gstelements/nvinfer",
        "src/libs/surface",
    ],
    ("docs:DS_plugin_gst-nvinfer.html", "Detector to encoded output end to end"): [
        "src/libs/gstelements/nvinfer",
        "src/libs/gstelements/v4l2enc",
    ],
    ("docs:DS_plugin_gst-nvinfer.html#Segmentation Metadata", "Segmentation metadata"): [
        "src/libs/gstelements/segvisual",
        "src/libs/gstelements/nvinfer",
    ],
    ("docs:DS_plugin_gst-nvinfer.html#cluster-mode = 1 | DBSCAN", "cluster-mode 1 DBSCAN"): [
        "src/libs/gstelements/nvinfer",
        "src/libs/inferutils",
    ],
    ("docs:DS_plugin_gst-nvstreammux2.html#Video and Audio muxing Use cases", "Video and audio muxing"): [
        "src/libs/gstelements/mux",
        "src/libs/gstelements/nvinferaudio",
    ],
    ("docs:DS_plugin_gst-nvvideo4linux2.html#Decoder", "Decoder"): ["src/libs/gstelements/v4l2dec"],
    ("docs:DS_plugin_gst-nvvideo4linux2.html#Encoder", "Encoder"): ["src/libs/gstelements/v4l2enc"],
    ("docs:DS_plugin_gst-nvmsgbroker.html#nvds_logger: Logging Framework", "nvds_logger"): [
        "src/libs/nvds_logger"
    ],
    ("docs:DS_Libraries.html", "CV-CUDA"): ["src/libs/cvcuda"],
    ("docs:DS_Libraries.html", "nvImageCodec"): ["src/libs/nvimgcodec"],
    ("docs:DS_Libraries.html", "PyNvVideoCodec"): [
        "src/libs/gstelements/v4l2dec",
        "src/libs/gstelements/v4l2enc",
    ],
    ("docs:DS_Libraries.html", "deepstream_libraries wheel"): [
        "src/bindings",
        "src/libs/cvcuda",
        "src/libs/nvimgcodec",
    ],
}

DOC_PAGE_AREAS: dict[str, list[str]] = {
    "DS_C_Sample_Apps.html": [
        "src/libs/gstelements/nvinfer",
        "src/libs/gstelements/mux",
        "src/libs/gstelements/osd",
    ],
    "DS_Python_Sample_Apps.html": ["src/bindings"],
    "DS_ref_app_deepstream.html": [
        "src/libs/gstelements/nvinfer",
        "src/libs/gstelements/mux",
        "src/libs/gstelements/tiler",
        "src/libs/gstelements/osd",
    ],
    "DS_ref_app_test5.html": [
        "src/libs/gstelements/nvinfer",
        "src/libs/gstelements/msgconv",
        "src/libs/gstelements/msgbroker",
    ],
    "DS_ref_app_nmos.html": ["src/libs/nvdsnmos"],
    "DS_ref_app_vllm_plugin.html": ["src/libs/gstelements/nvinfer", "src/libs/nvds_meta"],
    "DS_sample_custom_gstream.html": ["src/libs/gstelements/dsexample"],
    "DS_TAO_integration.html": [
        "src/libs/gstelements/nvinfer",
        "src/libs/ms_cudart",
        "src/libs/gstelements/nvvideoencfilesinkbin",
    ],
    "DS_3D_Custom_Manual.html": ["src/libs/gstelements/ds3d"],
    "DS_Performance.html": ["src/libs/gstelements/nvinfer", "src/libs/gstelements/mux"],
    "DS_using_custom_model.html": ["src/libs/gstelements/nvinfer"],
    "DS_MV3DT.html": ["src/libs/tracker", "src/libs/gstelements/nvtracker"],
    "DS_3D_MultiModal_Lidar_Sensor_Fusion.html": ["src/libs/gstelements/ds3d"],
    "DS_Smart_video.html": ["src/libs/gstelements/nvdssr"],
    "DS_IoT.html": ["src/libs/gstelements/msgconv", "src/libs/gstelements/msgbroker"],
    "DS_on_the_fly_model.html": ["src/libs/gstelements/nvinfer", "src/libs/infer"],
    "DS_NTP_Timestamp.html": ["src/libs/gstelements/mux"],
    "DS_RestServer.html": ["src/libs/nvds_rest_server"],
    "DS_OpenTelemetry.html": ["src/libs/nvds_otel"],
    "DS_3D_Action.html": ["src/libs/gstelements/nvdspreprocess", "src/libs/gstelements/nvinfer"],
    "DS_3D_Lidar_Inference.html": ["src/libs/gstelements/ds3d"],
    "DS_library_nvdsnmos.html": ["src/libs/nvdsnmos"],
    "DS_Can_Orientation.html": [
        "src/libs/gstelements/nvdspreprocess",
        "src/libs/gstelements/nvinfer",
    ],
    "DS_plugin_gst-nvdspreprocess.html": ["src/libs/gstelements/nvdspreprocess"],
    "DS_plugin_gst-nvinfer.html": ["src/libs/gstelements/nvinfer"],
    "DS_plugin_gst-nvinferserver.html": ["src/libs/gstelements/nvinferserver", "src/libs/infer"],
    "DS_plugin_gst-nvtracker.html": ["src/libs/gstelements/nvtracker", "src/libs/tracker"],
    "DS_plugin_gst-nvstreammux.html": ["src/libs/gstelements/mux"],
    "DS_plugin_gst-nvstreammux2.html": ["src/libs/gstelements/mux"],
    "DS_plugin_gst-nvstreamdemux.html": ["src/libs/gstelements/mux"],
    "DS_plugin_gst-nvmultistreamtiler.html": ["src/libs/gstelements/tiler"],
    "DS_plugin_gst-nvdsosd.html": ["src/libs/gstelements/osd"],
    "DS_plugin_gst-nvdsmetautils.html": ["src/libs/gstelements/metautils"],
    "DS_plugin_gst-nvdsmetamux.html": ["src/libs/gstelements/metamux"],
    "DS_plugin_gst-nvdsvideotemplate.html": ["src/libs/gstelements/videotemplate"],
    "DS_plugin_gst-nvvideoconvert.html": [
        "src/libs/gstelements/videoconvert",
        "src/libs/surftransform",
    ],
    "DS_plugin_gst-nvdewarper.html": ["src/libs/gstelements/dewarper"],
    "DS_plugin_gst-nvof.html": ["src/libs/gstelements/nvof"],
    "DS_plugin_gst-nvofvisual.html": ["src/libs/gstelements/nvof"],
    "DS_plugin_gst-nvsegvisual.html": ["src/libs/gstelements/segvisual"],
    "DS_plugin_gst-nvjpegdec.html": ["src/libs/gstelements/nvimage"],
    "DS_plugin_gst-nvimagedec.html": ["src/libs/gstelements/nvimage"],
    "DS_plugin_gst-nvjpegenc.html": ["src/libs/gstelements/nvimage", "src/libs/obj_encode"],
    "DS_plugin_gst-nvimageenc.html": ["src/libs/gstelements/nvimage"],
    "DS_plugin_gst-nvmsgconv.html": ["src/libs/gstelements/msgconv", "src/libs/nvmsgconv"],
    "DS_plugin_gst-nvmsgbroker.html": ["src/libs/gstelements/msgbroker", "src/libs/nvmsgbroker"],
    "DS_plugin_gst-nvdsanalytics.html": ["src/libs/gstelements/analytics", "src/libs/analytics"],
    "DS_plugin_gst-nvdsdynamicsrcbin.html": ["src/libs/gstelements/dynamicsrcbin"],
    "DS_plugin_gst-nvdsudpsrc.html": ["src/libs/gstelements/nvdsudp"],
    "DS_plugin_gst-nvdsudpsink.html": ["src/libs/gstelements/nvdsudp"],
    "DS_plugin_gst-nvdspostprocess.html": ["src/libs/gstelements/nvdspostprocess"],
    "DS_plugin_gst-nvds3dfilter.html": ["src/libs/gstelements/ds3d"],
    "DS_plugin_gst-nvds3dbridge.html": ["src/libs/gstelements/ds3d"],
    "DS_plugin_gst-nvds3dmixer.html": ["src/libs/gstelements/ds3d"],
    "DS_plugin_gst-nvdsucx.html": ["src/libs/gstelements/nvdsucx"],
    "DS_plugin_gst-nvdsxfer.html": ["src/libs/gstelements/nvdsxfer"],
    "DS_plugin_gst-nvvideotestsrc.html": ["src/libs/gstelements/nvvideotestsrc"],
    "DS_plugin_gst-nvmultiurisrcbin.html": ["src/libs/gstelements/multiurisrcbin"],
    "DS_plugin_gst-nvreplay.html": ["src/libs/gstelements/nvreplay"],
    "DS_plugin_gst-nvurisrcbin.html": ["src/libs/gstelements/urisrcbin"],
    "DS_plugin_gst-nvunixfd.html": ["src/libs/gstelements/unixfd"],
    "DS_service_maker_cpp.html": ["src/service-maker"],
    "DS_service_maker_python.html": ["src/service-maker"],
    "DS_service_maker_python_quick_start.html": ["src/service-maker"],
    "DS_service_maker_python_intro_to_flow_api.html": ["src/service-maker"],
    "DS_service_maker_python_intro_to_pipeline_api.html": ["src/service-maker"],
    "DS_service_maker_python_advanced_features.html": ["src/service-maker"],
    "DS_service_maker_traditional_app_migration.html": ["src/service-maker"],
    "DS_service_maker_plugin.html": ["src/service-maker"],
}


def areas_for_app(app_path: str) -> list[str]:
    """Map an upstream app directory to the primary mainstream coverage area(s) it exercises."""
    name = app_path.rsplit("/", 1)[-1]
    if app_path.startswith("src/service-maker/"):
        return ["src/service-maker"]
    if app_path.startswith("examples/nvidia/yolo_deepstream"):
        return ["src/libs/gstelements/nvinfer", "src/libs/infer"]
    if app_path.startswith("src/apps/tao_apps/"):
        if "nvocdr" in name:
            return ["src/libs/nvocdr"]
        if "pose-classification" in name:
            return ["src/libs/gstelements/nvinfer", "src/libs/gstelements/nvvideoencfilesinkbin"]
        if "/pysm-apps/" in app_path:
            return ["src/service-maker", "src/libs/gstelements/nvinfer"]
        return ["src/libs/gstelements/nvinfer", "src/libs/ms_cudart"]
    if app_path.startswith("examples/nvidia/deepstream_python_apps"):
        if "analytics" in name:
            return ["src/bindings", "src/libs/analytics"]
        if "opticalflow" in name:
            return ["src/bindings", "src/libs/gstelements/nvof"]
        if "preprocess" in name:
            return ["src/bindings", "src/libs/gstelements/nvdspreprocess"]
        if "seg" in name:
            return ["src/bindings", "src/libs/gstelements/segvisual"]
        if "demux" in name or "runtime_source" in name:
            return ["src/bindings", "src/libs/gstelements/mux"]
        if "test4" in name:
            return ["src/bindings", "src/libs/gstelements/msgbroker"]
        if "test2" in name:
            return ["src/bindings", "src/libs/gstelements/nvtracker"]
        return ["src/bindings", "src/libs/gstelements/nvinfer"]
    if app_path.startswith("examples/savant"):
        if "fisheye" in name:
            return ["src/bindings", "src/libs/gstelements/dewarper"]
        if "kafka_redis" in name:
            return ["src/bindings", "src/libs/gstelements/msgbroker"]
        if "uridecodebin" in name:
            return ["src/bindings", "src/libs/gstelements/urisrcbin"]
        if "meta_merge" in name:
            return ["src/bindings", "src/libs/gstelements/metamux"]
        if "opencv" in name:
            return ["src/bindings", "src/libs/gstelements/dsexample"]
        if "yolov11_seg" in name or "panoptic" in name:
            return ["src/bindings", "src/libs/gstelements/nvinfer", "src/libs/gstelements/segvisual"]
        if "traffic_meter" in name or "object_counting" in name or "face_reid" in name:
            return ["src/bindings", "src/libs/gstelements/nvinfer", "src/libs/gstelements/nvtracker"]
        return ["src/bindings", "src/libs/gstelements/nvinfer"]
    # SDK sample apps and Reference apps
    if "Triton" in name:
        return ["src/libs/gstelements/nvinferserver", "src/libs/infer"]
    if "analytics" in name:
        return ["src/libs/gstelements/analytics", "src/libs/analytics"]
    if "nvof" in name or name == "anomaly":
        return ["src/libs/gstelements/nvof"]
    if "dewarper" in name:
        return ["src/libs/gstelements/dewarper"]
    if "ucx" in name:
        return ["src/libs/gstelements/nvdsucx"]
    if "ipc" in name:
        return ["src/libs/gstelements/unixfd"]
    if "server" in name:
        return ["src/libs/nvds_rest_server"]
    if "nmos" in name:
        return ["src/libs/nvdsnmos"]
    if "testsr" in name:
        return ["src/libs/gstelements/nvdssr"]
    if "dynamicsrcbin" in name:
        return ["src/libs/gstelements/dynamicsrcbin"]
    if "opencv" in name:
        return ["src/libs/gstelements/dsexample"]
    if "appsrc" in name:
        return ["src/libs/gstelements/appsink", "src/libs/ms_cudart"]
    if "preprocess" in name or "action-recognition" in name or "can-orientation" in name:
        return ["src/libs/gstelements/nvdspreprocess", "src/libs/gstelements/nvinfer"]
    if "lidar" in name or "sensor-fusion" in name:
        return ["src/libs/gstelements/ds3d"]
    if "image-decode" in name:
        return ["src/libs/gstelements/nvimage"]
    if "image-meta" in name:
        return ["src/libs/obj_encode"]
    if "demuxer" in name or "runtime_source" in name:
        return ["src/libs/gstelements/mux"]
    if "custom-tile" in name:
        return ["src/libs/gstelements/tiler"]
    if "tracker" in name or "test2" in name:
        return ["src/libs/gstelements/nvtracker", "src/libs/tracker"]
    if "test4" in name or "test5" in name:
        return ["src/libs/gstelements/msgconv", "src/libs/gstelements/msgbroker"]
    if "metadata" in name:
        return ["src/libs/nvds_meta", "src/libs/nvdsgst_meta"]
    if "parallel_inference" in name:
        return ["src/libs/gstelements/metamux", "src/libs/gstelements/nvinfer"]
    if "pyservicemaker" in name:
        return ["src/service-maker"]
    return ["src/libs/gstelements/nvinfer", "src/libs/gstelements/mux"]


def areas_for_feature(source: str, name: str) -> list[str]:
    """Return runtime coverage area(s) for a documented feature or app row."""
    if source.startswith("app:"):
        return areas_for_app(source[len("app:") :])
    if (source, name) in DOC_FEATURE_AREAS:
        return DOC_FEATURE_AREAS[(source, name)]
    page = source[len("docs:") :].split("#", 1)[0]
    return DOC_PAGE_AREAS.get(page, [])


def esc(text: str) -> str:
    return html.escape(str(text), quote=True)


def fmt_pct(value: float) -> str:
    if value == 100.0:
        return "100.0%"
    return f"{value:.2f}%"


def cov_cell(areas: list[str], baseline: dict[str, float]) -> str:
    """One number per row. A row that uses several modules shows its weakest module,
    and the tooltip lists each module's own coverage."""
    if not areas:
        return '<td class="cov cov-na">—</td>'
    vals = [baseline[a] for a in areas]
    lo = min(vals)
    cls = "cov-hi" if lo >= 99.5 else ("cov-mid" if lo >= 90.0 else "cov-low")
    if len(areas) == 1:
        return f'<td class="cov {cls}">{fmt_pct(lo)}</td>'
    detail = ", ".join(f"{a.rsplit('/', 1)[-1]} {fmt_pct(baseline[a])}" for a in areas)
    if max(vals) == lo:
        tip = esc(f"All {len(areas)} modules: {detail}")
        return f'<td class="cov {cls}" title="{tip}">{fmt_pct(lo)}<span class="sr-only"> ({tip})</span></td>'
    tip = esc(f"Lowest of {len(areas)} modules: {detail}")
    return f'<td class="cov {cls}" title="{tip}">{fmt_pct(lo)}<sup aria-hidden="true">min</sup><span class="sr-only"> ({tip})</span></td>'


def _submodules() -> list[tuple[str, str, str]]:
    """(path, browse URL, pinned commit) for each submodule, longest path first."""
    cp = configparser.ConfigParser()
    cp.read(ROOT / ".gitmodules", encoding="utf-8")
    subs = []
    for sec in cp.sections():
        path, url = cp[sec].get("path"), cp[sec].get("url", "")
        if not path or not url.startswith("https://github.com/"):
            continue
        out = subprocess.run(
            ["git", "-C", str(ROOT), "ls-tree", "HEAD", path],
            capture_output=True,
            text=True,
            check=False,
        ).stdout.split()
        if len(out) >= 3 and out[1] == "commit":
            subs.append((path, url.removesuffix(".git"), out[2]))
    return sorted(subs, key=lambda t: -len(t[0]))


SUBMODULES = _submodules()


def source_tree_url(path: str) -> str:
    """GitHub page for a repo path; paths inside a submodule go to its pinned upstream commit."""
    for sub, url, sha in SUBMODULES:
        if path == sub or path.startswith(sub + "/"):
            rest = path[len(sub) :].lstrip("/")
            return f"{url}/tree/{sha}/{rest}" if rest else f"{url}/tree/{sha}"
    return f"{REPO}/tree/main/{path}"


def short_area(area: str) -> str:
    if area.startswith("src/libs/gstelements/"):
        return area[len("src/libs/gstelements/") :]
    if area.startswith("src/libs/"):
        return area[len("src/libs/") :]
    return area[len("src/") :]


def pct(n: int, d: int) -> str:
    v = 100 * n / d if d else 0
    return "&lt;1%" if 0 < v < 1 else f"{round(v)}%"


def load_baselines() -> tuple[dict[str, float], dict[str, float]]:
    gpu = json.loads(COV_GPU.read_text(encoding="utf-8"))["areas"]
    cpu = json.loads(COV_CPU.read_text(encoding="utf-8"))["areas"]
    assert set(gpu) == set(cpu), "baseline-gpu.json and baseline.json area sets diverged"
    return gpu, cpu


def module_groups(gpu: dict[str, float], cpu: dict[str, float]) -> list[dict]:
    core = sorted(a for a in gpu if a.startswith("src/libs/") and not a.startswith("src/libs/gstelements/"))
    elems = sorted(a for a in gpu if a.startswith("src/libs/gstelements/"))
    top = sorted(a for a in gpu if not a.startswith("src/libs/"))
    groups = []
    for gid, title, items in (
        ("mod-core", "Modules: Core libraries", core),
        ("mod-elem", "Modules: GStreamer elements", elems),
        ("mod-bind", "Modules: Bindings & Service Maker", top),
    ):
        at_100 = sum(1 for a in items if gpu[a] == 100.0)
        groups.append(
            {
                "id": gid,
                "kind": "module",
                "title": title,
                "badge": f"{at_100}/{len(items)} at 100% GPU",
                "rows": [
                    {
                        "name": a,
                        "source_label": "coverage ratchet",
                        "source_url": f"{REPO}/tree/main/{a}",
                        "areas": [a],
                        "state": "tested",
                        "detail": (
                            "100% reachable (upstream dead code excluded)"
                            if gpu[a] < 100.0
                            else "100% line coverage locked"
                        ),
                    }
                    for a in items
                ],
            }
        )
    return groups


def static_feature_groups(
    gpu: dict[str, float],
) -> tuple[list[dict], list[str], dict[str, dict[str, int]]]:
    import report as parity_report

    features = parity_report.load_features(FEATURES)
    docs_map = parity_report.load_docs(DOCS_TSV)

    page_to_group: dict[str, str] = {}
    for gid, _, pages in DOC_GROUPS:
        for p in pages:
            page_to_group[p] = gid

    doc_buckets: dict[str, list[dict]] = {gid: [] for gid, _, _ in DOC_GROUPS}
    app_buckets: dict[str, list[dict]] = {gid: [] for gid, _, _ in APP_TREES}
    out_rows: list[str] = []

    for f in features:
        if f.scope == "info":
            continue
        if f.scope == "out":
            out_rows.append(f.name)
            continue
        areas = areas_for_feature(f.source, f.name) if f.pattern else []
        for a in areas:
            assert a in gpu, f"unknown coverage area {a!r} for {f.source} / {f.name}"
        state = "tested" if f.pattern else "no test"
        if f.page:
            gid = page_to_group.get(f.page)
            assert gid, f"unmapped doc page {f.page!r} in DOC_GROUPS"
            doc_buckets[gid].append(
                {
                    "name": f.name,
                    "source_label": docs_map[f.page],
                    "source_url": DOCS_URL + f.page,
                    "areas": areas,
                    "state": state,
                    "detail": f.pattern,
                }
            )
        elif f.app:
            matched_gid = None
            for gid, _, prefix in APP_TREES:
                if f.app == prefix or f.app.startswith(prefix + "/"):
                    matched_gid = gid
                    break
            assert matched_gid, f"unmapped app path {f.app!r} in APP_TREES"
            app_buckets[matched_gid].append(
                {
                    "name": f.name,
                    "source_label": f.app,
                    "source_url": source_tree_url(f.app),
                    "areas": areas,
                    "state": state,
                    "detail": f.pattern,
                }
            )

    groups: list[dict] = []
    for gid, title, _ in DOC_GROUPS:
        rows = doc_buckets[gid]
        if not rows:
            continue
        tested = sum(1 for r in rows if r["state"] == "tested")
        groups.append(
            {
                "id": gid,
                "kind": "docs",
                "title": title,
                "badge": f"{tested}/{len(rows)} tested ({pct(tested, len(rows))})",
                "rows": rows,
            }
        )
    for gid, title, _ in APP_TREES:
        rows = app_buckets[gid]
        if not rows:
            continue
        tested = sum(1 for r in rows if r["state"] == "tested")
        groups.append(
            {
                "id": gid,
                "kind": "apps",
                "title": title,
                "badge": f"{tested}/{len(rows)} tested ({pct(tested, len(rows))})",
                "rows": rows,
            }
        )

    counts = {}
    for kind in ("docs", "apps"):
        rows = [r for g in groups if g["kind"] == kind for r in g["rows"]]
        counts[kind] = {
            "tested": sum(1 for r in rows if r["state"] == "tested"),
            "no test": sum(1 for r in rows if r["state"] == "no test"),
            "total": len(rows),
        }
    return groups, out_rows, counts


def report_feature_groups(data: dict, gpu: dict[str, float]) -> tuple[list[dict], list[str]]:
    groups: list[dict] = []
    for i, g in enumerate(data["groups"]):
        rows = []
        for r in g["rows"]:
            areas = areas_for_feature(r["source"], r["feature"]) if r["state"] != "no test" else []
            for a in areas:
                assert a in gpu, f"unknown coverage area {a!r} for {r['source']}"
            detail = ", ".join(f"{t['name']} ({t['state']})" for t in r["tests"])
            rows.append(
                {
                    "name": r["feature"],
                    "source_label": g["title"],
                    "source_url": g.get("url", ""),
                    "areas": areas,
                    "state": r["state"],
                    "detail": detail,
                }
            )
        passed = sum(1 for r in rows if r["state"] == "pass")
        groups.append(
            {
                "id": f"r{i}",
                "kind": g["kind"],
                "title": g["title"],
                "badge": f"{passed}/{len(rows)} pass ({pct(passed, len(rows))})",
                "rows": rows,
            }
        )
    return groups, data.get("out", [])


def render_section(report_data: dict | None) -> str:
    gpu, cpu = load_baselines()
    mod_groups = module_groups(gpu, cpu)
    gpu_100 = sum(1 for v in gpu.values() if v == 100.0)
    cpu_100 = sum(1 for v in cpu.values() if v == 100.0)
    n_mod = len(gpu)

    if report_data is None:
        feat_groups, out_rows, counts = static_feature_groups(gpu)
        state_map = STATIC_STATE
        intro = (
            f'Every runtime module (<a href="{REPO}/blob/main/tests/coverage/baseline-gpu.json">'
            f"{n_mod} locked areas</a>), every page of the "
            f'<a href="{DOCS_URL}DS_Overview.html">DeepStream 9.1 documentation</a>, and every '
            f"upstream example and Savant sample ("
            f'<a href="{REPO}/blob/main/tests/parity/features.tsv">tests/parity/features.tsv</a>). '
            "GPU % is locked line coverage on an AMD RX 7900 XT eGPU (OCuLink PCIe 4.0 ×4); "
            "CPU % is locked line coverage in the CPU container, where GPU-only code paths cannot run. "
            "Feature and example rows show the coverage of the mainstream module they exercise; "
            "a row marked <sup>min</sup> uses several modules and shows the lowest of them (hover for each). "
            "Run <code>just parity</code> for live per-test pass/fail verdicts on your hardware."
        )
        summary_html = f"""    <dl class="pm-sum">
      <div class="st-done"><dt>GPU line coverage</dt><dd><b>{GPU_LINE_SUMMARY}</b> · {gpu_100}/{n_mod} modules at 100% (RX 7900 XT eGPU)</dd></div>
      <div class="st-partial"><dt>CPU line coverage</dt><dd><b>{CPU_LINE_SUMMARY}</b> · {cpu_100}/{n_mod} modules at 100% (container)</dd></div>
      <div class="st-done"><dt>Runtime modules</dt><dd><b>{n_mod}/{n_mod}</b> locked · per-area ratchet</dd></div>
      <div class="st-done"><dt>DeepStream 9.1 features</dt><dd><b>{counts['docs']['tested']}/{counts['docs']['total']}</b> tested · {pct(counts['docs']['tested'], counts['docs']['total'])} ({counts['docs']['no test']} no test)</dd></div>
      <div class="apps st-done"><dt>Examples &amp; apps</dt><dd><b>{counts['apps']['tested']}/{counts['apps']['total']}</b> tested · {pct(counts['apps']['tested'], counts['apps']['total'])} ({counts['apps']['no test']} no test)</dd></div>
      <div class="apps"><dt>AMD eGPU peak FPS</dt><dd><b>1,036</b> FPS · YOLOv8s N8/B8 (OCuLink ×4)</dd></div>
    </dl>"""
    else:
        feat_groups, out_rows = report_feature_groups(report_data, gpu)
        state_map = REPORT_STATE
        m = report_data["machine"]
        c_docs = report_data["counts"]["docs"]
        c_apps = report_data["counts"]["apps"]
        intro = (
            f'Every runtime module ({n_mod} locked areas), every page of the '
            f'<a href="{DOCS_URL}DS_Overview.html">DeepStream 9.1 documentation</a>, and every '
            f"upstream example and Savant sample judged on {esc(m.get('GPU', 'unknown GPU'))} "
            f"(ROCm {esc(m.get('ROCm', '?'))}) at commit "
            f"<code>{esc(m.get('Commit', '?')[:12])}</code>, {esc(m.get('Date', ''))}. "
            "GPU % and CPU % columns show locked per-area line coverage from the ratchet baselines."
        )
        summary_html = f"""    <dl class="pm-sum">
      <div class="st-done"><dt>GPU line coverage</dt><dd><b>{GPU_LINE_SUMMARY}</b> · {gpu_100}/{n_mod} modules at 100% (RX 7900 XT eGPU)</dd></div>
      <div class="st-partial"><dt>CPU line coverage</dt><dd><b>{CPU_LINE_SUMMARY}</b> · {cpu_100}/{n_mod} modules at 100% (container)</dd></div>
      <div class="st-done"><dt>Runtime modules</dt><dd><b>{n_mod}/{n_mod}</b> locked · per-area ratchet</dd></div>
      <div class="st-done"><dt>Documented features</dt><dd><b>{c_docs['pass']}/{c_docs['total']}</b> pass · {pct(c_docs['pass'], c_docs['total'])} ({c_docs['fail']} fail, {c_docs['not proven']} not proven, {c_docs['no test']} no test)</dd></div>
      <div class="apps st-done"><dt>Examples &amp; apps</dt><dd><b>{c_apps['pass']}/{c_apps['total']}</b> pass · {pct(c_apps['pass'], c_apps['total'])} ({c_apps['fail']} fail, {c_apps['not proven']} not proven, {c_apps['no test']} no test)</dd></div>
      <div class="apps"><dt>AMD eGPU peak FPS</dt><dd><b>1,036</b> FPS · YOLOv8s N8/B8 (OCuLink ×4)</dd></div>
    </dl>"""

    all_groups = [*mod_groups, *feat_groups]
    status_counts: dict[str, int] = {}
    bodies: list[str] = []

    for g in all_groups:
        row_html = []
        for r in g["rows"]:
            st_key = r["state"]
            if st_key in state_map:
                k, label, glyph = state_map[st_key]
            else:
                k, label, glyph = STATIC_STATE["tested"]
            status_counts[k] = status_counts.get(k, 0) + 1
            if g["kind"] == "module":
                name_html = f'<a href="{esc(r["source_url"])}"><code>{esc(r["name"])}</code></a>'
            else:
                mods = ", ".join(
                    f'<a href="{esc(source_tree_url(a))}">{esc(short_area(a))}</a>'
                    for a in r["areas"]
                )
                mod_tag = f'<span class="mod">{mods}</span>' if mods else ""
                name_html = f"{esc(r['name'])}{mod_tag}"
            src_html = (
                f'<a href="{esc(r["source_url"])}">{esc(r["source_label"])}</a>'
                if r["source_url"] and g["kind"] != "module"
                else esc(r["source_label"])
            )
            detail_html = (
                f'<span class="ev"><code>{esc(r["detail"])}</code></span>'
                if r["detail"] and g["kind"] != "module"
                else (f'<span class="ev">{esc(r["detail"])}</span>' if r["detail"] else "")
            )
            row_html.append(
                f'<tr data-status="{k}">'
                f'<th scope="row" class="f">{name_html}</th>'
                f'<td class="nv">{src_html}</td>'
                f"{cov_cell(r['areas'], gpu)}"
                f"{cov_cell(r['areas'], cpu)}"
                f'<td class="amd"><span class="st st-{k}"><span aria-hidden="true">{glyph}</span> {label}</span>'
                f"{detail_html}</td></tr>"
            )
        bodies.append(
            f'<tbody data-group="{esc(g["id"])}" data-kind="{esc(g["kind"])}">'
            f'<tr class="grp"><th colspan="5" scope="rowgroup">{esc(g["title"])} '
            f'<span class="n">{len(g["rows"])} · {esc(g["badge"])}</span></th></tr>\n'
            + "\n".join(row_html)
            + "\n</tbody>"
        )

    if out_rows:
        k, label, glyph = OUT
        status_counts[k] = len(out_rows)
        rows = [
            f'<tr data-status="{k}"><th scope="row" class="f">{esc(n)}</th>'
            f'<td class="nv"></td><td class="cov cov-na">—</td><td class="cov cov-na">—</td>'
            f'<td class="amd"><span class="st st-{k}"><span aria-hidden="true">{glyph}</span> {label}</span></td></tr>'
            for n in out_rows
        ]
        bodies.append(
            '<tbody data-group="out" data-kind="out"><tr class="grp"><th colspan="5" scope="rowgroup">'
            f'Out of scope <span class="n">{len(rows)}</span></th></tr>\n'
            + "\n".join(rows)
            + "\n</tbody>"
        )

    chip_defs = [*state_map.values(), OUT]
    chips = "".join(
        f'<button type="button" class="chip st-{k}" aria-pressed="false" data-status="{k}">'
        f'<span aria-hidden="true">{g}</span> {lbl} <span class="n">{status_counts.get(k, 0)}</span></button>'
        for k, lbl, g in chip_defs
    )

    def optgroup(label: str, kind: str) -> str:
        items = [g for g in all_groups if g["kind"] == kind]
        if not items:
            return ""
        opts = "".join(f'<option value="{esc(g["id"])}">{esc(g["title"])}</option>' for g in items)
        return f'<optgroup label="{esc(label)}">{opts}</optgroup>'

    select_html = (
        '<option value="">All sections</option>'
        + optgroup("Runtime modules (68)", "module")
        + optgroup("DeepStream 9.1 features", "docs")
        + optgroup("Examples & apps", "apps")
        + ('<optgroup label="Exceptions"><option value="out">Out of scope</option></optgroup>' if out_rows else "")
    )

    n_docs = sum(len(g["rows"]) for g in feat_groups if g["kind"] == "docs")
    n_apps = sum(len(g["rows"]) for g in feat_groups if g["kind"] == "apps")

    return f"""{START}
<section id="parity" aria-labelledby="parity-h">
  <div class="wrap">
    <p class="stage"><i style="--c:var(--lime)" aria-hidden="true">■</i> Stage 08 · Feature &amp; coverage matrix</p>
    <h2 id="parity-h">Features, modules, and apps — with coverage.</h2>
    <p class="lede">{intro}</p>

{summary_html}

    <div class="pm-tools">
      <label class="pm-search"><span class="sr-only">Filter features, modules, or apps</span>
        <input type="search" id="pm-q" placeholder="Filter: nvinfer, tracker, savant, 100%, deepstream-test3 …" autocomplete="off" spellcheck="false">
        <kbd aria-hidden="true">/</kbd>
      </label>
      <label class="pm-group"><span class="sr-only">Section</span>
        <select id="pm-g">{select_html}</select>
      </label>
      <div class="chips" role="group" aria-label="Filter by status">{chips}</div>
    </div>
    <p class="pm-count" id="pm-count" aria-live="polite">{n_mod} modules · {n_docs} features · {n_apps} examples &amp; apps</p>

    <div class="pm-scroll">
      <table class="pm" id="pm">
        <caption class="sr-only">DeepStream 9.1 features, runtime modules, and upstream examples: GPU/CPU line coverage and test mappings</caption>
        <thead><tr>
          <th scope="col" class="f">Feature / module / app</th>
          <th scope="col" class="nv">Source</th>
          <th scope="col" class="cov" title="Locked RX 7900 XT eGPU line coverage">GPU %</th>
          <th scope="col" class="cov" title="Locked CPU container line coverage">CPU %</th>
          <th scope="col" class="amd">Status &amp; tests</th>
        </tr></thead>
{chr(10).join(bodies)}
      </table>
      <p class="pm-empty" id="pm-empty" hidden>No matching feature, module, or app. Try fewer letters, or clear the filter.</p>
    </div>
  </div>
</section>
{END}"""


def main() -> None:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--report", type=Path, help="JSON from tools/parity/report.py --json")
    args = ap.parse_args()
    report_data = json.loads(args.report.read_text(encoding="utf-8")) if args.report else None
    section = render_section(report_data)
    page = PAGE.read_text(encoding="utf-8")
    i, j = page.index(START), page.index(END) + len(END)
    PAGE.write_text(page[:i] + section + page[j:], encoding="utf-8")
    print(
        f"wrote parity/coverage matrix from {args.report}"
        if args.report
        else "wrote parity/coverage matrix from features.tsv + coverage baselines"
    )
    import link_refs  # link terms in the page

    link_refs.main()


if __name__ == "__main__":
    main()
