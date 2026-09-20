# DeepStream feature parity

Living roadmap of NVIDIA DeepStream surfaces vs this runtime (mainstream).
Update with `/deepstream-parity`. Sources: [`docs/parity/SOURCES.md`](parity/SOURCES.md). Events: [`docs/parity/CHANGELOG.md`](parity/CHANGELOG.md).

| Stamp | Value |
|---|---|
| NVIDIA baseline | DeepStream **9.1.0** (git tag `v9.1.0`, published 2026-07-14) |
| Docs dump | 2026-09-20T22:12:42Z · `~/.cache/mainstream/deepstream-docs/9.1/` (54 pages, not in git) |
| Mainstream tree | `integration/v0.1` @ `a4827cf` |
| Last scored | 2026-09-21 |

`docs/STATUS.md` stays the A8 one-pager. Scores live here.

## How to read status

| Field | Values |
|---|---|
| Lifecycle | `planned` · `progress` · `done` |
| Completeness | `none` · `partial` · `full` |
| Feasibility | `ok` (omitted) · `near-impossible` |

Compact cell: `progress · partial`. Infeasible rows: `planned · near-impossible` and Notes **must** say why.

**Effort** is a t-shirt size for *remaining* work to `done · full` on this AMD box. Relative complexity only — not calendar time.

| Size | Means |
|---|---|
| **S** | Localized wrap, stub, or alias |
| **M** | One packet, contract already frozen |
| **L** | Several packets / crosses mux–convert–infer |
| **XL** | New stack or a large operator set |
| **—** | Nothing left, or not wrapping (out-v1) |

**AMD** is the portable stand-in (HIP / VA-VCN / MIGraphX / GStreamer / OSS). Same rule as gst wraps: keep the DeepStream name.

**`near-impossible` means there is no GPU-accelerated ~1:1 implementation** of that feature (no HIP/VA/MIGraphX path that does the same work on the GPU). A different backend that *is* GPU ~1:1 is `planned`/`progress`/`done`, not near-impossible. GStreamer element *names* stay in-scope when a portable backend exists (`nvv4l2decoder`→VA, `nvarguscamerasrc`→v4l2src, `nvmultistreamtiler`→HIP compositor).

- `done · partial` = shipped a subset and stopped or still missing behavior.
- **OUT-v1** (section 13) is only NVIDIA *products/tools/removed APIs* we are not wrapping (TAO the product, Graph Composer, RIVA ASR, sample apps). Not “closed .so so skip the element.” DeepStream Libraries Python CV APIs are section 12.
- Empty Evidence is not `done`.
- Do not write “use X instead” on a near-impossible row. If X is GPU ~1:1, the row is not near-impossible.

## 0. Scoreboard

Counted from leaf rows below (excluding empty §14).

| Bucket | Count |
|---|---:|
| `done · full` | 12 |
| `done · partial` | 37 |
| `progress · *` | 15 |
| `planned · none` (in-scope) | 73 |
| `planned · near-impossible` | 0 |
| `out-v1` | 5 |
| **Leaf rows (sections 1–13)** | **142** |

Remaining effort (t-shirt, not calendar time):

| S | M | L | XL | — |
|---:|---:|---:|---:|---:|
| 39 | 44 | 29 | 11 | 19 |

