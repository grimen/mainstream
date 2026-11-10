#!/usr/bin/env python3
"""Link parity-table feature names to NVIDIA's official DeepStream 9.1 docs.

mainstream targets DeepStream 9.1, so links go to NVIDIA's archived 9.1 docs
(the live docs site now defaults to 9.2):
  - API calls, types and macros -> the 9.1 SDK API reference (Doxygen), one anchor each
  - GStreamer elements           -> the 9.1 plugin guide page
  - apps and plain features      -> the most specific 9.1 guide page, else the section's page

    python3 site/nvidia_docs.py --fetch   # refresh site/nvidia_api.json from NVIDIA (network)

build_parity.py calls feature_html() for every row and works offline from the
saved JSON. Names that are mainstream's own (e.g. nvds_roi_gather, pyds_lite)
are never linked as if NVIDIA documented them.
Standard library only.
"""
from __future__ import annotations

import html
import json
import re
import sys
import urllib.request
from pathlib import Path

SITE = Path(__file__).resolve().parent
sys.path.insert(0, str(SITE))
DATA = SITE / "nvidia_api.json"
PARITY = SITE.parent / "docs" / "PARITY.md"
BASE = "https://archive.docs.nvidia.com/metropolis/deepstream/9.1/"
API = BASE + "sdk-api/"
GUIDE = BASE + "text/"


def page(name: str) -> str:
    return f"{GUIDE}{name}.html"


