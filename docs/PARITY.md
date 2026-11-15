# DeepStream feature parity

Living roadmap of NVIDIA DeepStream surfaces vs this runtime (mainstream).
Update with `/deepstream-parity`. Sources: [`docs/parity/SOURCES.md`](parity/SOURCES.md). Events: [`docs/parity/CHANGELOG.md`](parity/CHANGELOG.md).
GitHub epics/stories: [`docs/parity/ISSUES.md`](parity/ISSUES.md) (#169–#180 epics). Issue **Priority** is P0–P3 on that map (pipeline-unblock class, not RICE); not a leaf column here.

| Stamp | Value |
|---|---|
| NVIDIA baseline | DeepStream **9.1.0** (git tag `v9.1.0`, published 2026-07-14). The same tag also hosts develop-only 9.1.1 packages. Public release notes still have no 9.1.1 feature list. |
| Docs dump | 2026-10-05T21:14:29Z · `~/.cache/mainstream/deepstream-docs/9.1/` (54 pages, not in git) |
| Mainstream tree | scored at `4f6271da`, which is on `main`. Not rescored after #783, #784, or #785. |
| Last scored | 2026-10-05 |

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

**Box** — can this PC do it (CPU + AMD GPU only; no NVIDIA card). Local OSS daemons (Kafka/Redis) still count as this box.

| Box | Means |
|---|---|
| **cpu** | Host CPU is enough |
| **gpu** | Needs the AMD GPU (HIP / VA-VCN / MIGraphX) |
| **n** | Not this box (NVIDIA host, or we are not wrapping it) |

**`near-impossible` means there is no GPU-accelerated ~1:1 implementation** of that feature (no HIP/VA/MIGraphX path that does the same work on the GPU). A different backend that *is* GPU ~1:1 is `planned`/`progress`/`done`, not near-impossible. GStreamer element *names* stay in-scope when a portable backend exists (`nvv4l2decoder`→VA, `nvarguscamerasrc`→v4l2src, `nvmultistreamtiler`→HIP compositor).

- `done · partial` = a portable subset shipped. Remaining work to `done · full` stays on the row. This pass does not file new stories and does not reopen closed ones.
- **OUT-v1** (section 13) is only NVIDIA *products/tools/removed APIs* we are not wrapping (TAO the product, Graph Composer, RIVA ASR, sample-app zoos). Official sample apps that run here are §9. Not “closed .so so skip the element.” DeepStream Libraries Python CV APIs are section 12. `done · full` means the documented behavior runs here on HIP / VA-VCN / MIGraphX / GStreamer / OSS. A named subset that leaves documented operators or codecs out is `done · partial`. TensorRT `.engine` files, NVDEC silicon, and CUDA nvJPEG extras are notes when that same job runs.
- Empty Evidence is not `done`.
- Do not write “use X instead” on a near-impossible row. If X is GPU ~1:1, the row is not near-impossible.

## 0. Scoreboard

Counted from leaf rows below (excluding empty §14).

| Bucket | Count |
|---|---:|
| `done · full` | 122 |
| `done · partial` | 11 |
| `progress · *` | 6 |
| `planned · none` (in-scope) | 1 |
| `planned · near-impossible` | 0 |
| `out-v1` | 5 |
| **Leaf rows (sections 1–13)** | **145** |

Remaining effort on element leaves (t-shirt, not calendar time):

| S | M | L | XL | — |
|---:|---:|---:|---:|---:|
| 11 | 3 | 2 | 2 | 127 |

This box (CPU + AMD only):

| cpu | gpu | n |
|---:|---:|---:|
| 70 | 69 | 6 |

`n` is T4 goldens plus the five out-v1 products. Everything else is this PC.

Basis of this score: the DeepStream 9.1 plugin HTML in the docs cache, frozen `includes/`, Apache `src/gst-plugins`, and `src/libs`. Closed issues were not the score. An earlier same-day pass had marked 138 leaves `done · full` from those closures; this pass corrects that.

`done · partial` (element gaps, closed stories not reopened): `NvBufSurfaceGetDeviceInfo`; old-mux Gst properties; new-mux FPS keys parsed and unused; `square-seq-grid`; `nvv4l2decoder` SEI / full-frame / frame-type; NvDCF bbox unclipping and re-association; `nvmsgbroker` `comp-id` / `new-api` / `sleep-time`; DS3D custom libs; `nvinferserver` Triton RPC; CV-CUDA operators outside `OPERATOR_CENSUS.md`; PyNvVideoCodec beyond H.264 host frames.

`progress · partial` on the counted leaves: test1 (dummy and YOLO), test2, test3, and test4 still link a CUDA or TensorRT stub ([#758](https://github.com/grimen/mainstream/issues/758)). test5 / `deepstream-app` runs `mainstream_app` ([#757](https://github.com/grimen/mainstream/issues/757)).

The only in-scope element leaf still `planned` is [#7](https://github.com/grimen/mainstream/issues/7) T4 goldens (Box=n, no NVIDIA GPU on this PC). Process still open: [#55](https://github.com/grimen/mainstream/issues/55). #9 and #33 are closed. Grouped remainders #286–#297 stay closed. #300–#390 and #279–#283 / #534 stay closed.

App acceptance (epic [#427](https://github.com/grimen/mainstream/issues/427)) is the table under §9. It is not part of the 145 element leaves. 41 ctests reached EOS. None of those runs is an unmodified stock build. Python samples are the same bar and come after the C apps.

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

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `NvBufSurfaceCreate` / `Destroy` / `Allocate` | `done · full` | — | gpu | HIP device + VA/DMABUF (`CUDA_DEVICE` name) | `src/libs/surface/` #42 #300 |
| `NvBufSurfaceCopy` | `done · full` | — | gpu | `hipMemcpy` D2D/D2H/H2D | `src/libs/surface/` #301 |
| `NvBufSurfaceMap` / `UnMap` / `GetMapParams` | `done · full` | — | gpu | host mmap + HIP import cache | `src/libs/surface/` #302 |
| `NvBufSurfaceFromFd` / `Import` | `done · full` | — | gpu | dmabuf wrap list | `src/libs/fdmap/` #110 #148 #303 |
| fdmap live GBM DMABUF | `done · full` | — | gpu | GBM `/dev/dri/renderD128` | `tests/apps/fdmap_live` #148 #304 |
| VA/DMABUF through mux → convert → nvinfer | `done · full` | — | gpu | VA+HIP gst path (not host GstVideoFrame) | `tests/apps/gst_va_dmabuf` #156 #218 #305 |
| `NvBufSurfaceMapCudaBuffer` (HIP ptr) | `done · full` | — | gpu | HIP device pointer | `src/libs/surface/` #306 |
| `NvBufSurfaceSyncForCpu` / `ForDevice` | `done · full` | — | gpu | `hipDeviceSynchronize` | `src/libs/surface/` #307 |
| `NvBufSurfaceSyncGpuL2CacheForDevice` | `done · full` | — | cpu | no-op is the AMD L2 wrap | PORTING-MATRIX |
| `NvBufSurfaceMapEglImage` | `done · full` | — | gpu | GBM/EGL + dmabuf import; host-stub without GBM | `nvbufsurface_egl.c` #214 #239 #308 |
| `NvBufSurfaceMapNvmmBuffer` | `done · full` | — | gpu | alias of `MapCudaBuffer`; HIP acquire on this box | #279 |
| `NvBufSurfaceGetDeviceInfo` | `done · partial` | S | cpu | returns unknown driver and platform without probing; VIC reported absent. This box has an integrated GPU | `nvbufsurface.c` |
| `NvBufSurfTransform` (scale/convert) | `done · full` | — | gpu | HIP (not VIC) | `src/libs/surftransform/` #94 #309 |
| `NvBufSurfTransformAsync` + syncobj wait | `done · full` | — | gpu | HIP events | `abi/nvbufsurftransform.sym` |
| `NvBufSurfTransformComposite` | `done · full` | — | gpu | HIP blit (mux compose) | `nvbufsurftransform.c` #181 #310 |
| `NvBufSurfTransformCompositeBlend` | `done · full` | — | gpu | HIP blend + host fallback | `nvbufsurftransform.c` #272 #311 |
| Multi-input composite blend | `done · full` | — | gpu | HIP multi-src blit (tiler) | `MultiInputBufCompositeBlend` #185 #272 #312 |
| `NvBufSurfTransformSyncObjFromFile` | `done · full` | — | cpu | dup of a pollable FD; readable counts as signalled | `nvbufsurftransform.c` #313 |
| Gst bufferpool (`gst_nvds_buffer_pool_*`) | `done · full` | — | gpu | gst_helper + HIP/VA pool | `src/libs/gst_helper/` #314 |
| `NvDsMemoryAllocator` | `done · full` | — | gpu | `hipMalloc` / host | `src/libs/mem_allocator/` #96 |
| `nvdsxfer` / `nvdsucx` | `done · full` | — | gpu | HIP peer copy / dmabuf / OSS UCX | `gstelements/nvdsxfer/` `nvdsucx/` #213 #315 |

---

## 2. Metadata

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `libnvds_meta` batch/frame/object/classifier/user | `done · full` | — | cpu | CPU clean-room, same ABI | `src/libs/nvds_meta/` #20 |
| `libnvdsgst_meta` GstBuffer attach/extract | `done · full` | — | cpu | same | `src/libs/nvdsgst_meta/` #21 |
| gst helper + latency family | `done · full` | — | cpu | same C helpers | `src/libs/gst_helper/` #28 #316 |
| `nvds_log` | `done · full` | — | cpu | syslog | `src/libs/nvds_logger/` #98 |
| Analytics metadata (`NvDsAnalyticsFrameMeta`) | `done · full` | — | cpu | CPU structs | `src/libs/analytics/` #104 #317 |
| Tracker metadata (`NvDsObjectMeta.object_id`) | `done · full` | — | cpu | NvMOT path | `src/libs/gstelements/nvtracker/` |
| `NVDS_PAYLOAD_META` | `done · full` | — | cpu | same payload attach | `src/libs/gstelements/msgconv/` #128 |
| `nvdsmetamux` / metainsert / metaextract | `done · full` | — | cpu | CPU SEI + batch-meta merge | `gstelements/metamux/` `metautils/` #212 #318 |
| Dewarper metadata | `done · full` | — | gpu | follows HIP/VA dewarp | `gstelements/dewarper/` #184 #319 |
| Optical-flow metadata | `done · full` | — | gpu | follows HIP `nvof` | `gstelements/nvof/` #188 #320 |

---

## 3. Inference

NVIDIA: TensorRT via `nvinfer`, Triton via `nvinferserver`. GPU ~1:1 of the infer job is `nvinfer` on MIGraphX (ONNX, not `.engine`). Custom layers are a separate developer interface (`IPlugin` / PluginFactory in frozen `includes/nvdsinfer_custom_impl.h`) that maps onto HIP/MIGraphX ops once that infer path works.

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvinfer` factory + INI/YAML config | `done · full` | — | gpu | MIGraphX; DLA keys no-op | `src/libs/gstelements/nvinfer/` #72 #321 |
| Dummy engine (no model) | `done · full` | — | gpu | no GPU | `tests/apps/nvinfer_e2e` |
| ONNX via MIGraphX (host tensors) | `done · full` | — | gpu | `libmigraphx_c` host floats | `src/libs/infer/providers/migraphx/` #152 #322 |
| ONNX via MIGraphX (device tensors) | `done · full` | — | gpu | `offload_copy=0` HIP device tensors | `provider_migraphx.c` #155 #323 |
| NV12 HIP letterbox/scale preproc | `done · full` | — | gpu | HIP letterbox | `nvinfer_preproc_hip.cu` #151 |
| Secondary GIE (`process-mode=2`) | `done · full` | — | gpu | HIP/CPU crop of `NvDsObjectMeta` | #112 #324 |
| HIP `nvds_roi_gather` RGBA | `done · full` | — | gpu | HIP or host RGBA; other formats rejected | `src/libs/roi_gather/` #100 #325 |
| cluster-mode 0 GroupRectangles | `done · full` | — | cpu | CPU, OpenCV-free | `nvinfer_cluster.c` #149 |
| cluster-mode 1 DBSCAN | `done · full` | — | cpu | CPU `inferutils` | `src/libs/inferutils/` #124 |
| cluster-mode 2 NMS | `done · full` | — | cpu | CPU | `nvinfer_cluster.c` |
| cluster-mode 3 ClusterHybrid+NMS | `done · full` | — | cpu | CPU | #124 |
| cluster-mode 4 none | `done · full` | — | cpu | CPU | `nvinfer_cluster.c` |
| Custom bbox parsers (YOLO etc.) | `done · full` | — | cpu | `custom-lib-name` CPU parse | `NvDsInferParseCustomFunc` #192 #326 |
| IPlugin / PluginFactory | `done · full` | — | gpu | HIP enqueue + MIGraphX custom op on real inference tensors; `NvDsInferPluginFactoryRuntimeGet` (no NvInfer.h) | `nvinfer_plugin.cpp` #190 #327 |
| INT8 auto-calibration | `done · full` | — | gpu | MIGraphX quantize (not TRT calibrator) | #193 #328 |
| `nvinferserver` (Triton) | `done · partial` | M | gpu | local ONNX via ORT or MIGraphX from a YAML/pbtxt subset. `grpc.url` is an HTTP health probe, not a Triton infer RPC | `gstelements/nvinferserver/` #194 #329 |
| `nvdspreprocess` | `done · full` | — | gpu | HIP ROI tensor (GREEN fork) | `gstelements/nvdspreprocess/` #191 #330 |
| `nvdspostprocess` | `done · full` | — | gpu | CPU/HIP parse (GREEN fork) | `gstelements/nvdspostprocess/` #191 #331 |
| ORT + MIGraphX EP | `done · full` | — | gpu | `nvinferserver` ORT pkg-config; v1 native `libmigraphx_c` still default | `nvinferserver/CMakeLists.txt` #194 #332 |

---

## 4. Stream graph

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvstreammux` name + classic props | `done · partial` | S | gpu | host blit + HIP/VA compose. Six old-mux Gst properties are absent here and in Apache `gst-nvmultistream2`: `align-first-buffer`, `extract-sei-sim-time`, `cache-buffer`, `cache-buffer-timeout`, `sort-batch`, `sync-inputs-ntp` | `src/libs/gstelements/mux/` #47 #181 #333 |
| New mux `config-file-path` contents | `done · partial` | S | cpu | batch-size, adaptive-batching, max-same-source-frames, per-source caps, algorithm-type, and priority are parsed and applied. `overall-max-fps`, `overall-min-fps`, `max-fps-control`, and per-source max/min fps are parsed and not applied | `mux_config.cpp` `gstnvstreammux.c` #181 #334 |
| Mux HIP/CUDA batch-compose | `done · full` | — | gpu | HIP blit, padding, and NV12/I420/RGBA conversion into batch | `mux_hip.cu` #181 #335 |
| Adaptive batching / sync-inputs NTP | `done · full` | — | cpu | batch follows sources still producing; sync-inputs holds early frames and drops late ones | #281 |
| Audio mux | `done · full` | — | cpu | `sink_audio_%u` + NvBufAudio batch | `gstnvstreammux.c` #268 #336 |
| `nvinferaudio` | `done · full` | — | gpu | host mel with a librosa-reference-tested mode, MIGraphX output and audio classifier meta; both unchanged SONYC samples reach EOS with a public SONYC-trained model and print the reference `5_alert-signal` label on RX 7900 XT; original NVIDIA model parity unverified | `gstelements/nvinferaudio/` #430 |
| `nvstreamdemux` | `done · full` | — | cpu | pad_index split | `gstnvstreamdemux.c` #337 |
| `nvurisrcbin` | `done · full` | — | cpu | uridecodebin + `nvv4l2decoder` wrap | `gstelements/urisrcbin/` #182 #338 |
| `nvmultiurisrcbin` + REST | `done · full` | — | cpu | N urisrcbin → mux + stream REST | `gstelements/multiurisrcbin/` #183 #339 |
| `nvdynamicsrcbin` | `done · full` | — | cpu | programmatic add/remove sources | `gstelements/dynamicsrcbin/` #258 #340 |
| `nvvideotestsrc` (NVMM patterns) | `done · full` | — | gpu | HIP NVMM SMPTE/snow/black + host | `gstelements/nvvideotestsrc/` #259 #341 |
| `nvreplay` | `done · full` | — | cpu | filesrc loop via urisrcbin | `gstelements/nvreplay/` #260 #342 |
| Smart record (`gst-nvdssr`) | `done · full` | — | cpu | cache start/stop to MP4/MKV | `gstelements/nvdssr/` #261 #343 |
| `nvdsframeselector` | `done · full` | — | cpu | interval keep-Nth | `gstelements/frameselector/` #262 |
| `nvdsmodelmux` | `done · full` | — | cpu | two-sink object join | `gstelements/modelmux/` #262 #344 |
| `nvunixfdsrc` / `nvunixfdsink` | `done · full` | — | gpu | memfd / dmabuf | `gstelements/unixfd/` #202 #345 |
| `nvdsudpsrc` / `nvdsudpsink` | `done · full` | — | cpu | `udpsrc`/`udpsink` (Rivermax no-op is the wrap) | `gstelements/nvdsudp/` #202 |

---

## 5. Convert / OSD / analytics

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvvideoconvert` factory + DS 9.1 props | `done · full` | — | gpu | HIP → VA VPP → host | `src/libs/gstelements/videoconvert/` #43 #346 |
| HIP RGBA ↔ NV12, NV12↔NV12, scale | `done · full` | — | gpu | HIP convert | `convert_hip.cu` #108 |
| HIP I420 / BGRx / RGB / BGR / GRAY8 / flip 1–7 | `done · full` | — | gpu | HIP convert | #137 #139 #147 |
| HIP scratch reuse (no malloc per frame) | `done · full` | — | gpu | HIP grow-only pool | #153 |
| Device-resident frames (no per-frame H2D/D2H) | `done · full` | — | gpu | HIP surfaces and linear DMABuf inputs stay on GPU | `convert.h` #154 #347 |
| UYVY (8-bit 4:2:2) | `done · full` | — | gpu | HIP convert | `convert_hip.cu` #280 |
| `nvdsosd` CPU bbox/text | `done · full` | — | cpu | Cairo/CPU | `src/libs/gstelements/osd/` #45 |
| `nvdsosd` HIP bbox `process-mode=1` | `done · full` | — | gpu | HIP bbox, gfx1100/1103 | `osd_gpu_bbox.cu` #90 #348 |
| GPU text / glyph atlas | `done · full` | — | gpu | HIP glyphs + CPU atlas | `osd_gpu_text.cu` #187 #349 |
| `nveglglessink` factory (host fallback) | `done · full` | — | gpu | wayland / glimagesink / fakesink | `src/libs/gstelements/eglsink/` #350 |
| `nvdsanalytics` ROI / overcrowding | `done · full` | — | gpu | CPU geometry | `src/libs/analytics/` #104 #351 |
| `nvdsanalytics` line-crossing / direction | `done · full` | — | cpu | CPU | `nvds_analytics.cpp` #352 |
| `nvdewarper` element | `done · full` | — | cpu | open gst wrap | `gstelements/dewarper/` #184 |
| `nvdewarper` core | `done · full` | — | gpu | HIP remap + CPU bilinear, invalid projection rejected | `gstelements/dewarper/` #184 #353 |
| `nvmultistreamtiler` | `done · partial` | S | gpu | HIP compositor. `rows`, `columns`, `show-source`, and `custom-tile-config` are applied. `square-seq-grid` (auto square grid, empty tiles at the end) is not installed | `gstelements/tiler/` #185 #354 |
| `nvblender` | `done · full` | — | gpu | two-input HIP/host RGBA blend; ordered PTS pairing | `gstelements/blender/` #186 #355 |
| `nvsegvisual` | `done · full` | — | gpu | HIP/OSD mask overlay | `gstelements/segvisual/` #186 #356 |
| `nvof` / `nvofvisual` | `done · full` | — | gpu | HIP/CPU optical flow + color-wheel | `gstelements/nvof/` #188 #357 |
| `nv3dsink` | `done · full` | — | cpu | same GType as `nveglglessink` | `gstnveglglessink.c` #270 |
| `nvdsvideotemplate` / `dsexample` | `done · full` | — | gpu | identity custom-lib; optional HIP fill | `videotemplate/` `dsexample/` #269 #358 |
| DS3D `nvds3dfilter` / bridge / mixer | `done · partial` | L | gpu | YAML HIP/CPU XYZ scale and concat, plus PointPillars ONNX. Bridge is the filter alias. `custom_lib_path` is not loaded: alignment, depth2point, video databridge, and multisensor mixer are absent. Mixer timeout is stored and does not arm a clock | `gstelements/ds3d/` #189 #359 |

---

## 6. Codecs

NVIDIA path is NVDEC/NVENC behind `nvv4l2*`. We keep the names; backends are VA / libav / x264.

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvv4l2decoder` factory + DS props | `done · partial` | S | gpu | VA/VCN → avdec → dummy. `drop-frame-interval`, `skip-frames`, `enable-error-check`, and `low-latency-mode` are applied. SEI type 5, `sei-uuid`, `enable-full-frame`, and `enable-frame-type-reporting` are stored and never read | `src/libs/gstelements/v4l2dec/` #70 #360 |
| VA decode as default gst path | `done · full` | — | gpu | `vah264dec`/`vah265dec` when present | `gstnvv4l2dec.c` #157 #361 |
| `nvv4l2h264enc` / `h265enc` / `h26xenc` | `done · full` | — | gpu | VA encode → x264/x265 → dummy | `src/libs/gstelements/v4l2enc/` #48 #362 |
| `nvds_obj_enc_*` / `libnvds_batch_jpegenc` | `done · full` | — | gpu | VA JPEG encode when the driver exposes `vajpegenc`, libjpeg-turbo otherwise; VA/DMABUF/HIP input, crop/scale, queued metadata | `obj_encode`, `obj_encode_gpu` on RX 7900 XT, generated-clip sample #429 |
| `nvjpegdec` / `nvjpegenc` | `done · full` | — | gpu | VA/host jpeg | `gstelements/nvimage/` #199 #363 |
| `nvimagedec` / `nvimageenc` | `done · full` | — | gpu | GREEN; VA/CPU png/jpeg | `gstelements/nvimage/` #199 #364 |
| `nvarguscamerasrc` | `done · full` | — | cpu | `v4l2src` wrap, DS property names | `gstelements/nvarguscamerasrc/` #198 #365 |

---

## 7. Tracking

NvMOT ABI is open. `libnvds_nvmultiobjecttracker.so` (NvDCF) is closed and replaced, not ported.

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvtracker` element (`ll-lib-file`) | `done · full` | — | cpu | NvMOT `ll-lib-file` | `src/libs/gstelements/nvtracker/` #78 |
| NvMOT ABI | `done · full` | — | cpu | frozen header | `includes/nvdstracker.h` #25 |
| IOU tracker | `done · full` | — | cpu | CPU IOU | `src/libs/tracker/iou/` |
| SORT | `done · full` | — | cpu | CPU SORT | `src/libs/tracker/sort/` #44 |
| ByteTrack | `done · full` | — | cpu | CPU ByteTrack (MIT) | `src/libs/tracker/bytetrack/` #44 |
| NvDCF | `done · partial` | M | gpu | HIP MOSSE/NCC + 4×4×4 RGB histogram/HOG, shadow age, and SV3DT projection behind NvMOT. Documented bbox unclipping and target re-association are absent | `src/libs/tracker/nvdcf/` #195 #366 |
| NvDeepSORT ReID | `done · full` | — | gpu | SORT + histogram ReID, optional MIGraphX ONNX | `src/libs/tracker/deepsort/` #196 #367 |
| MaskTracker | `done · full` | — | gpu | CPU mask+IoU NvMOT + optional HIP overlap (no SAM2) | `src/libs/tracker/masktracker/` #197 #368 |
| Sub-batching / REST config reload | `done · full` | — | cpu | `sub-batches` prop + `/api/v1/nvtracker/config-path` | `gstnvtracker.cpp` #203 #369 |

---

## 8. Messaging

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvmsgconv` element | `done · full` | — | cpu | richer JSON (CPU) | `src/libs/gstelements/msgconv/` #114 #370 |
| DeepStream protobuf / json-glib schemas | `done · full` | — | cpu | protobuf-c / json-glib when present | `src/libs/nvmsgconv/` #201 #371 |
| `nvmsgbroker` mem: / file: | `done · partial` | S | cpu | in-process / file adapters. Documented `comp-id`, `new-api`, and `sleep-time` are absent on the element (every protocol) | `gstelements/msgbroker/` #116 |
| kafka:// adapter (compile) | `done · full` | — | cpu | librdkafka | `msgapi_kafka.c` #116 |
| redis:// adapter (compile) | `done · full` | — | cpu | hiredis | `msgapi_redis.c` |
| kafka/redis live roundtrip | `done · full` | — | cpu | local Kafka/Redis tests (SKIP without daemon) | `tests/libs/nvmsgbroker/` #158 #372 |
| AMQP adapter | `done · full` | — | cpu | librabbitmq | `msgapi_amqp.c` #200 #373 |
| MQTT adapter | `done · full` | — | cpu | libmosquitto | #200 #374 |
| Azure IoT adapter | `done · full` | — | cpu | OSS Azure SDK | #200 #375 |
| dummy-payload live EOS | `done · full` | — | cpu | dummy sink | `tests/apps/nvmsg_live` #118 |
| pipeline-live (mux → infer → osd → msgconv → broker) | `done · full` | — | cpu | same pipeline, test dir | `tests/apps/pipeline_live` #126 |

---

## 9. Apps and bindings

Plug-and-play means every program under `src/apps/sample_apps` (35 directories), `src/apps/reference_apps` (11 directories), and `src/apps/tao_apps` (8 C apps and 6 Python apps) runs from the NVIDIA source. `common/` is shared code, not an app. Mainstream libraries and `GST_PLUGIN_PATH` are the only switch. No edit under `src/apps`, no per-test CUDA or TensorRT stub, and no process hook. The same source runs on DeepStream.

A row is `done · full` only on that bar. Shared blockers: [#752](https://github.com/grimen/mainstream/issues/752) `memory:NVMM` on the VA decoder, [#753](https://github.com/grimen/mainstream/issues/753) `file-loop` EOS, [#754](https://github.com/grimen/mainstream/issues/754) tee residency, [#755](https://github.com/grimen/mainstream/issues/755) jpegdec memory. The stock link for every pristine source is [#758](https://github.com/grimen/mainstream/issues/758). Reverting the eight in-tree app edits is [#759](https://github.com/grimen/mainstream/issues/759). `tao_apps` as a whole is [#770](https://github.com/grimen/mainstream/issues/770). Python samples in `deepstream_python_apps` follow, [#764](https://github.com/grimen/mainstream/issues/764).

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `deepstream-test1` | `done · full` | — | gpu | Stock app and real YOLO detections on RX 7900 XT | #830 [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| test1 via yaml parser | `done · full` | — | cpu | same pipeline via yaml | `tests/apps/test1_yml` #122 |
| `deepstream-test2` (PGIE+tracker+SGIE) | `done · full` | — | gpu | Stock app and tracked YOLO detections on RX 7900 XT | #831 [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-test3` multi-URI | `done · full` | — | gpu | Real YOLO detections independently observed for source IDs 0 and 1 | #832 [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-test4` IoT | `done · full` | — | gpu | Stock app and detection messages on the file broker | #833 [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-test5` / `deepstream-app` | `done · full` | — | gpu | Stock NVIDIA mains, KITTI detections, and decodable rendered video | #809 #834 [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `NvDsYamlParser` | `done · full` | — | cpu | YAML → GObject | `src/libs/yml_parser/` #92 #379 |
| nvinfer e2e encode | `done · full` | — | gpu | x264/VA encode | `tests/apps/nvinfer_e2e` |
| T4 NVIDIA golden corpus | `planned · none` | XL | n | not this GPU; NVIDIA host | #7 |

### Apps (epic #427)

Not counted in the §0 element scoreboard. test1–test5 and `deepstream-app` are the counted leaves above. A row here is `done · full` only under the unmodified-app bar at the top of this section. An EOS ctest is not that bar.

| App | Status | Effort | Box | Evidence |
|---|---|---|---|---|
| `deepstream-testsr` | `done · full` | — | gpu | #835 finalized smart-record video; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-appsrc-test` | `done · full` | — | gpu | #811 eight ordered raw frames and appsink metadata; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-demuxer-static` | `done · full` | — | gpu | #814 both demux branches receive frames; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-demuxer-dynamic` | `done · full` | — | gpu | #813 REST add/remove branches and demuxed frames; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-dynamicsrcbin-test` | `done · full` | — | gpu | #816 ordered source changes and per-source frames; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-gst-metadata-test` | `done · full` | — | gpu | #817 parser and decoder metadata match on all frames; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-user-metadata-test` | `done · full` | — | gpu | #838 user metadata attached and released; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-nvdsanalytics-test` | `done · full` | — | gpu | #825 ROI, line crossing, and overcrowding transitions; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-server` | `done · full` | — | gpu | #829 REST-driven stream lifecycle; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-nmos` | `done · full` | — | gpu | #824 NMOS registry and connection management; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-ucx-test` | `done · full` | — | gpu | #837 all three UCX modes preserve media and metadata; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `runtime_source_add_delete` | `progress · partial` | — | cpu | #442 EOS ctest; not an unmodified stock build |
| `reference_apps` Service Maker analytics (flow + pipeline) | `progress · partial` | — | cpu | #443 both `pyservicemaker_sample_apps` analytics apps; EOS ctest, not an unmodified stock build |
| Service Maker C++ samples | `progress · partial` | — | cpu | #444 `src/service-maker`, not `reference_apps`; EOS ctest, not an unmodified stock build |
| Service Maker Python flow / pipeline | `progress · partial` | — | cpu | #445 EOS ctest; not an unmodified stock build |
| `deepstream_python_apps` | `done · full` | L | gpu | #907 [all 18 apps pass on AMD; NVIDIA backend unsupported](parity/DEEPSTREAM-PYTHON-APPS.md); #764 #765 #766 #767 |
| `yolo_deepstream` / `deepstream_yolo` | `done · full` | M | gpu | #908 #874 [AMD functional output passes; NVIDIA backend unsupported](parity/YOLO-DEEPSTREAM.md) |
| `deepstream_tao_apps` | `done · partial` | L | gpu | #909 #875–#888 [11 apps pass AMD functional output; nvOCDR service and CUDA-only custom ROI conversion unsupported](parity/DEEPSTREAM-TAO-APPS.md) |
| Savant sample applications | `done · partial` | XL | gpu | #911 and 42 child issues [39 supported apps pass on RX 7900 XT; full matrix plus failed-test rerun; AWS/GigE/TensorRT-only decoder unsupported](parity/SAVANT-APPS.md) |
| `deepstream-appsrc-cuda-test` | `done · full` | — | gpu | #810 device-resident RGBA/NV12/I420 buffers and real detections; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-ipc-test` | `done · full` | — | gpu | #821 imported device DMA-BUFs and detections; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-dewarper-test` | `done · full` | — | gpu | #815 dewarped surfaces; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-image-decode-test` | `done · full` | — | gpu | #818 VA JPEG decode and detector objects; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-infer-tensor-meta-test` | `done · full` | — | gpu | #820 primary and secondary tensor metadata; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-preprocess-test` | `done · full` | — | gpu | #828 custom preprocessing and inference output; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-nvof-test` | `done · full` | — | gpu | #826 optical-flow vectors; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-opencv-test` | `done · full` | — | gpu | #827 OpenCV object blur with unchanged surrounding pixels; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-can-orientation-app` | `done · full` | — | gpu | #812 CAN orientation metadata; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-3d-action-recognition` | `done · full` | — | gpu | #806 sequence preprocessing and action tensors; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-lidar-inference-app` | `done · full` | — | gpu | #822 PointPillars lidar detections; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| TritonBackendEnsemble | `done · full` | — | gpu | #804 joined primary and secondary inference counts; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| TritonOnnxYolo | `done · full` | — | gpu | #805 matching YOLO detections through both inference frontends; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-custom-tile-config` | `progress · partial` | — | gpu | #461 EOS ctest; not an unmodified stock build |
| `deepstream_parallel_inference_app` | `progress · partial` | — | gpu | #462 EOS ctest; not an unmodified stock build |
| `deepstream-bodypose-3d` | `progress · partial` | — | gpu | #464 source edited for NVMM; #752 #759 |
| `deepstream-ipc-test-sr` | `progress · partial` | — | gpu | #465 source edited for file-loop EOS; #753 #759 |
| `deepstream-masktracker` | `progress · partial` | — | gpu | #466 EOS ctest; not an unmodified stock build |
| `deepstream-tracker-3d` | `progress · partial` | — | gpu | #467 EOS ctest; not an unmodified stock build |
| `deepstream-tracker-3d-multi-view` | `progress · partial` | — | gpu | #468 EOS ctest; not an unmodified stock build |
| Service Maker 3d-action-recognition | `progress · partial` | — | gpu | #469 `src/service-maker`, not `reference_apps`; EOS ctest, not an unmodified stock build |
| `deepstream-image-meta-test` | `done · full` | — | gpu | #819 encoded image metadata and JPEG output; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `deepstream-transfer-learning-app` | `done · full` | — | gpu | #836 matching detection metadata and cropped JPEGs; [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| `reference_apps` Service Maker audio (flow + pipeline) | `progress · partial` | — | gpu | #472 both `pyservicemaker_sample_apps` audio apps; EOS ctest, not an unmodified stock build |
| TAO classifier (C) | `progress · partial` | — | gpu | #474 `tao_classifier/deepstream_clas_app.c`; EOS, not an unmodified stock build; #770 |
| TAO detection (C) | `progress · partial` | — | gpu | #474 `tao_detection/deepstream_det_app.c`; #770 |
| TAO segmentation (C) | `progress · partial` | — | gpu | #474 `tao_segmentation/deepstream_seg_app.c`; #770 |
| TAO MDX perception (C) | `progress · partial` | — | gpu | #474 `deepstream-mdx-perception-app`; #770 |
| TAO pose classification (C) | `progress · partial` | — | gpu | #474 `deepstream-pose-classification`; #770 |
| TAO custom preprocess (C) | `progress · partial` | — | gpu | #474 `deepstream_custom_preprocessing_app` (`nvdspreprocess_lib.cpp`); #770 |
| TAO LPR (C) | `progress · partial` | — | gpu | #474 `deepstream_lpr_app`; #770 |
| TAO nvOCDR (C) | `planned · none` | M | gpu | #474 `deepstream-nvocdr-app/deepstream_nvocdr_app.cpp` skipped (no open backend); #769 |
| TAO detection (Python) | `progress · partial` | — | gpu | #474 `pysm-apps/tao_detection/deepstream_det_app.py`, including the instance-segmentation mode; #770 |
| TAO segmentation (Python) | `progress · partial` | — | gpu | #474 `pysm-apps/tao_segmentation/deepstream_seg_app.py`; #770 |
| TAO MDX perception (Python) | `progress · partial` | — | gpu | #474 `pysm-apps/tao_others/deepstream-mdx-perception-app/deepstream_mdx_perception_app.py`; #770 |
| TAO pose classification (Python) | `progress · partial` | — | gpu | #474 `pysm-apps/tao_others/deepstream-pose-classification/deepstream_pose_classification_app.py`; #770 |
| TAO LPR (Python) | `progress · partial` | — | gpu | #474 `pysm-apps/tao_others/deepstream_lpr_app/deepstream_lpr_app.py`; #770 |
| TAO nvOCDR (Python) | `planned · none` | M | gpu | #474 `deepstream-nvocdr-app/deepstream_nvocdr_app.py` skipped (no open backend); #769 |
| anomaly (`gst-dsdirection` + `nvof`) | `progress · partial` | M | gpu | #463 CPU harness drafted, not merged; bar is unmodified `reference_apps/anomaly` |
| multi-GPU NVLink test | `planned · none` | L | n | #761 `sample_apps/deepstream-multigpu-nvlink-test`; needs two GPUs on xGMI |
| RealSense depth camera | `planned · none` | M | n | #760 `sample_apps/deepstream-3d-depth-camera`; camera is not on this PC |
| 3D lidar sensor-fusion | `planned · none` | XL | n | #808 [unsupported: seven required DS3D libraries are unavailable](parity/DEEPSTREAM-SDK-APPS.md); not counted as verified |
| vLLM plugin app | `done · full` | — | gpu | #763 unchanged `reference_apps/deepstream-vllm-plugin`; three Qwen2.5-VL runs with JSON/EOS on the RX 7900 XT; [setup and evidence](parity/VLLM-PLUGIN.md) |

That table plus test1–test5 and `deepstream-app` is the plug-and-play inventory: all 35 `sample_apps`, all 11 `reference_apps`, and all 14 `tao_apps` programs. #905 verifies 32 bundled SDK apps on the RX 7900 XT with app-specific output; #808 remains unsupported. EOS alone is not evidence. Anomaly is in progress (#463). NVLink and RealSense are not this box. Lidar sensor-fusion and both nvOCDR apps are planned.

---

## 10. REST / IoT / observability

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvds_rest_server` `/api/v1` | `done · full` | — | cpu | POSIX HTTP + jsoncpp (no civetweb) | `src/libs/nvds_rest_server/` #203 #380 |
| REST: stream add/remove | `done · full` | — | cpu | POST `/api/v1/stream/add\|remove` | `tests/libs/nvds_rest_server` #203 |
| REST: nvinfer/tracker/analytics reload | `done · full` | — | cpu | `/infer/set-interval`, `/nvtracker/config-path`, `/analytics/reload-config` | `nvds_rest_server.cpp` #203 #381 |
| OpenTelemetry exporters | `done · full` | — | cpu | OTLP/HTTP JSON, HTTPS, console | `src/libs/nvds_otel/` #204 #382 |
| Prometheus exporters | `done · full` | — | cpu | `/metrics` | `src/libs/nvds_otel/` #204 |
| Kafka bidirectional / SASL / TLS | `done · full` | — | cpu | librdkafka `sasl.*` / `ssl.ca.location` + consume | `msgapi_kafka.c` #271 #383 |
| NMOS (`NvDsNmos`) | `done · full` | — | cpu | IS-04 registry DNS-SD, IS-05, IS-09, BCP-004-01 | `src/libs/nvdsnmos/` #205 #384 |

---

## 11. Python / Service Maker

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `pyds_lite` ctypes + shim | `done · full` | — | cpu | more ctypes on same ABI | `src/bindings/pyds_lite/` #26 #206 #385 |
| `pyds_lite` live probe | `done · full` | — | cpu | probe NvDsBatchMeta | `tests/apps/pyds_lite_live` #106 |
| `pyds` import compatibility | `done · full` | — | cpu | installable wheel; event-message copy/release verified. Stock python app runs are #764 | `packaging/pyds/`, `tests/bindings/` #428 #283 #527 |
| pyservicemaker C++/Python | `done · full` | — | cpu | T1 meta items, encode, RTSP, custom modules | `src/bindings/pyservicemaker/` #207 #386 #445 #514 |

---

## 12. DeepStream Libraries (Python CV)

NVIDIA’s **DeepStream Libraries** (DS 9.1 → wheel `deepstream_libraries-1.4`) is a **pip meta-installer**, not a GStreamer plugin. It pins three standalone Python/C++ modules to one CUDA/driver/TensorRT combo. We do **not** ship that wheel (CUDA 13.2 / driver 595 / TRT 10.16). We map each **module API** the same way as gst names.

Pinned by NVIDIA for DS 9.1: [CV-CUDA v0.16.0](https://github.com/CVCUDA/CV-CUDA/releases/tag/v0.16.0) · [nvImageCodec v0.8.0](https://github.com/NVIDIA/nvImageCodec/releases/tag/v0.8.0) · [PyNvVideoCodec 2.1](https://pypi.org/project/PyNvVideoCodec/2.1/) · docs [DS_Libraries](https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_Libraries.html) · samples [NVIDIA-AI-IOT/deepstream_libraries](https://github.com/NVIDIA-AI-IOT/deepstream_libraries).

Do not `git submodule update` `deepstream_libraries/` into the runtime. Source of truth for licenses is each module’s GitHub `LICENSE`, not the CUDA wheel.

| Module | Status | Effort | Box | AMD | License | NVIDIA path |
|---|---|---|---|---|---|---|
| Meta-wheel `deepstream_libraries-1.4` | `done · full` | — | cpu | own packages, same import names (do not install CUDA pin) | the three below | CUDA 13.2 / TRT 10.16 installer · #387 |
| **CV-CUDA** (`import cvcuda`) | `done · partial` | XL | gpu | HWC subset in `OPERATOR_CENSUS.md` (resize, cvtColor, normalize, crop, flip, morphology, …). The public operator index is not implemented. Exclusions are unfiled | Apache-2.0 | `OPERATOR_CENSUS.md` · #388 |
| **nvImageCodec** (`from nvidia import nvimgcodec`) | `done · full` | — | gpu | turbojpeg / VA JPEG (not CUDA nvJPEG extras) | Apache-2.0 | nvJPEG / nvJPEG2k / nvTIFF CUDA · #389 |
| **PyNvVideoCodec** | `done · partial` | M | gpu | H.264 host-frame decoder/encoder on VA/VCN. HEVC, AV1, CUDA device frames, and ThreadedDecoder are not implemented | MIT wrapper | `pynvvideocodec` · #390 |

nvJPEG / nvJPEG2000 / nvTIFF **libraries** (optional extras of nvImageCodec) are CUDA GPU codecs, not the Apache framework. Treat like NVDEC: wrap the *job* (JPEG/TIFF in/out on GPU or CPU), do not load those extras on AMD.

Sample apps in the GitHub repo (classification, detection, segmentation, resize-image, decode/encode/transcode-video) are tutorials, not gst contracts — not OUT-v1; they fall out of `cvcuda` + `nvimgcodec` + PyNvVideoCodec once those shims exist.

---

## 13. OUT-v1 (not wrapping)

Only NVIDIA products, removed APIs, or sample-app zoos — not gst element names that have a portable backend. Element wraps live in sections 1–11.

| Feature | Status | Effort | Box | AMD | Why not a wrap |
|---|---|---|---|---|---|
| Graph Composer / GFX | `out-v1` | — | n | n/a | Deprecated NVIDIA GUI. Not a runtime element. |
| Sparse4D / V2X / BEVFusion **apps** | `out-v1` | — | n | n/a | Setup guides and model zoos. The `deepstream-3d-lidar-sensor-fusion` sample is §9 #762. |
| Audio ASR / TTS plugins | `out-v1` | — | n | n/a | DS API **removed**; NVIDIA points at RIVA. |
| Inference Builder / vLLM Cosmos **plugin app** | `out-v1` | — | n | n/a | Reference microservice, not a Mainstream service. The sample directory is §9 #763. |
| TAO 6.0 sample zoo as a product | `out-v1` | — | n | n/a | Models enter as ONNX on `nvinfer`. |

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
