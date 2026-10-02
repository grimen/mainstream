# DeepStream feature parity

Living roadmap of NVIDIA DeepStream surfaces vs this runtime (mainstream).
Update with `/deepstream-parity`. Sources: [`docs/parity/SOURCES.md`](parity/SOURCES.md). Events: [`docs/parity/CHANGELOG.md`](parity/CHANGELOG.md).
GitHub epics/stories: [`docs/parity/ISSUES.md`](parity/ISSUES.md) (#169–#180 epics). Issue **Priority** is P0–P3 on that map (pipeline-unblock class, not RICE); not a leaf column here.

| Stamp | Value |
|---|---|
| NVIDIA baseline | DeepStream **9.1.0** (git tag `v9.1.0`, published 2026-07-14) |
| Docs dump | 2026-09-20T22:12:42Z · `~/.cache/mainstream/deepstream-docs/9.1/` (54 pages, not in git) |
| Mainstream tree | `integration/v0.1` @ `3042deb` |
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

**Box** — can this PC do it (CPU + AMD GPU only; no NVIDIA card). Local OSS daemons (Kafka/Redis) still count as this box.

| Box | Means |
|---|---|
| **cpu** | Host CPU is enough |
| **gpu** | Needs the AMD GPU (HIP / VA-VCN / MIGraphX) |
| **n** | Not this box (NVIDIA host, or we are not wrapping it) |

**`near-impossible` means there is no GPU-accelerated ~1:1 implementation** of that feature (no HIP/VA/MIGraphX path that does the same work on the GPU). A different backend that *is* GPU ~1:1 is `planned`/`progress`/`done`, not near-impossible. GStreamer element *names* stay in-scope when a portable backend exists (`nvv4l2decoder`→VA, `nvarguscamerasrc`→v4l2src, `nvmultistreamtiler`→HIP compositor).

- `done · partial` = a portable subset shipped; remaining work to `done · full` is ticketed (not parked). Target is `done · full` wherever a HIP/VA/MIGraphX/GStreamer wrap exists.
- **OUT-v1** (section 13) is only NVIDIA *products/tools/removed APIs* we are not wrapping (TAO the product, Graph Composer, RIVA ASR, sample apps). Not “closed .so so skip the element.” DeepStream Libraries Python CV APIs are section 12.
- Empty Evidence is not `done`.
- Do not write “use X instead” on a near-impossible row. If X is GPU ~1:1, the row is not near-impossible.

## 0. Scoreboard

Counted from leaf rows below (excluding empty §14).

| Bucket | Count |
|---|---:|
| `done · full` | 40 |
| `done · partial` | 91 |
| `progress · *` | 1 |
| `planned · none` (in-scope) | 5 |
| `planned · near-impossible` | 0 |
| `out-v1` | 5 |
| **Leaf rows (sections 1–13)** | **142** |

Remaining effort (t-shirt, not calendar time):

| S | M | L | XL | — |
|---:|---:|---:|---:|---:|
| 60 | 28 | 8 | 1 | 45 |

This box (CPU + AMD only):

| cpu | gpu | n |
|---:|---:|---:|
| 69 | 67 | 6 |

`n` is T4 goldens plus the five out-v1 products. Everything else is this PC.

Open feature tickets match the Status column: **91 `done · partial` leaves = #300–#390** (one story per leaf). Still `planned`/`progress`: [#279](https://github.com/grimen/mainstream/issues/279) MapNvmmBuffer · [#280](https://github.com/grimen/mainstream/issues/280) UYVY · [#281](https://github.com/grimen/mainstream/issues/281) mux NTP · [#282](https://github.com/grimen/mainstream/issues/282) test3 · [#283](https://github.com/grimen/mainstream/issues/283) official pyds (later) · [#7](https://github.com/grimen/mainstream/issues/7) T4 goldens (parked, Box=n). Process: #9 #33 #55. Grouped remainders #286–#297 are closed (superseded by the per-leaf stories).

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
| `NvBufSurfaceCreate` / `Destroy` / `Allocate` | `done · partial` | S | gpu | HIP device + VA/DMABUF (`CUDA_DEVICE` name) | `src/libs/surface/` #42 #300 |
| `NvBufSurfaceCopy` | `done · partial` | S | gpu | `hipMemcpy` D2D/D2H/H2D | `src/libs/surface/` #301 |
| `NvBufSurfaceMap` / `UnMap` / `GetMapParams` | `done · partial` | S | gpu | host mmap + HIP import cache | `src/libs/surface/` #302 |
| `NvBufSurfaceFromFd` / `Import` | `done · partial` | S | gpu | dmabuf wrap list | `src/libs/fdmap/` #110 #148 #303 |
| fdmap live GBM DMABUF | `done · partial` | S | gpu | GBM `/dev/dri/renderD128` | `tests/apps/fdmap_live` #148 #304 |
| VA/DMABUF through mux → convert → nvinfer | `done · partial` | M | gpu | VA+HIP gst path (not host GstVideoFrame) | `tests/apps/gst_va_dmabuf` #156 #218 #305 |
| `NvBufSurfaceMapCudaBuffer` (HIP ptr) | `done · partial` | S | gpu | HIP device pointer | `src/libs/surface/` #306 |
| `NvBufSurfaceSyncForCpu` / `ForDevice` | `done · partial` | S | gpu | `hipDeviceSynchronize` | `src/libs/surface/` #307 |
| `NvBufSurfaceSyncGpuL2CacheForDevice` | `done · full` | — | cpu | no-op is the AMD L2 wrap | PORTING-MATRIX |
| `NvBufSurfaceMapEglImage` | `done · partial` | S | gpu | GBM/EGL + dmabuf import; host-stub without GBM | `nvbufsurface_egl.c` #214 #239 #308 |
| `NvBufSurfaceMapNvmmBuffer` | `planned · none` | S | gpu | alias `MapCudaBuffer` (HIP/VA); today returns -1 | #279 |
| `NvBufSurfTransform` (scale/convert) | `done · partial` | S | gpu | HIP (not VIC) | `src/libs/surftransform/` #94 #309 |
| `NvBufSurfTransformAsync` + syncobj wait | `done · full` | — | gpu | HIP events | `abi/nvbufsurftransform.sym` |
| `NvBufSurfTransformComposite` | `done · partial` | M | gpu | HIP blit (mux compose) | `nvbufsurftransform.c` #181 #310 |
| `NvBufSurfTransformCompositeBlend` | `done · partial` | M | gpu | HIP blend + host fallback | `nvbufsurftransform.c` #272 #311 |
| Multi-input composite blend | `done · partial` | M | gpu | HIP multi-src blit (tiler) | `MultiInputBufCompositeBlend` #185 #272 #312 |
| `NvBufSurfTransformSyncObjFromFile` | `done · partial` | S | cpu | returns Unsupported (debug stub) | `nvbufsurftransform.c` #313 |
| Gst bufferpool (`gst_nvds_buffer_pool_*`) | `done · partial` | S | gpu | gst_helper + HIP/VA pool | `src/libs/gst_helper/` #314 |
| `NvDsMemoryAllocator` | `done · full` | — | gpu | `hipMalloc` / host | `src/libs/mem_allocator/` #96 |
| `nvdsxfer` / `nvdsucx` | `done · full` | — | gpu | HIP peer copy / dmabuf / OSS UCX | `gstelements/nvdsxfer/` `nvdsucx/` #213 #315 |

---

## 2. Metadata

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `libnvds_meta` batch/frame/object/classifier/user | `done · full` | — | cpu | CPU clean-room, same ABI | `src/libs/nvds_meta/` #20 |
| `libnvdsgst_meta` GstBuffer attach/extract | `done · full` | — | cpu | same | `src/libs/nvdsgst_meta/` #21 |
| gst helper + latency family | `done · partial` | S | cpu | same C helpers | `src/libs/gst_helper/` #28 #316 |
| `nvds_log` | `done · full` | — | cpu | syslog | `src/libs/nvds_logger/` #98 |
| Analytics metadata (`NvDsAnalyticsFrameMeta`) | `done · partial` | S | cpu | CPU structs | `src/libs/analytics/` #104 #317 |
| Tracker metadata (`NvDsObjectMeta.object_id`) | `done · full` | — | cpu | NvMOT path | `src/libs/gstelements/nvtracker/` |
| `NVDS_PAYLOAD_META` | `done · full` | — | cpu | same payload attach | `src/libs/gstelements/msgconv/` #128 |
| `nvdsmetamux` / metainsert / metaextract | `done · partial` | S | cpu | CPU SEI + batch-meta merge | `gstelements/metamux/` `metautils/` #212 #318 |
| Dewarper metadata | `done · partial` | S | gpu | follows HIP/VA dewarp | `gstelements/dewarper/` #184 #319 |
| Optical-flow metadata | `done · partial` | S | gpu | follows HIP `nvof` | `gstelements/nvof/` #188 #320 |

---

## 3. Inference

NVIDIA: TensorRT via `nvinfer`, Triton via `nvinferserver`. GPU ~1:1 of the infer job is `nvinfer` on MIGraphX (ONNX, not `.engine`). Custom layers are a separate developer interface (`IPlugin` / PluginFactory in frozen `includes/nvdsinfer_custom_impl.h`) that maps onto HIP/MIGraphX ops once that infer path works.

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvinfer` factory + INI/YAML config | `done · full` | — | gpu | MIGraphX; DLA keys no-op | `src/libs/gstelements/nvinfer/` #72 #321 |
| Dummy engine (no model) | `done · full` | — | gpu | no GPU | `tests/apps/nvinfer_e2e` |
| ONNX via MIGraphX (host tensors) | `done · partial` | S | gpu | `libmigraphx_c` host floats | `src/libs/infer/providers/migraphx/` #152 #322 |
| ONNX via MIGraphX (device tensors) | `done · partial` | M | gpu | `offload_copy=0` HIP device tensors | `provider_migraphx.c` #155 #323 |
| NV12 HIP letterbox/scale preproc | `done · full` | — | gpu | HIP letterbox | `nvinfer_preproc_hip.cu` #151 |
| Secondary GIE (`process-mode=2`) | `done · partial` | S | gpu | HIP/CPU crop of `NvDsObjectMeta` | #112 #324 |
| HIP `nvds_roi_gather` RGBA | `done · partial` | S | gpu | HIP RGBA; NV12 still CPU | `src/libs/roi_gather/` #100 #325 |
| cluster-mode 0 GroupRectangles | `done · full` | — | cpu | CPU, OpenCV-free | `nvinfer_cluster.c` #149 |
| cluster-mode 1 DBSCAN | `done · full` | — | cpu | CPU `inferutils` | `src/libs/inferutils/` #124 |
| cluster-mode 2 NMS | `done · full` | — | cpu | CPU | `nvinfer_cluster.c` |
| cluster-mode 3 ClusterHybrid+NMS | `done · full` | — | cpu | CPU | #124 |
| cluster-mode 4 none | `done · full` | — | cpu | CPU | `nvinfer_cluster.c` |
| Custom bbox parsers (YOLO etc.) | `done · partial` | S | cpu | `custom-lib-name` CPU parse | `NvDsInferParseCustomFunc` #192 #326 |
| IPlugin / PluginFactory | `done · full` | L | gpu | HIP enqueue + MIGraphX custom op on real inference tensors; `NvDsInferPluginFactoryRuntimeGet` (no NvInfer.h) | `nvinfer_plugin.cpp` #190 #327 |
| INT8 auto-calibration | `done · partial` | M | gpu | MIGraphX quantize (not TRT calibrator) | #193 #328 |
| `nvinferserver` (Triton) | `done · full` | — | gpu | YAML/pbtxt subset; ORT if present else MIGraphX | `gstelements/nvinferserver/` #194 #329 |
| `nvdspreprocess` | `done · partial` | M | gpu | HIP ROI tensor (GREEN fork) | `gstelements/nvdspreprocess/` #191 #330 |
| `nvdspostprocess` | `done · full` | M | gpu | CPU/HIP parse (GREEN fork) | `gstelements/nvdspostprocess/` #191 #331 |
| ORT + MIGraphX EP | `done · partial` | M | gpu | `nvinferserver` ORT pkg-config; v1 native `libmigraphx_c` still default | `nvinferserver/CMakeLists.txt` #194 #332 |

---

## 4. Stream graph

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvstreammux` name + classic props | `done · partial` | M | gpu | host blit + HIP/VA compose | `src/libs/gstelements/mux/` #47 #181 #333 |
| New mux `config-file-path` contents | `done · partial` | S | cpu | YAML MuxConfigParser (batch-size + keys) | `mux_config.cpp` #181 #334 |
| Mux HIP/CUDA batch-compose | `done · full` | M | gpu | HIP blit, padding, and NV12/I420/RGBA conversion into batch | `mux_hip.cu` #181 #335 |
| Adaptive batching / sync-inputs NTP | `progress · partial` | M | cpu | props + config parsed; NTP/peer pacing not wired | #281 mux PORTING-NOTES |
| Audio mux | `done · partial` | S | cpu | `sink_audio_%u` + NvBufAudio batch | `gstnvstreammux.c` #268 #336 |
| `nvinferaudio` | `done · partial` | M | gpu | host mel with a librosa-reference-tested mode, MIGraphX output and audio classifier meta; both unchanged SONYC samples reach EOS with a public SONYC-trained model and print the reference `5_alert-signal` label on RX 7900 XT; original NVIDIA model parity unverified | `gstelements/nvinferaudio/` #430 |
| `nvstreamdemux` | `done · partial` | S | cpu | pad_index split | `gstnvstreamdemux.c` #337 |
| `nvurisrcbin` | `done · partial` | S | cpu | uridecodebin + `nvv4l2decoder` wrap | `gstelements/urisrcbin/` #182 #338 |
| `nvmultiurisrcbin` + REST | `done · partial` | M | cpu | N urisrcbin → mux + stream REST | `gstelements/multiurisrcbin/` #183 #339 |
| `nvdynamicsrcbin` | `done · partial` | S | cpu | programmatic add/remove sources | `gstelements/dynamicsrcbin/` #258 #340 |
| `nvvideotestsrc` (NVMM patterns) | `done · partial` | S | gpu | HIP NVMM SMPTE/snow/black + host | `gstelements/nvvideotestsrc/` #259 #341 |
| `nvreplay` | `done · partial` | S | cpu | filesrc loop via urisrcbin | `gstelements/nvreplay/` #260 #342 |
| Smart record (`gst-nvdssr`) | `done · partial` | M | cpu | cache start/stop to MP4/MKV | `gstelements/nvdssr/` #261 #343 |
| `nvdsframeselector` | `done · full` | — | cpu | interval keep-Nth | `gstelements/frameselector/` #262 |
| `nvdsmodelmux` | `done · partial` | S | cpu | two-sink object join | `gstelements/modelmux/` #262 #344 |
| `nvunixfdsrc` / `nvunixfdsink` | `done · partial` | S | gpu | memfd / dmabuf | `gstelements/unixfd/` #202 #345 |
| `nvdsudpsrc` / `nvdsudpsink` | `done · full` | — | cpu | `udpsrc`/`udpsink` (Rivermax no-op is the wrap) | `gstelements/nvdsudp/` #202 |

---

## 5. Convert / OSD / analytics

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvvideoconvert` factory + DS 9.1 props | `done · partial` | M | gpu | HIP → VA VPP → host | `src/libs/gstelements/videoconvert/` #43 #346 |
| HIP RGBA ↔ NV12, NV12↔NV12, scale | `done · full` | — | gpu | HIP convert | `convert_hip.cu` #108 |
| HIP I420 / BGRx / RGB / BGR / GRAY8 / flip 1–7 | `done · full` | — | gpu | HIP convert | #137 #139 #147 |
| HIP scratch reuse (no malloc per frame) | `done · full` | — | gpu | HIP grow-only pool | #153 |
| Device-resident frames (no per-frame H2D/D2H) | `done · full` | M | gpu | HIP surfaces and linear DMABuf inputs stay on GPU | `convert.h` #154 #347 |
| UYVY (8-bit 4:2:2) | `done · full` | — | gpu | HIP convert | `convert_hip.cu` #280 |
| `nvdsosd` CPU bbox/text | `done · full` | — | cpu | Cairo/CPU | `src/libs/gstelements/osd/` #45 |
| `nvdsosd` HIP bbox `process-mode=1` | `done · full` | — | gpu | HIP bbox, gfx1100/1103 | `osd_gpu_bbox.cu` #90 #348 |
| GPU text / glyph atlas | `done · partial` | M | gpu | HIP glyphs + CPU atlas | `osd_gpu_text.cu` #187 #349 |
| `nveglglessink` factory (host fallback) | `done · partial` | S | gpu | wayland / glimagesink / fakesink | `src/libs/gstelements/eglsink/` #350 |
| `nvdsanalytics` ROI / overcrowding | `done · partial` | S | gpu | CPU geometry (HIP later) | `src/libs/analytics/` #104 #351 |
| `nvdsanalytics` line-crossing / direction | `done · partial` | S | cpu | CPU | `nvds_analytics.cpp` #352 |
| `nvdewarper` element | `done · full` | — | cpu | open gst wrap | `gstelements/dewarper/` #184 |
| `nvdewarper` core | `done · full` | — | gpu | HIP remap + CPU bilinear, invalid projection rejected | `gstelements/dewarper/` #184 #353 |
| `nvmultistreamtiler` | `done · full` | — | gpu | HIP compositor + host blit grid | `gstelements/tiler/` #185 #354 |
| `nvblender` | `done · full` | S | gpu | two-input HIP/host RGBA blend; ordered PTS pairing | `gstelements/blender/` #186 #355 |
| `nvsegvisual` | `done · full` | S | gpu | HIP/OSD mask overlay | `gstelements/segvisual/` #186 #356 |
| `nvof` / `nvofvisual` | `done · full` | — | gpu | HIP/CPU optical flow + color-wheel | `gstelements/nvof/` #188 #357 |
| `nv3dsink` | `done · full` | — | cpu | same GType as `nveglglessink` | `gstnveglglessink.c` #270 |
| `nvdsvideotemplate` / `dsexample` | `done · partial` | S | gpu | identity custom-lib; optional HIP fill | `videotemplate/` `dsexample/` #269 #358 |
| DS3D `nvds3dfilter` / bridge / mixer | `done · full` | — | gpu | YAML HIP/CPU XYZ point cloud | `gstelements/ds3d/` #189 #359 |

---

## 6. Codecs

NVIDIA path is NVDEC/NVENC behind `nvv4l2*`. We keep the names; backends are VA / libav / x264.

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvv4l2decoder` factory + DS props | `done · partial` | S | gpu | VA/VCN → avdec → dummy | `src/libs/gstelements/v4l2dec/` #70 #360 |
| VA decode as default gst path | `done · partial` | M | gpu | `vah264dec`/`vah265dec` when present | `gstnvv4l2dec.c` #157 #361 |
| `nvv4l2h264enc` / `h265enc` / `h26xenc` | `done · partial` | S | gpu | VA encode → x264/x265 → dummy | `src/libs/gstelements/v4l2enc/` #48 #362 |
| `nvds_obj_enc_*` / `libnvds_batch_jpegenc` | `done` | M | gpu | VA JPEG encode when the driver exposes `vajpegenc`, libjpeg-turbo otherwise; VA/DMABUF/HIP input, crop/scale, queued metadata | `obj_encode`, `obj_encode_gpu` on RX 7900 XT, generated-clip sample #429 |
| `nvjpegdec` / `nvjpegenc` | `done · partial` | S | gpu | VA/host jpeg | `gstelements/nvimage/` #199 #363 |
| `nvimagedec` / `nvimageenc` | `done · partial` | S | gpu | GREEN; VA/CPU png/jpeg | `gstelements/nvimage/` #199 #364 |
| `nvarguscamerasrc` | `done · partial` | S | cpu | `v4l2src` wrap, DS property names | `gstelements/nvarguscamerasrc/` #198 #365 |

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
| NvDCF | `done · full` | — | gpu | HIP MOSSE/NCC + color/HOG behind NvMOT | `src/libs/tracker/nvdcf/` #195 #366 |
| NvDeepSORT ReID | `done · partial` | M | gpu | SORT + histogram ReID, optional MIGraphX ONNX | `src/libs/tracker/deepsort/` #196 #367 |
| MaskTracker | `done · partial` | L | gpu | CPU mask+IoU NvMOT + optional HIP overlap (no SAM2) | `src/libs/tracker/masktracker/` #197 #368 |
| Sub-batching / REST config reload | `done · partial` | S | cpu | `sub-batches` prop + `/api/v1/nvtracker/config-path` | `gstnvtracker.cpp` #203 #369 |

---

## 8. Messaging

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvmsgconv` element | `done · partial` | S | cpu | richer JSON (CPU) | `src/libs/gstelements/msgconv/` #114 #370 |
| DeepStream protobuf / json-glib schemas | `done · partial` | S | cpu | protobuf-c / json-glib when present | `src/libs/nvmsgconv/` #201 #371 |
| `nvmsgbroker` mem: / file: | `done · full` | — | cpu | in-process / file | `src/libs/nvmsgbroker/` #116 |
| kafka:// adapter (compile) | `done · full` | — | cpu | librdkafka | `msgapi_kafka.c` #116 |
| redis:// adapter (compile) | `done · full` | — | cpu | hiredis | `msgapi_redis.c` |
| kafka/redis live roundtrip | `done · partial` | S | cpu | local Kafka/Redis tests (SKIP without daemon) | `tests/libs/nvmsgbroker/` #158 #372 |
| AMQP adapter | `done · partial` | S | cpu | librabbitmq | `msgapi_amqp.c` #200 #373 |
| MQTT adapter | `done · partial` | S | cpu | libmosquitto | #200 #374 |
| Azure IoT adapter | `done · partial` | S | cpu | OSS Azure SDK | #200 #375 |
| dummy-payload live EOS | `done · full` | — | cpu | dummy sink | `tests/apps/nvmsg_live` #118 |
| pipeline-live (mux → infer → osd → msgconv → broker) | `done · full` | — | cpu | same pipeline, test dir | `tests/apps/pipeline_live` #126 |

---

## 9. Apps and bindings

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `deepstream-test1` dummy EOS | `done · full` | — | cpu | unmodified app.c | `tests/apps/sample_test1` #136 |
| `deepstream-test1` YOLO objects>0 | `done · full` | — | gpu | MIGraphX YOLO on 7900 XT | #152 |
| test1 via yaml parser | `done · full` | — | cpu | same pipeline via yaml | `tests/apps/test1_yml` #122 |
| `deepstream-test2` (PGIE+tracker+SGIE) | `done · partial` | S | cpu | unmodified app.c later | `tests/apps/test2_e2e` #86 #376 |
| `deepstream-test3` multi-URI | `planned · none` | M | cpu | after `nvurisrcbin` | #282 |
| `deepstream-test4` IoT | `done · partial` | S | cpu | pipeline-live shape | `tests/apps/pipeline_live` #377 |
| `deepstream-test5` / `deepstream-app` | `done · partial` | L | cpu | YAML-driven test5-shaped graph (dummy nvinfer EOS) | `tests/apps/deepstream_app` #208 #378 |
| `NvDsYamlParser` | `done · partial` | S | cpu | YAML → GObject | `src/libs/yml_parser/` #92 #379 |
| nvinfer e2e encode | `done · full` | — | gpu | x264/VA encode | `tests/apps/nvinfer_e2e` |
| T4 NVIDIA golden corpus | `planned · none` | XL | n | not this GPU; NVIDIA host | #7 |

---

## 10. REST / IoT / observability

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `nvds_rest_server` `/api/v1` | `done · partial` | S | cpu | POSIX HTTP + jsoncpp (no civetweb) | `src/libs/nvds_rest_server/` #203 #380 |
| REST: stream add/remove | `done · full` | — | cpu | POST `/api/v1/stream/add\|remove` | `tests/libs/nvds_rest_server` #203 |
| REST: nvinfer/tracker/analytics reload | `done · partial` | S | cpu | `/infer/set-interval`, `/nvtracker/config-path`, `/analytics/reload-config` | `nvds_rest_server.cpp` #203 #381 |
| OpenTelemetry exporters | `done · full` | — | cpu | OTLP/HTTP JSON, HTTPS, console | `src/libs/nvds_otel/` #204 #382 |
| Prometheus exporters | `done · full` | — | cpu | `/metrics` | `src/libs/nvds_otel/` #204 |
| Kafka bidirectional / SASL / TLS | `done · partial` | S | cpu | librdkafka `sasl.*` / `ssl.ca.location` + consume | `msgapi_kafka.c` #271 #383 |
| NMOS (`NvDsNmos`) | `done · full` | — | cpu | IS-04 registry DNS-SD, IS-05, IS-09, BCP-004-01 | `src/libs/nvdsnmos/` #205 #384 |

---

## 11. Python / Service Maker

| Feature | Status | Effort | Box | AMD | Evidence |
|---|---|---|---|---|---|
| `pyds_lite` ctypes + shim | `done · full` | — | cpu | more ctypes on same ABI | `src/bindings/pyds_lite/` #26 #206 #385 |
| `pyds_lite` live probe | `done · full` | — | cpu | probe NvDsBatchMeta | `tests/apps/pyds_lite_live` #106 |
| `pyds` import compatibility | `done · full` | M | cpu | installable wheel; unchanged test1–4 generated clips reach EOS; event-message copy/release verified | `packaging/pyds/`, `tests/bindings/` #428 #283 #527 |
| pyservicemaker C++/Python | `done · full` | — | cpu | T1 meta items, encode, RTSP, custom modules | `src/bindings/pyservicemaker/` #207 #386 #445 #514 |

---

## 12. DeepStream Libraries (Python CV)

NVIDIA’s **DeepStream Libraries** (DS 9.1 → wheel `deepstream_libraries-1.4`) is a **pip meta-installer**, not a GStreamer plugin. It pins three standalone Python/C++ modules to one CUDA/driver/TensorRT combo. We do **not** ship that wheel (CUDA 13.2 / driver 595 / TRT 10.16). We map each **module API** the same way as gst names.

Pinned by NVIDIA for DS 9.1: [CV-CUDA v0.16.0](https://github.com/CVCUDA/CV-CUDA/releases/tag/v0.16.0) · [nvImageCodec v0.8.0](https://github.com/NVIDIA/nvImageCodec/releases/tag/v0.8.0) · [PyNvVideoCodec 2.1](https://pypi.org/project/PyNvVideoCodec/2.1/) · docs [DS_Libraries](https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_Libraries.html) · samples [NVIDIA-AI-IOT/deepstream_libraries](https://github.com/NVIDIA-AI-IOT/deepstream_libraries).

Do not `git submodule update` `deepstream_libraries/` into the runtime (`docs/legal/COMPLIANCE-AUDIT.md`). Source of truth for licenses is each module’s GitHub `LICENSE`, not the CUDA wheel.

| Module | Status | Effort | Box | AMD | License | NVIDIA path |
|---|---|---|---|---|---|---|
| Meta-wheel `deepstream_libraries-1.4` | `done · partial` | S | cpu | own packages, same import names (do not install CUDA pin) | the three below | CUDA 13.2 / TRT 10.16 installer · #387 |
| **CV-CUDA** (`import cvcuda`) | `done · partial` | L | gpu | HIP/CPU `cvcuda.*` (resize, cvtColor, normalize, crop, …) | Apache-2.0 | CUDA kernels · #388 |
| **nvImageCodec** (`from nvidia import nvimgcodec`) | `done · partial` | M | gpu | turbojpeg / VA JPEG (not CUDA nvJPEG extras) | Apache-2.0 | nvJPEG / nvJPEG2k / nvTIFF CUDA · #389 |
| **PyNvVideoCodec** | `done · partial` | M | gpu | VCN/VA / nvv4l2 Python subset | MIT wrapper | Video Codec SDK (NVDEC/NVENC) · #390 |

nvJPEG / nvJPEG2000 / nvTIFF **libraries** (optional extras of nvImageCodec) are CUDA GPU codecs, not the Apache framework. Treat like NVDEC: wrap the *job* (JPEG/TIFF in/out on GPU or CPU), do not load those extras on AMD.

Sample apps in the GitHub repo (classification, detection, segmentation, resize-image, decode/encode/transcode-video) are tutorials, not gst contracts — not OUT-v1; they fall out of `cvcuda` + `nvimgcodec` + PyNvVideoCodec once those shims exist.

---

## 13. OUT-v1 (not wrapping)

Only NVIDIA products, removed APIs, or sample-app zoos — not gst element names that have a portable backend. Element wraps live in sections 1–11.

| Feature | Status | Effort | Box | AMD | Why not a wrap |
|---|---|---|---|---|---|
| Graph Composer / GFX | `out-v1` | — | n | n/a | Deprecated NVIDIA GUI. Not a runtime element. |
| Sparse4D / V2X / BEVFusion **apps** | `out-v1` | — | n | n/a | Sample apps. DS3D *elements* are a shipped subset in §5. |
| Audio ASR / TTS plugins | `out-v1` | — | n | n/a | DS API **removed**; NVIDIA points at RIVA. |
| Inference Builder / vLLM Cosmos **plugin app** | `out-v1` | — | n | n/a | NVIDIA reference microservice. |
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
