# BOUNDARY.md — Component Classification Map

**Audit:** Phase 0 EULA boundary audit · 2026-09-16
**Subject:** `NVIDIA/DeepStream` monorepo @ v9.1.0 (shallow clone, commit of tag v9.1.0), 174 MB source tree
**License posture:** repo `LICENSE` = `CC-BY-4.0 AND Apache-2.0` (source: Apache-2.0); **1312/1376 (95.4%)** source files carry `SPDX-License-Identifier: Apache-2.0`; it is the **only** SPDX identifier in `src/`+`includes/`. The 64 header-less files sampled are vendored third-party (civetweb, OTel generated protos, `half.hpp`) covered by `THIRD_PARTY_LICENSES.txt`.

## Summary verdict

**Fork-and-transplant is fully viable. No hybrid fallback required for v1 scope.** The closed set that intersects v1 is 14 libraries + 3 element families (see CLOSED-SET.md), of which the memory/codec items coincide with the planned backend transplantation (VA-API/DMABUF, HIP) rather than constituting extra work. The genuinely *new* clean-room work is a compact, fully-header-specified set centered on the metadata pair.

## Classification

### GREEN — Apache-2.0 source, no closed-lib edges (fork directly, port CUDA→HIP)

| Component | Open artifact | Notes |
|---|---|---|
| Stream muxer/demuxer | `libnvdsgst_multistream.so` + `src/utils/nvstreammux/` | **Provides the classic `nvstreammux` element name** (DS 9.1); legacy static lib is closed but superseded |
| Inference context & backend glue | `libnvds_infer.so` incl. `nvdsinfer_backend.cpp` | The TensorRT seam is in *open* code — MIGraphX provider slots in-tree |
| nvinfer plugin | `libnvdsgst_infer.so` | Config parser, properties, probes |
| nvinferserver (Triton-style) | `libnvdsgst_inferserver.so`, `libnvds_infer_server.so` | Optional; enable for ORT/Triton protocol users |
| OSD | `libnvds_osd.so` + `src/utils/nvll_osd/` (`cuosd.cpp`) | CUDA renderer source included → HIP translation |
| Message stack | `libnvds_msgconv*.so`, `libnvds_msgbroker.so`, **all** protocol adaptors (kafka/amqp/azure/mqtt/redis) | Complete sources; adaptors link OSS client libs only |
| Custom parsers | `libnvdsinfer_custom_impl_Yolo/lpr/BodyPose3DNet.so`, `libnvds_infercustomparser.so` | YOLO parsers open — high adoption value |
| Preprocess/postprocess | `libnvdsgst_preprocess.so`, `libnvdsgst_postprocess.so` | ROI-adjacent processing |
| Analytics | `libnvds_dsanalytics.so`, `libnvdsgst_dsanalytics.so` | ROI filtering, line/zone crossing |
| Source bins | `libnvdsgst_nvurisrcbin.so`, `nvmultiurisrcbin`, `dynamicsrcbin`, `replay` | Smart-record `libnvdsgst_smartrecord.so` open |
| Meta utils / serialization | `libnvdsgst_metautils.so`, sei/video/audio-metadata serialization | |
| dsexample / videotemplate / videotestsrc / udp / image codec | respective libs | Templates for custom elements; `nvimage` = nvimagedec/nvimageenc |
| Apps | `deepstream-app` (C), sample apps, reference apps, tao_apps | Conformance suite |
| `gst-utils` helpers | `libnvdsgst_customhelper.so`, `libgstnvcustomhelper.so`*, smart-record | *likely open (see caveat) |
| Headers (entire API surface) | `includes/` (nvdsmeta.h, nvbufsurface.h, nvdsinfer.h, nvdstracker.h NvMOT, …) | Apache-2.0 — recompile against these |

### YELLOW — Apache-2.0 source, links closed libs (fork + swap seams at link time)

| Component | Closed edges to replace |
|---|---|
| ~60 plugins/libs above | `nvds_meta`, `nvdsgst_meta`, `nvdsgst_helper` (the metadata/helper trio linked almost everywhere) |
| `libnvds_infer.so` | + `nvbufsurface(+transform)`, `nvds_inferutils`, external **TensorRT** (`-lnvinfer -lnvinfer_plugin`) and CUDA (`-lcudart -lcuda -lcublas`) |
| `libnvdsgst_infer.so` | + `nvdsgst_inferbase`, `nvdsbufferpool` |
| muxer stack | + `nvbufsurface(+transform)` for scaling/format ops at the mux surface |
| `gst-nvtracker` | none at link time — loads `libnvds_nvmultiobjecttracker.so` via `dlopen` (`ll-lib-file`) → open trackers slot in |

### RED — closed, v1-relevant (clean-room — sized in CLEANROOM.md)

`libnvds_meta.so`, `libnvdsgst_meta.so`, `libnvdsgst_helper.so`, `libnvbufsurface.so`+`nvbufsurftransform`+`fdmap`, `libnvdsbufferpool.so`+`nvdsgst_bufferpool.so`, `libnvdsgst_inferbase.so`, `libnvds_inferutils.so`, `libnvds_utils.so`, `libnvds_logger.so`, `libnvds_mem_allocator.so`, `libnvds_yml_parser.so`, `libgstnvvideoconvert.so`, `libgstnvvideo4linux2.so` (+`nvv4l2`/`cuvidv4l2`), `libnvds_nvmultiobjecttracker.so` (replaced, not ported).

### OUT — closed, excluded from v1 compatibility claims

3D/LiDAR/v2x, audio, optical flow, VPI, Triton filter, dewarper core, nmos, ucx/xfer, tiler, blender, frameselector, modelmux, segvisual, infereval, visionencoder, jpeg stack, eglglessink/videosinks, legacy muxer static lib. Also OUT (not closed, but deferred): `service-maker`, DS3D.

### dlopen inventory (runtime-loaded, all expected seams)

`gst-nvtracker/nvtracker_proc.cpp` (tracker .so — by design), `gst-nvdspreprocess` (custom lib), `gst-nvmultiurisrcbin`, `deepstream-app` (config-driven libs), `nvds_msgapi` protocol adaptors (by design), DS3D custom-lib factory.

## Evidence pointers

- Closed-set diff & sizes: `../evidence/full-sdk-libs.txt`, `../evidence/open-built-libs.txt`, CLOSED-SET.md
- License scan: `grep -rh 'SPDX-License-Identifier' src includes | sort | uniq -c` → 1308× `Apache-2.0` (2 comment styles) + 4 typo'd
- Element registration: `src/gst-plugins/gst-nvmultistream2/gstnvstreammux.cpp` (classic name); `nvvideoconvert` referenced-only (9 files) — never registered
- Submodule `deepstream_libraries`: app-level Python/CV bundle depending on CVCUDA/nvImageCodec/PyNvVideoCodec (their own licenses) — OUT of v1

## Residual verifications (require CUDA-host baseline build — Phase 0 item 2)

1. Confirm false-positive suspicions (`libgstnvcustomhelper.so`, `libnvds_service_maker.so`)
2. `ldd` the reference build to catch any statically-hidden closed edges (none expected beyond the above)
3. Negative-build test (repo without `deepstream-binaries` debs) to validate the boundary empirically