# GStreamer element (or library) name -> 9.1 guide page
ELEMENTS = {
    "nvinfer": "DS_plugin_gst-nvinfer", "nvinferserver": "DS_plugin_gst-nvinferserver",
    "nvdspreprocess": "DS_plugin_gst-nvdspreprocess", "nvdspostprocess": "DS_plugin_gst-nvdspostprocess",
    "nvstreammux": "DS_plugin_gst-nvstreammux", "nvstreamdemux": "DS_plugin_gst-nvstreamdemux",
    "nvurisrcbin": "DS_plugin_gst-nvurisrcbin", "nvmultiurisrcbin": "DS_plugin_gst-nvmultiurisrcbin",
    "nvdynamicsrcbin": "DS_plugin_gst-nvdsdynamicsrcbin", "nvvideotestsrc": "DS_plugin_gst-nvvideotestsrc",
    "nvreplay": "DS_plugin_gst-nvreplay", "nvunixfdsrc": "DS_plugin_gst-nvunixfd", "nvunixfdsink": "DS_plugin_gst-nvunixfd",
    "nvdsudpsrc": "DS_plugin_gst-nvdsudpsrc", "nvdsudpsink": "DS_plugin_gst-nvdsudpsink",
    "nvdsxfer": "DS_plugin_gst-nvdsxfer", "nvdsucx": "DS_plugin_gst-nvdsucx",
    "nvvideoconvert": "DS_plugin_gst-nvvideoconvert", "nvdsosd": "DS_plugin_gst-nvdsosd",
    "nvdsanalytics": "DS_plugin_gst-nvdsanalytics", "nvdewarper": "DS_plugin_gst-nvdewarper",
    "nvmultistreamtiler": "DS_plugin_gst-nvmultistreamtiler", "nvsegvisual": "DS_plugin_gst-nvsegvisual",
    "nvof": "DS_plugin_gst-nvof", "nvofvisual": "DS_plugin_gst-nvofvisual",
    "nvdsvideotemplate": "DS_plugin_gst-nvdsvideotemplate", "dsexample": "DS_sample_custom_gstream",
    "nvds3dfilter": "DS_plugin_gst-nvds3dfilter", "nvds3dbridge": "DS_plugin_gst-nvds3dbridge", "nvds3dmixer": "DS_plugin_gst-nvds3dmixer",
    "nvv4l2decoder": "DS_plugin_gst-nvvideo4linux2", "nvv4l2h264enc": "DS_plugin_gst-nvvideo4linux2",
    "h265enc": "DS_plugin_gst-nvvideo4linux2", "h26xenc": "DS_plugin_gst-nvvideo4linux2",
    "nvjpegdec": "DS_plugin_gst-nvjpegdec", "nvjpegenc": "DS_plugin_gst-nvjpegenc",
    "nvimagedec": "DS_plugin_gst-nvimagedec", "nvimageenc": "DS_plugin_gst-nvimageenc",
    "nvtracker": "DS_plugin_gst-nvtracker", "ll-lib-file": "DS_plugin_gst-nvtracker",
    "nvmsgconv": "DS_plugin_gst-nvmsgconv", "nvmsgbroker": "DS_plugin_gst-nvmsgbroker",
    "nvdsmetamux": "DS_plugin_gst-nvdsmetamux",
    "libnvds_meta": "DS_plugin_metadata", "libnvdsgst_meta": "DS_plugin_metadata",
    "process-mode=2": "DS_plugin_gst-nvinfer", "config-file-path": "DS_plugin_gst-nvstreammux2",
    "gst-nvdssr": "DS_Smart_video", "nvds_rest_server": "DS_RestServer", "NvDsNmos": "DS_library_nvdsnmos",
    "deepstream-app": "DS_ref_app_deepstream", "deepstream-test5": "DS_ref_app_test5",
    "deepstream-nmos": "DS_ref_app_nmos", "deepstream-server": "DS_RestServer",
    "deepstream-can-orientation-app": "DS_Can_Orientation", "deepstream-3d-action-recognition": "DS_3D_Action",
    "deepstream-lidar-inference-app": "DS_3D_Lidar_Inference", "deepstream-tracker-3d-multi-view": "DS_MV3DT",
    "deepstream_python_apps": "DS_Python_Sample_Apps", "pyds": "DS_Python_Sample_Apps",
    "reference_apps": "DS_ref_app_github", "deepstream_libraries-1.4": "DS_Libraries",
    # elements without their own 9.1 page: NVIDIA's plugin overview
    "nvinferaudio": "DS_plugin_Intro", "nvdsframeselector": "DS_plugin_Intro", "nvdsmodelmux": "DS_plugin_Intro",
    "nvblender": "DS_plugin_Intro", "nv3dsink": "DS_plugin_Intro", "nveglglessink": "DS_plugin_Intro",
    "nvarguscamerasrc": "DS_plugin_Intro", "libnvds_batch_jpegenc": "DS_plugin_Intro",
}
# Names that link to an API module (group page) rather than a single symbol
MODULES = {
    "NvMOT": "group__ee__NvMOTracker.html", "nvds_obj_enc_*": "group__ee__object__encoder.html",
    "NvDsYamlParser": "group__yamlparser__api.html",
}
# Names linking outside the docs site (NVIDIA's own repositories)
EXTERNAL = {
    "yolo_deepstream": "https://github.com/NVIDIA-AI-IOT/yolo_deepstream",
    "deepstream_yolo": "https://github.com/NVIDIA-AI-IOT/yolo_deepstream",
}
# Keyword rules for rows with no linkable token: (regex on the plain name, guide page)
KEYWORDS = [
    (r"^NvMOT ABI", None),  # handled via MODULES below
    (r"^deepstream[-_]|^test1 |^runtime_source|NVLink|^anomaly", "DS_C_Sample_Apps"),
    (r"IOU|SORT|ByteTrack|NvDCF|DeepSORT|MaskTracker|Sub-batching", "DS_plugin_gst-nvtracker"),
    (r"Inference Builder", "DS_Inference_Builder"),
    (r"bidirectional|SASL|TLS", "DS_IoT"),
    (r"Service Maker C\+\+", "DS_service_maker_cpp"), (r"Service Maker Python", "DS_service_maker_python"),
    (r"Service Maker|pyservicemaker", "DS_service_maker_intro"),
    (r"^TAO", "DS_TAO_integration"), (r"^Triton", "DS_plugin_gst-nvinferserver"),
    (r"RealSense", "DS_3D_Depth_Camera"), (r"lidar sensor-fusion", "DS_3D_MultiModal_Lidar_Sensor_Fusion"),
    (r"Sparse4D|V2X|BEVFusion", "DS_3D_MultiModal_Lidar_Camera_BEVFusion"),
    (r"vLLM", "DS_ref_app_vllm_plugin"),
    (r"OpenTelemetry|Prometheus", "DS_OpenTelemetry"), (r"REST", "DS_RestServer"),
    (r"Kafka|redis|AMQP|MQTT|Azure|adapter|protobuf|schemas|payload|broker", "DS_plugin_gst-nvmsgbroker"),
    (r"Smart record", "DS_Smart_video"), (r"NTP", "DS_NTP_Timestamp"),
    (r"IPlugin|PluginFactory|Custom bbox|custom model", "DS_using_custom_model"),
    (r"cluster-mode|INT8|GIE|engine|ONNX|preproc", "DS_plugin_gst-nvinfer"),
    (r"CV-CUDA|nvImageCodec|PyNvVideoCodec", "DS_Libraries"),
    (r"[Mm]etadata", "DS_plugin_metadata"), (r"[Mm]ux", "DS_plugin_gst-nvstreammux"),
    (r"OSD|text|glyph", "DS_plugin_gst-nvdsosd"), (r"decode|VA ", "DS_plugin_gst-nvvideo4linux2"),
]
# Section fallback: the section's main NVIDIA page (None = out of scope, no link)
SECTION = {
    "1": API + "group__ds__nvbuf__api.html", "2": page("DS_plugin_metadata"), "3": page("DS_plugin_gst-nvinfer"),
    "4": page("DS_plugin_gst-nvstreammux"), "5": page("DS_plugin_gst-nvvideoconvert"),
    "6": page("DS_plugin_gst-nvvideo4linux2"), "7": page("DS_plugin_gst-nvtracker"),
    "8": page("DS_plugin_gst-nvmsgbroker"), "9": page("DS_C_Sample_Apps"), "apps": page("DS_C_Sample_Apps"),
    "10": page("DS_RestServer"), "11": page("DS_Python_Sample_Apps"), "12": page("DS_Libraries"), "13": None,
}
# Names that are mainstream's own, not NVIDIA's: never linked to NVIDIA docs
OURS = {"nvds_roi_gather", "pyds_lite"}
# Rows describing mainstream's own work, with no NVIDIA counterpart page: no link
OURS_ROWS = (r"golden corpus", r"^ORT \+ MIGraphX")