Next in-scope holes (already filed): [#154](https://github.com/grimen/mainstream/issues/154) device-resident HIP · [#155](https://github.com/grimen/mainstream/issues/155) MIGraphX device tensors · [#156](https://github.com/grimen/mainstream/issues/156) VA/DMABUF gst path · [#157](https://github.com/grimen/mainstream/issues/157) VA decode/encode · [#158](https://github.com/grimen/mainstream/issues/158) kafka/redis live roundtrip.

```
PARITY
├── 1. Memory and surfaces
├── 2. Metadata
├── 3. Inference
├── 4. Stream graph
├── 5. Convert / OSD / analytics
├── 6. Codecs
├── 7. Tracking
├── 8. Messaging
├── 9. Apps and bindings
├── 10. REST / IoT / observability
├── 11. Python / Service Maker
├── 12. DeepStream Libraries (CV-CUDA, nvImageCodec, PyNvVideoCodec)
├── 13. OUT-v1 (NVIDIA products / removed APIs / sample-app zoos only)
└── 14. Near-impossible (none under the GPU ~1:1 bar)
```

---

## 1. Memory and surfaces

Contract: frozen `includes/nvbufsurface.h`, `includes/nvbufsurftransform.h`. Seam: `nvbufsurface_va.h`. Matrix: `docs/research/contracts/PORTING-MATRIX.md`.

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `NvBufSurfaceCreate` / `Destroy` / `Allocate` | `done · partial` | M | HIP device + VA/DMABUF (`CUDA_DEVICE` name) | `src/libs/surface/` #42 |
| `NvBufSurfaceCopy` | `progress · partial` | M | `hipMemcpy` D2D/D2H/H2D | `src/libs/surface/` |
| `NvBufSurfaceMap` / `UnMap` / `GetMapParams` | `done · partial` | S | host mmap + HIP import cache | `src/libs/surface/` |
| `NvBufSurfaceFromFd` / `Import` | `done · partial` | S | dmabuf wrap list | `src/libs/fdmap/` #110 #148 |
| fdmap live GBM DMABUF | `done · partial` | S | GBM `/dev/dri/renderD128` | `tests/apps/fdmap_live` #148 |
| VA/DMABUF through mux → convert → nvinfer | `planned · none` | L | VA+HIP zero-copy gst path | #156 |
| `NvBufSurfaceMapCudaBuffer` (HIP ptr) | `done · partial` | S | HIP device pointer | `src/libs/surface/` |
| `NvBufSurfaceSyncForCpu` / `ForDevice` | `done · partial` | S | `hipDeviceSynchronize` | `src/libs/surface/` |
| `NvBufSurfaceSyncGpuL2CacheForDevice` | `done · partial` | — | no-op (AMD L2) | PORTING-MATRIX |
| `NvBufSurfaceMapEglImage` | `planned · none` | M | GBM/EGL + dmabuf import | PORTING-MATRIX |
| `NvBufSurfaceMapNvmmBuffer` | `planned · none` | S | alias `MapCudaBuffer` (HIP/VA) | PORTING-MATRIX |
| `NvBufSurfTransform` (scale/convert) | `done · partial` | M | HIP (not VIC) | `src/libs/surftransform/` #94 |
| `NvBufSurfTransformAsync` + syncobj wait | `done · partial` | S | HIP events | `abi/nvbufsurftransform.sym` |
| `NvBufSurfTransformComposite` | `planned · none` | L | HIP blit (mux compose) | mux PORTING-NOTES |
| `NvBufSurfTransformCompositeBlend` | `planned · none` | L | HIP blend | PORTING-MATRIX |
| Multi-input composite blend | `planned · none` | L | HIP multi-src blit (tiler) | PORTING-MATRIX |
| `NvBufSurfTransformSyncObjFromFile` | `planned · none` | S | stub / skip (debug) | PORTING-MATRIX |
| Gst bufferpool (`gst_nvds_buffer_pool_*`) | `done · partial` | M | gst_helper + HIP/VA pool | `src/libs/gst_helper/` |
| `NvDsMemoryAllocator` | `done · partial` | S | `hipMalloc` / host | `src/libs/mem_allocator/` #96 |
| `nvdsxfer` / `nvdsucx` | `planned · none` | L | HIP peer copy / dmabuf / OSS UCX | DS xfer/ucx plugins |

---

## 2. Metadata

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `libnvds_meta` batch/frame/object/classifier/user | `done · full` | — | CPU clean-room, same ABI | `src/libs/nvds_meta/` #20 |
| `libnvdsgst_meta` GstBuffer attach/extract | `done · full` | — | same | `src/libs/nvdsgst_meta/` #21 |
| gst helper + latency family | `done · partial` | S | same C helpers | `src/libs/gst_helper/` #28 |
| `nvds_log` | `done · full` | — | syslog | `src/libs/nvds_logger/` #98 |
| Analytics metadata (`NvDsAnalyticsFrameMeta`) | `progress · partial` | S | CPU structs | `src/libs/analytics/` #104 |
| Tracker metadata (`NvDsObjectMeta.object_id`) | `done · partial` | S | NvMOT path | `src/libs/gstelements/nvtracker/` |
| `NVDS_PAYLOAD_META` | `done · partial` | S | same payload attach | `src/libs/gstelements/msgconv/` #128 |
| `nvdsmetamux` / metainsert / metaextract | `planned · none` | M | fork open plugins (CPU SEI) | GREEN `gst-nvdsmetamux/` |
| Dewarper metadata | `planned · none` | S | follows HIP/VA dewarp | `includes/` dewarp meta |
| Optical-flow metadata | `planned · none` | S | follows HIP `nvof` | `includes/` OF meta |

---

## 3. Inference

NVIDIA: TensorRT via `nvinfer`, Triton via `nvinferserver`. GPU ~1:1 of the infer job is `nvinfer` on MIGraphX (ONNX, not `.engine`). Custom layers are a separate developer interface (`IPlugin` / PluginFactory in frozen `includes/nvdsinfer_custom_impl.h`) that maps onto HIP/MIGraphX ops once that infer path works.

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `nvinfer` factory + INI/YAML config | `progress · partial` | M | MIGraphX; DLA keys no-op | `src/libs/gstelements/nvinfer/` #72 |
| Dummy engine (no model) | `done · full` | — | no GPU | `tests/apps/nvinfer_e2e` |
| ONNX via MIGraphX (host tensors) | `progress · partial` | M | `libmigraphx_c` host floats | `src/libs/infer/providers/migraphx/` #152 |
| ONNX via MIGraphX (device tensors) | `planned · none` | L | MIGraphX device tensors | #155 |
| NV12 HIP letterbox/scale preproc | `done · partial` | S | HIP letterbox | `nvinfer_preproc_hip.cu` #151 |
| Secondary GIE (`process-mode=2`) | `progress · partial` | M | HIP/CPU crop of `NvDsObjectMeta` | #112 |
| HIP `nvds_roi_gather` RGBA | `done · partial` | M | HIP RGBA; NV12 still CPU | `src/libs/roi_gather/` #100 |
| cluster-mode 0 GroupRectangles | `done · partial` | S | CPU, OpenCV-free | `nvinfer_cluster.c` #149 |
| cluster-mode 1 DBSCAN | `done · partial` | S | CPU `inferutils` | `src/libs/inferutils/` #124 |
| cluster-mode 2 NMS | `done · full` | — | CPU | `nvinfer_cluster.c` |
| cluster-mode 3 ClusterHybrid+NMS | `done · partial` | S | CPU | #124 |
| cluster-mode 4 none | `done · full` | — | CPU | `nvinfer_cluster.c` |
| Custom bbox parsers (YOLO etc.) | `planned · none` | M | same `custom-lib-name` CPU parse | `NvDsInferParseCustomFunc` |
| IPlugin / PluginFactory | `planned · none` | XL | HIP enqueue + MIGraphX custom ops | `includes/nvdsinfer_custom_impl.h` |
| INT8 auto-calibration | `planned · none` | L | MIGraphX quantize (not TRT calibrator) | SPEC §4 |
| `nvinferserver` (Triton) | `planned · none` | XL | Triton/ORT, not TRT GPU backends | ELEMENTS.md |
| `nvdspreprocess` | `planned · none` | L | HIP ROI preproc (GREEN fork) | DS plugin doc |
| `nvdspostprocess` | `planned · none` | L | CPU/HIP parse (GREEN fork) | DS plugin doc |
| ORT + MIGraphX EP | `planned · none` | L | parked; v1 is native `libmigraphx_c` | SPEC §4 |

---

## 4. Stream graph

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `nvstreammux` name + classic props | `progress · partial` | L | host blit now; HIP/VA compose next | `src/libs/gstelements/mux/` #47 |
| New mux `config-file-path` contents | `planned · none` | M | YAML MuxConfigParser | mux PORTING-NOTES |
| Mux HIP/CUDA batch-compose | `planned · none` | L | HIP blit into batch | mux PORTING-NOTES |
| Adaptive batching / sync-inputs NTP | `planned · none` | M | CPU clocks / NTP | mux PORTING-NOTES |
| Audio mux | `planned · none` | M | GStreamer audio pads | fork `gstnvstreammux_audio.cpp` |
| `nvstreamdemux` | `progress · partial` | M | pad_index split; dynamic pads later | `gstnvstreamdemux.c` |
| `nvurisrcbin` | `planned · none` | L | decodebin + `nvv4l2decoder` wrap | ELEMENTS.md |
| `nvmultiurisrcbin` + REST | `planned · none` | XL | urisrcbin + REST server | DS plugin doc |
| `nvdynamicsrcbin` | `planned · none` | L | programmatic add/remove sources | DS 9.x preview |
| `nvvideotestsrc` (NVMM patterns) | `planned · none` | M | `videotestsrc` + HIP patterns | DS plugin doc |
| `nvreplay` | `planned · none` | M | filesrc loop | ELEMENTS.md |
| Smart record (`gst-nvdssr`) | `planned · none` | L | GREEN CPU + mux | BOUNDARY GREEN |
| `nvdsframeselector` | `planned · none` | S | identity + interval | CLOSED-SET name |
| `nvdsmodelmux` | `planned · none` | M | metadata join | CLOSED-SET name |
| `nvunixfdsrc` / `nvunixfdsink` | `planned · none` | M | memfd / dmabuf | DS unixfd plugin |
| `nvdsudpsrc` / `nvdsudpsink` | `planned · none` | S | `udpsrc`/`udpsink` (Rivermax no-op) | GREEN `gst-nvdsudp/` |

---

## 5. Convert / OSD / analytics

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `nvvideoconvert` factory + DS 9.1 props | `progress · partial` | L | HIP → VA VPP → host | `src/libs/gstelements/videoconvert/` #43 |
| HIP RGBA ↔ NV12, NV12↔NV12, scale | `done · partial` | S | HIP convert (still H2D/D2H) | `convert_hip.cu` #108 |
| HIP I420 / BGRx / RGB / BGR / GRAY8 / flip 1–7 | `done · partial` | S | HIP convert | #137 #139 #147 |
| HIP scratch reuse (no malloc per frame) | `done · partial` | — | HIP grow-only pool | #153 |
| Device-resident frames (no per-frame H2D/D2H) | `planned · none` | L | HIP surfaces stay on GPU | #154 |
| UYVY (8-bit 4:2:2) | `planned · none` | S | HIP convert | DS 9.0 notes |
| `nvdsosd` CPU bbox/text | `done · partial` | S | Cairo/CPU | `src/libs/gstelements/osd/` #45 |
| `nvdsosd` HIP bbox `process-mode=1` | `done · partial` | M | HIP bbox, gfx1100/1103 | `osd_gpu.cpp` #90 |
| GPU text / glyph atlas | `planned · none` | L | HIP glyphs | SPEC § OSD |
| `nveglglessink` factory (host fallback) | `done · partial` | S | wayland / glimagesink / fakesink | `src/libs/gstelements/eglsink/` |
| `nvdsanalytics` ROI / overcrowding | `progress · partial` | M | CPU geometry (HIP later) | `src/libs/analytics/` #104 |
| `nvdsanalytics` line-crossing / direction | `progress · partial` | M | CPU | `nvds_analytics.cpp` |
| `nvdewarper` element | `planned · none` | S | open gst wrap | BOUNDARY |
| `nvdewarper` core | `planned · none` | L | HIP/VA remap kernel | CLOSED-SET |
| `nvmultistreamtiler` | `planned · none` | L | HIP/VA grid compositor | apps use this name |
| `nvblender` | `planned · none` | M | HIP blend / `compositor` | CLOSED-SET name |
| `nvsegvisual` | `planned · none` | M | HIP/OSD mask overlay | DS plugin doc |
| `nvof` / `nvofvisual` | `planned · none` | XL | HIP DIS/Farneback/RAFT | videotemplate OF |
| `nv3dsink` | `planned · none` | S | same bin as `nveglglessink` | apps pick vs eglsink |
| `nvdsvideotemplate` / `dsexample` | `planned · none` | M | GREEN custom-lib; VPI → OpenCV/HIP | GREEN in-tree |
| DS3D `nvds3dfilter` / bridge / mixer | `planned · none` | XL | HIP/CPU point cloud | open yaml plugins |

---

## 6. Codecs

NVIDIA path is NVDEC/NVENC behind `nvv4l2*`. We keep the names; backends are VA / libav / x264.

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `nvv4l2decoder` factory + DS props | `progress · partial` | L | VA/VCN → avdec → dummy | `src/libs/gstelements/v4l2dec/` #70 |
| VA decode as default gst path | `planned · none` | L | VCN/VA zero-copy | #157 |
| `nvv4l2h264enc` / `h265enc` / `h26xenc` | `progress · partial` | L | VA encode → x264/x265 → dummy | `src/libs/gstelements/v4l2enc/` #48 |
| `nvjpegdec` / `nvjpegenc` | `planned · none` | M | `vajpegdec` / host jpeg | DS plugin doc |
| `nvimagedec` / `nvimageenc` | `planned · none` | M | GREEN; VA/CPU | BOUNDARY GREEN |
| `nvarguscamerasrc` | `planned · none` | M | `v4l2src` / libcamera | `nvds_parse_nvarguscamerasrc` |

---

## 7. Tracking

NvMOT ABI is open. `libnvds_nvmultiobjecttracker.so` (NvDCF) is closed and replaced, not ported.

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `nvtracker` element (`ll-lib-file`) | `done · partial` | S | NvMOT `ll-lib-file` | `src/libs/gstelements/nvtracker/` #78 |
| NvMOT ABI | `done · full` | — | frozen header | `includes/nvdstracker.h` #25 |
| IOU tracker | `done · full` | — | CPU IOU | `src/libs/tracker/iou/` |
| SORT | `done · full` | — | CPU SORT | `src/libs/tracker/sort/` #44 |
| ByteTrack | `done · full` | — | CPU ByteTrack (MIT) | `src/libs/tracker/bytetrack/` #44 |
| NvDCF | `planned · none` | XL | HIP visual tracker behind NvMOT | SPEC §5 CLOSED-SET |
| NvDeepSORT ReID | `planned · none` | L | MIGraphX ReID + SORT | DS tracker doc |
| MaskTracker | `planned · none` | XL | MIGraphX seg + HIP track | DS 9.0 notes |
| Sub-batching / REST config reload | `planned · none` | M | CPU + REST | DS tracker doc |

---

## 8. Messaging

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `nvmsgconv` element | `done · partial` | M | richer JSON (CPU) | `src/libs/gstelements/msgconv/` #114 |
| DeepStream protobuf / json-glib schemas | `planned · none` | M | protobuf-c / json-glib | DS msgconv doc |
| `nvmsgbroker` mem: / file: | `done · full` | — | in-process / file | `src/libs/nvmsgbroker/` #116 |
| kafka:// adapter (compile) | `done · partial` | S | librdkafka | `msgapi_kafka.c` #116 |
| redis:// adapter (compile) | `done · partial` | S | hiredis | `msgapi_redis.c` |
| kafka/redis live roundtrip | `progress · none` | M | local Kafka/Redis | #146 #158 |
| AMQP adapter | `planned · none` | M | librabbitmq | DS msgbroker doc |
| MQTT adapter | `planned · none` | M | libmosquitto | DS msgbroker doc |
| Azure IoT adapter | `planned · none` | M | OSS Azure SDK | DS msgbroker doc |
| dummy-payload live EOS | `done · full` | — | dummy sink | `tests/apps/nvmsg_live` #118 |
| pipeline-live (mux → infer → osd → msgconv → broker) | `done · partial` | S | same pipeline, test dir | `tests/apps/pipeline_live` #126 |

---

## 9. Apps and bindings

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `deepstream-test1` dummy EOS | `done · partial` | S | unmodified app.c | `tests/apps/sample_test1` #136 |
| `deepstream-test1` YOLO objects>0 | `done · partial` | S | MIGraphX YOLO on 7900 XT | #152 |
| test1 via yaml parser | `done · partial` | S | same pipeline via yaml | `tests/apps/test1_yml` #122 |
| `deepstream-test2` (PGIE+tracker+SGIE) | `done · partial` | M | unmodified app.c later | `tests/apps/test2_e2e` #86 |
| `deepstream-test3` multi-URI | `planned · none` | M | after `nvurisrcbin` | DS sample apps |
| `deepstream-test4` IoT | `progress · partial` | M | pipeline-live shape | pipeline-live |
| `deepstream-test5` / `deepstream-app` | `planned · none` | XL | full config app | SPEC §2.3 |
| `NvDsYamlParser` | `done · partial` | M | YAML → GObject | `src/libs/yml_parser/` #92 |
| nvinfer e2e encode | `done · partial` | S | x264/VA encode | `tests/apps/nvinfer_e2e` |
| T4 NVIDIA golden corpus | `planned · none` | XL | not this GPU; NVIDIA host | #7 |

---

## 10. REST / IoT / observability

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `nvds_rest_server` `/api/v1` | `planned · none` | L | fork civetweb server | DS_RestServer.html |
| REST: stream add/remove | `planned · none` | M | same server | DS_RestServer.html |
| REST: nvinfer/tracker/analytics reload | `planned · none` | M | same server | DS 9.0 notes |
| OpenTelemetry exporters | `planned · none` | M | OSS OTel | DS 9.0 notes |
| Prometheus exporters | `planned · none` | S | OSS Prometheus | DS 9.0 notes |
| Kafka bidirectional / SASL / TLS | `planned · none` | M | librdkafka | DS_IoT.html |
| NMOS (`NvDsNmos`) | `planned · none` | L | OSS AMWA NMOS | libs/nvdsnmos |

---

## 11. Python / Service Maker

| Feature | Status | Effort | AMD | Evidence |
|---|---|---|---|---|
| `pyds_lite` ctypes + shim | `progress · partial` | L | more ctypes on same ABI | `src/bindings/pyds_lite/` #26 |
| `pyds_lite` live probe | `done · partial` | S | probe NvDsBatchMeta | `tests/apps/pyds_lite_live` #106 |
| Official `pyds` | `planned · none` | M | deprecated; shim or skip | DS 9.1 notes |
| pyservicemaker C++/Python | `planned · none` | XL | GREEN C++/Python SDK | BOUNDARY deferred |

---

## 12. DeepStream Libraries (Python CV)

NVIDIA’s **DeepStream Libraries** (DS 9.1 → wheel `deepstream_libraries-1.4`) is a **pip meta-installer**, not a GStreamer plugin. It pins three standalone Python/C++ modules to one CUDA/driver/TensorRT combo. We do **not** ship that wheel (CUDA 13.2 / driver 595 / TRT 10.16). We map each **module API** the same way as gst names.

Pinned by NVIDIA for DS 9.1: [CV-CUDA v0.16.0](https://github.com/CVCUDA/CV-CUDA/releases/tag/v0.16.0) · [nvImageCodec v0.8.0](https://github.com/NVIDIA/nvImageCodec/releases/tag/v0.8.0) · [PyNvVideoCodec 2.1](https://pypi.org/project/PyNvVideoCodec/2.1/) · docs [DS_Libraries](https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_Libraries.html) · samples [NVIDIA-AI-IOT/deepstream_libraries](https://github.com/NVIDIA-AI-IOT/deepstream_libraries).

Do not `git submodule update` `deepstream_libraries/` into the runtime (`docs/legal/COMPLIANCE-AUDIT.md`). Source of truth for licenses is each module’s GitHub `LICENSE`, not the CUDA wheel.

| Module | Status | Effort | AMD | License | NVIDIA path |
|---|---|---|---|---|---|
| Meta-wheel `deepstream_libraries-1.4` | `planned · none` | S | own packages, same import names (do not install CUDA pin) | the three below | CUDA 13.2 / TRT 10.16 installer |
| **CV-CUDA** (`import cvcuda`) | `planned · none` | XL | HIP `cvcuda.*` (resize, cvtColor, warp, normalize, crop, composite, blur, …) | Apache-2.0 | CUDA kernels |
| **nvImageCodec** (`from nvidia import nvimgcodec`) | `planned · none` | L | turbojpeg / libtiff / OpenCV / VA JPEG (not CUDA nvJPEG extras) | Apache-2.0 | nvJPEG / nvJPEG2k / nvTIFF CUDA |
| **PyNvVideoCodec** | `planned · none` | L | VCN/VA / PyAV (same job as `nvv4l2*`) | MIT wrapper | Video Codec SDK (NVDEC/NVENC) |

nvJPEG / nvJPEG2000 / nvTIFF **libraries** (optional extras of nvImageCodec) are CUDA GPU codecs, not the Apache framework. Treat like NVDEC: wrap the *job* (JPEG/TIFF in/out on GPU or CPU), do not load those extras on AMD.

Sample apps in the GitHub repo (classification, detection, segmentation, resize-image, decode/encode/transcode-video) are tutorials, not gst contracts — not OUT-v1; they fall out of `cvcuda` + `nvimgcodec` + PyNvVideoCodec once those shims exist.

---

## 13. OUT-v1 (not wrapping)

Only NVIDIA products, removed APIs, or sample-app zoos — not gst element names that have a portable backend. Element wraps live in sections 1–11.

| Feature | Status | Effort | AMD | Why not a wrap |
|---|---|---|---|---|
| Graph Composer / GFX | `out-v1` | — | n/a | Deprecated NVIDIA GUI. Not a runtime element. |
| Sparse4D / V2X / BEVFusion **apps** | `out-v1` | — | n/a | Sample apps. DS3D *elements* are planned in §5. |
| Audio ASR / TTS plugins | `out-v1` | — | n/a | DS API **removed**; NVIDIA points at RIVA. |
| Inference Builder / vLLM Cosmos **plugin app** | `out-v1` | — | n/a | NVIDIA reference microservice. |
| TAO 6.0 sample zoo as a product | `out-v1` | — | n/a | Models enter as ONNX on `nvinfer`. |

---

## 14. Near-impossible (no GPU ~1:1)

Empty. NVIDIA file formats and closed blobs of a feature that already has a GPU ~1:1 (ONNX+MIGraphX for infer, VCN for decode, HIP for trackers) are notes on that feature, not their own row.

---

## Update

```bash
.grok/skills/deepstream-parity/scripts/dump-deepstream-docs.sh --version 9.1 --tag v9.1.0
# then rescore this file; see .grok/skills/deepstream-parity/SKILL.md
```

Do not vendor NVIDIA HTML into git. Do not dump EULA binaries.