# ---------------------------------------------------------------- data
_DATA: dict | None = None


def data() -> dict:
    global _DATA
    if _DATA is None:
        _DATA = json.loads(DATA.read_text(encoding="utf-8")) if DATA.exists() else {"symbols": {}, "modules": {}}
    return _DATA


USED: set[str] = set()  # symbols resolved during this run (fetch() saves exactly these)


def sym_url(name: str) -> str | None:
    rel = data()["symbols"].get(name)
    if rel:
        USED.add(name)
    return API + rel if rel else None


def resolve_token(tok: str, prev: str | None) -> tuple[str | None, str]:
    """Return (url, full symbol name) for one code token from a feature name."""
    t = tok.strip()
    if t in OURS:
        return None, t
    if t in ELEMENTS:
        return page(ELEMENTS[t]), t
    if t in MODULES:
        return API + MODULES[t], t
    if t in EXTERNAL:
        return EXTERNAL[t], t
    base = re.sub(r"\.\w+$", "", t)          # NvDsObjectMeta.object_id -> NvDsObjectMeta
    if sym_url(base):
        return sym_url(base), base
    if t.endswith("*"):                       # gst_nvds_buffer_pool_* -> first symbol of that family
        fam = sorted(k for k in data()["symbols"] if k.startswith(t[:-1]))
        if fam:
            return sym_url(fam[0]), fam[0]
    if prev:                                  # UnMap after NvBufSurfaceMap -> NvBufSurfaceUnMap
        for k in range(len(prev), 3, -1):
            cand = prev[:k] + t
            if sym_url(cand):
                return sym_url(cand), cand
    return None, t


def feature_html(name_md: str, section: str, inline) -> str:
    """Render a feature name (Markdown) with NVIDIA doc links. `inline` renders plain Markdown."""
    linked, prev = 0, None
    out = []
    for i, part in enumerate(re.split(r"(`[^`]*`)", name_md)):
        if i % 2 == 0:  # plain text between code spans: keep its surrounding spaces
            lead, trail = part[:len(part) - len(part.lstrip())], part[len(part.rstrip()):]
            out.append(lead + inline(part) + trail if part.strip() else part)
            continue
        tok = part[1:-1]
        url, full = resolve_token(tok, prev)
        if sym_url(full):
            prev = full
        code = f"<code>{html.escape(tok)}</code>"
        if url:
            linked += 1
            title = f' title="NVIDIA docs: {html.escape(full)}"' if full != tok else ""
            out.append(f'<a class="nvdoc" href="{url}"{title}>{code}</a>')
        else:
            out.append(code)
    body = "".join(out).strip()
    if linked:
        return body
    plain = re.sub(r"[`*]", "", name_md)
    if any(o in plain for o in OURS) or any(re.search(rx, plain) for rx in OURS_ROWS):
        return body
    if plain.startswith("NvMOT ABI"):
        url = API + MODULES["NvMOT"]
    else:
        url = next((page(p) for rx, p in KEYWORDS if p and re.search(rx, plain)), None) or SECTION.get(section)
    if not url:
        return body
    return f'<a class="nvdoc" href="{url}">{body}</a>'


# ---------------------------------------------------------------- fetch
def _get(url: str) -> str | None:
    req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0 (mainstream docs link builder)"})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.read().decode("utf-8", "replace")
    except Exception:
        return None


def fetch() -> None:
    """Rebuild nvidia_api.json: only symbols PARITY.md can refer to, as paths relative to the API root."""
    def rank(href: str) -> tuple:
        return (not href.startswith("struct"), not href.startswith("group__"),
                "ds3d" in href, "includes" not in href, bool(re.match(r"\d+_8", href)), len(href))

    cands: dict[str, list[str]] = {}
    pages = ["annotated.html"] + [f"globals_{k}{s}.html" for k in ("func", "type", "enum", "eval", "defs")
                                  for s in [""] + [f"_{c}" for c in "abcdefghijklmnopqrstuvwxyz"]]
    for p in pages:
        s = _get(API + p)
        if not s:
            continue
        if p == "annotated.html":
            for href, name in re.findall(r'<a class="el" href="([^"]+)"[^>]*>([^<]+)</a>', s):
                cands.setdefault(html.unescape(name).strip(), []).append(href)
            continue
        for li in re.findall(r"<li>(.*?)</li>", s, re.S):
            m = re.match(r"\s*([A-Za-z_]\w*)", html.unescape(re.sub(r"<[^>]+>", "", li)))
            if m:
                cands.setdefault(m.group(1), []).extend(h for h in re.findall(r'href="([^"]+)"', li) if not h.startswith("http"))
    full = {n: sorted(h, key=rank)[0] for n, h in cands.items() if h}
    # Resolve every parity feature name against the full index; keep only what is used.
    global _DATA
    _DATA = {"symbols": full}
    import build_parity
    groups, _ = build_parity.parse(PARITY.read_text(encoding="utf-8"))
    USED.clear()
    for g in groups:
        for r in g["rows"]:
            feature_html(r["name"], g["key"], lambda t: t)
    symbols = {n: full[n] for n in sorted(USED)}
    DATA.write_text(json.dumps({"source": API, "symbols": symbols}, indent=0) + "\n", encoding="utf-8")
    print(f"index has {len(full)} symbols; wrote the {len(symbols)} that parity rows use to {DATA.name}")


if __name__ == "__main__":
    if "--fetch" in sys.argv:
        fetch()
    else:
        print(__doc__)
