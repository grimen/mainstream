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

**`near-impossible` means there is no GPU-accelerated ~1:1 implementation** of that feature (no HIP/VA/MIGraphX path that does the same work on the GPU). A different backend that *is* GPU ~1:1 is `planned`/`progress`/`done`, not near-impossible. GStreamer element *names* stay in-scope when a portable backend exists (`nvv4l2decoder`→VA, `nvarguscamerasrc`→v4l2src, `nvmultistreamtiler`→HIP compositor).

- `done · partial` = shipped a subset and stopped or still missing behavior.
- **OUT-v1** (section 12) is only NVIDIA *products/tools/removed APIs* we are not wrapping (TAO the product, Graph Composer, RIVA ASR, CVCUDA bundle, sample apps). Not “closed .so so skip the element.”
- Empty Evidence is not `done`.
- Do not write “use X instead” on a near-impossible row. If X is GPU ~1:1, the row is not near-impossible.

## 0. Scoreboard

Counted from leaf rows below (excluding the section-13 index duplicates).

| Bucket | Count |
|---|---:|
| `done · full` | 12 |
| `done · partial` | 37 |
| `progress · *` | 15 |
| `planned · none` (in-scope) | 69 |
| `planned · near-impossible` | 0 |
| `out-v1` | 6 |
| **Leaf rows (sections 1–12)** | **139** |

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
├── 12. OUT-v1 (NVIDIA products / removed APIs / sample-app zoos only)
└── 13. Near-impossible (none under the GPU ~1:1 bar)
```

---

## 1. Memory and surfaces

Contract: frozen `includes/nvbufsurface.h`, `includes/nvbufsurftransform.h`. Seam: `nvbufsurface_va.h`. Matrix: `docs/research/contracts/PORTING-MATRIX.md`.

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `NvBufSurfaceCreate` / `Destroy` / `Allocate` | 9.1 | `done · partial` | `src/libs/surface/` #42 | SYSTEM + `NVBUF_MEM_DEFAULT`/`CUDA_DEVICE` → VA+HIP. |
| `NvBufSurfaceCopy` | 9.1 | `progress · partial` | `src/libs/surface/` | HIP D2D/D2H/H2D by memtype. |
| `NvBufSurfaceMap` / `UnMap` / `GetMapParams` | 9.1 | `done · partial` | `src/libs/surface/` | Host mmap + device import-cache. |
| `NvBufSurfaceFromFd` / `Import` | 9.1 | `done · partial` | `src/libs/fdmap/` #110 #148 | FromFd looks up Create'd batches only; fdmap wrap list for external dmabuf. |
| fdmap live GBM DMABUF | 9.1 | `done · partial` | `tests/apps/fdmap_live` #148 | Test imports `/dev/dri/renderD128`. Not the gst path. [#156](https://github.com/grimen/mainstream/issues/156) |
| VA/DMABUF through mux → convert → nvinfer | 9.1 | `planned · none` | #156 | Convert/nvinfer still host-mapped GstVideoFrame. |
| `NvBufSurfaceMapCudaBuffer` (HIP ptr) | 9.1 | `done · partial` | `src/libs/surface/` | CUDA name, HIP device pointer. |
| `NvBufSurfaceSyncForCpu` / `ForDevice` | 9.1 | `done · partial` | `src/libs/surface/` | hipDeviceSynchronize / flush. |
| `NvBufSurfaceSyncGpuL2CacheForDevice` | 9.1 | `done · partial` | PORTING-MATRIX | Documented no-op (AMD L2 differs). |
| `NvBufSurfaceMapEglImage` | 9.1 | `planned · none` | PORTING-MATRIX | Today NS-v1 `UNSUPPORTED`. GPU GL interop is GBM/EGL + dmabuf import, not NVIDIA NvMM. |
| `NvBufSurfaceMapNvmmBuffer` | 9.1 | `planned · none` | PORTING-MATRIX | Frozen API. Map to the same HIP/VA pointer as `MapCudaBuffer` (NVMM name, portable surface). |
| `NvBufSurfTransform` (scale/convert) | 9.1 | `done · partial` | `src/libs/surftransform/` #94 | Host always; HIP when GPU/Default. VIC/NORMALIZE return Unsupported. |
| `NvBufSurfTransformAsync` + syncobj wait | 9.1 | `done · partial` | `abi/nvbufsurftransform.sym` | Typo alias `NvBufSurfTransfromSyncObjWait` kept. |
| `NvBufSurfTransformComposite` | 9.1 | `planned · none` | mux PORTING-NOTES | Mux still host blit; CUDA/HIP compose not wired. |
| `NvBufSurfTransformCompositeBlend` | 9.1 | `planned · none` | PORTING-MATRIX | v1.1 if time-boxed. |
| Multi-input composite blend | 9.1 | `planned · none` | PORTING-MATRIX | HIP multi-src blit; same family as tiler. |
| `NvBufSurfTransformSyncObjFromFile` | 9.1 | `planned · none` | PORTING-MATRIX | Debug aid; NS-v1. |
| Gst bufferpool (`gst_nvds_buffer_pool_*`) | 9.1 | `done · partial` | `src/libs/gst_helper/` `abi/gst_helper.sym` | Type lives in gst_helper (ABI freeze). `src/libs/bufferpool/stub.c` is a pointer. |
| `NvDsMemoryAllocator` | 9.1 | `done · partial` | `src/libs/mem_allocator/` #96 | HIP/host. |
| `nvdsxfer` / `nvdsucx` | 9.1 | `planned · none` | DS xfer/ucx plugins | HIP peer copy / dmabuf / UCX (OSS). Not NVLINK. |

---

## 2. Metadata

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `libnvds_meta` batch/frame/object/classifier/user | 9.1 | `done · full` | `src/libs/nvds_meta/` `abi/nvds_meta.sym` #20 | Clean-room; frozen `includes/nvdsmeta.h`. |
| `libnvdsgst_meta` GstBuffer attach/extract | 9.1 | `done · full` | `src/libs/nvdsgst_meta/` #21 | |
| gst helper + latency family | 9.1 | `done · partial` | `src/libs/gst_helper/` #28 #31 | Ported, not clean-room (audit correction). |
| `nvds_log` | 9.1 | `done · full` | `src/libs/nvds_logger/` #98 | syslog API. |
| Analytics metadata (`NvDsAnalyticsFrameMeta`) | 9.1 | `progress · partial` | `src/libs/analytics/` #104 | CPU geometry; gst element is slim. |
| Tracker metadata (`NvDsObjectMeta.object_id`) | 9.1 | `done · partial` | `src/libs/gstelements/nvtracker/` | NvMOT path; not NvDCF extras. |
| `NVDS_PAYLOAD_META` | 9.1 | `done · partial` | `src/libs/gstelements/msgconv/` #128 | nvmsgconv attaches payload; broker publishes when `dummy=false`. |
| `nvdsmetamux` / metainsert / metaextract | 9.1 | `planned · none` | GREEN `gst-nvdsmetamux/` `gst-nvdsmetautils/` | Fork the open plugins; SEI serialize is CPU. |
| Dewarper metadata | 9.1 | `planned · none` | `includes/` dewarp meta | Follows HIP/VA `nvdewarper`. |
| Optical-flow metadata | 9.1 | `planned · none` | `includes/` OF meta | Follows HIP `nvof`, not NvOF hardware. |

---

## 3. Inference

NVIDIA: TensorRT via `nvinfer`, Triton via `nvinferserver`. GPU ~1:1 of the infer job is `nvinfer` on MIGraphX (ONNX, not `.engine`). Custom layers are a separate developer interface (`IPlugin` / PluginFactory in frozen `includes/nvdsinfer_custom_impl.h`) that maps onto HIP/MIGraphX ops once that infer path works.

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `nvinfer` factory + INI/YAML config | 9.1 | `progress · partial` | `src/libs/gstelements/nvinfer/` #72 #87 | Fork parser reused; 142 config fixtures. DLA device keys no-op — GPU MIGraphX runs the net. |
| Dummy engine (no model) | 9.1 | `done · full` | `tests/apps/nvinfer_e2e` | PLAYING→EOS. |
| ONNX via MIGraphX (host tensors) | 9.1 | `progress · partial` | `src/libs/infer/providers/migraphx/` #46 #152 | GPU ~1:1 of `nvinfer`+TensorRT. We load ONNX, not `.engine`. `libmigraphx_c`. Host floats after HIP preproc. [#155](https://github.com/grimen/mainstream/issues/155) |
| ONNX via MIGraphX (device tensors) | 9.1 | `planned · none` | #155 | |
| NV12 HIP letterbox/scale preproc | 9.1 | `done · partial` | `nvinfer_preproc_hip.cu` #151 | CPU `sample_rgb` fallback. |
| Secondary GIE (`process-mode=2`) | 9.1 | `progress · partial` | #112 | Crops `NvDsObjectMeta` rects. |
| HIP `nvds_roi_gather` RGBA | 9.1 | `done · partial` | `src/libs/roi_gather/` #100 #112 | RGBA pitch-linear only; NV12 stays CPU crop. |
| cluster-mode 0 GroupRectangles | 9.1 | `done · partial` | `nvinfer_cluster.c` #149 | OpenCV-free; `group-threshold` parsed (0 disables). |
| cluster-mode 1 DBSCAN | 9.1 | `done · partial` | `src/libs/inferutils/` #124 | mean-cluster; minBoxes defaults to 1 (not in key list). |
| cluster-mode 2 NMS | 9.1 | `done · full` | `nvinfer_cluster.c` | |
| cluster-mode 3 ClusterHybrid+NMS | 9.1 | `done · partial` | #124 | |
| cluster-mode 4 none | 9.1 | `done · full` | `nvinfer_cluster.c` | |
| Custom bbox parsers (YOLO etc.) | 9.1 | `planned · none` | BOUNDARY GREEN `NvDsInferParseCustomFunc` | `parse-bbox-func-name` + `custom-lib-name`. Not IPlugin. YOLO test1 uses built-in parse. |
| IPlugin / PluginFactory (`NvDsInferPluginFactoryRuntimeGet`) | 9.1 | `planned · none` | frozen `includes/nvdsinfer_custom_impl.h` | Developer custom-lib, same `custom-lib-name` load. Map `nvinfer1::IPlugin` enqueue/serialize/dims onto HIP kernels + MIGraphX custom ops. Assuming GPU infer works; not “run CUDA plugin .so as-is”. |
| INT8 auto-calibration | 9.1 | `planned · none` | SPEC §4 | MIGraphX quantization is manual; TRT calibrator not portable. |
| `nvinferserver` (Triton) | 9.1 | `planned · none` | ELEMENTS.md | Optional later; Triton+TRT GPU backends are NVIDIA-shaped. |
| `nvdspreprocess` | 9.1 | `planned · none` | DS plugin doc | GREEN in NVIDIA tree; not in `src/libs/gstelements/`. |
| `nvdspostprocess` | 9.1 | `planned · none` | DS plugin doc | Same. |
| ORT + MIGraphX EP | 9.1 | `planned · none` | SPEC §4 | Park `nix develop .#ort-mgx`. Native `libmigraphx_c` is the v1 path. |

---

## 4. Stream graph

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `nvstreammux` name + classic props | 9.1 | `progress · partial` | `src/libs/gstelements/mux/` #47 | batch-size, timeout, width/height, NV12/RGBA/I420, `NvDsBatchMeta`. Host blit. |
| New mux `config-file-path` contents | 9.1 | `planned · none` | mux PORTING-NOTES | Property stored; MuxConfigParser deferred. |
| Mux HIP/CUDA batch-compose | 9.1 | `planned · none` | mux PORTING-NOTES | Largest mux gap vs T4 goldens. |
| Adaptive batching / sync-inputs NTP | 9.1 | `planned · none` | mux PORTING-NOTES | |
| Audio mux | 9.1 | `planned · none` | fork `gstnvstreammux_audio.cpp` | GStreamer audio pads; not NVIDIA-only. |
| `nvstreamdemux` | 9.1 | `progress · partial` | `gstnvstreamdemux.c` | Splits by `pad_index`; copies. Dynamic pads (DS 9.0) not claimed. |
| `nvurisrcbin` | 9.1 | `planned · none` | ELEMENTS.md | GREEN NVIDIA source; not in our gstelements. |
| `nvmultiurisrcbin` + REST | 9.1 | `planned · none` | DS plugin doc | Depends on REST server. |
| `nvdynamicsrcbin` | 9.1 | `planned · none` | DS 9.x developer preview | |
| `nvvideotestsrc` (NVMM patterns) | 9.0 | `planned · none` | DS plugin doc | Pipelines use stock `videotestsrc` today. |
| `nvreplay` | 9.1 | `planned · none` | ELEMENTS.md | |
| Smart record (`gst-nvdssr`) | 9.0 | `planned · none` | BOUNDARY GREEN | Open in NVIDIA 9.0. |
| `nvdsframeselector` | 9.1 | `planned · none` | CLOSED-SET name | Interval/gate frames; CPU identity + policy. |
| `nvdsmodelmux` | 9.1 | `planned · none` | CLOSED-SET name | Merge inference branches; metadata join, not NVIDIA HW. |
| `nvunixfdsrc` / `nvunixfdsink` | 9.1 | `planned · none` | DS unixfd plugin | memfd / dmabuf / stock unixfd. Jetson IPC test uses this; portable. |
| `nvdsudpsrc` / `nvdsudpsink` | 9.0 | `planned · none` | GREEN `gst-nvdsudp/` | Wrap `udpsrc`/`udpsink`. Rivermax GPUDirect is NVIDIA NIC — no-op that path. |

---

## 5. Convert / OSD / analytics

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `nvvideoconvert` factory + DS 9.1 props | 9.1 | `progress · partial` | `src/libs/gstelements/videoconvert/` #43 #64 | Closed in NVIDIA; clean-room here. HIP → VA VPP → host. |
| HIP RGBA ↔ NV12, NV12↔NV12, scale | 9.1 | `done · partial` | `convert_hip.cu` #108 | BT.601 limited matching host. Still maps GstVideoFrame (H2D/D2H). |
| HIP I420 / BGRx / RGB / BGR / GRAY8 / flip 1–7 | 9.1 | `done · partial` | #137 #139 #147 | Host convert.c already had formats. |
| HIP scratch reuse (no malloc per frame) | 9.1 | `done · partial` | #153 `a4827cf` | Grow-only size-keyed. Does not remove H2D/D2H. |
| Device-resident frames (no per-frame H2D/D2H) | 9.1 | `planned · none` | #154 | Mux → convert → nvinfer still host-mapped. |
| UYVY (8-bit 4:2:2) | 9.0 | `planned · none` | DS 9.0 release notes | NVIDIA x86/dGPU; we have not claimed it. |
| `nvdsosd` CPU bbox/text | 9.1 | `done · partial` | `src/libs/gstelements/osd/` #45 | SPEC: Cairo/CPU path is v1. |
| `nvdsosd` HIP bbox `process-mode=1` | 9.1 | `done · partial` | `osd_gpu.cpp` #90 #120 | `HIP_ARCHITECTURES` gfx1100;gfx1103. |
| GPU text / glyph atlas | 9.1 | `planned · none` | SPEC § OSD | Explicitly deferred. |
| `nveglglessink` factory (host fallback) | 9.1 | `done · partial` | `src/libs/gstelements/eglsink/` #66 #79 | GstBin over waylandsink / autovideosink / fakesink. Not NVIDIA EGL/NvMM. |
| `nvdsanalytics` ROI / overcrowding | 9.1 | `progress · partial` | `src/libs/analytics/` #104 #135 | GREEN CPU port; live EOS. Gst element exposes unique-id/enable. |
| `nvdsanalytics` line-crossing / direction | 9.1 | `progress · partial` | `nvds_analytics.cpp` | Present in lib; not fully live-tested as a product claim. |
| `nvdewarper` element | 9.1 | `planned · none` | BOUNDARY | Element open; **core** `libnvds_dewarper.so` closed. |
| `nvdewarper` core | 9.1 | `planned · none` | CLOSED-SET | NVIDIA core is closed CUDA. GPU ~1:1 is a HIP/VA dewarp kernel (not written). |
| `nvmultistreamtiler` | 9.1 | `planned · none` | apps use this name | HIP/VA grid composite (or `compositor`). Closed NVIDIA tiler not required. |
| `nvblender` | 9.1 | `planned · none` | CLOSED-SET name | HIP blend / `compositor`. |
| `nvsegvisual` | 9.1 | `planned · none` | DS plugin doc | Mask overlay; same family as `nvdsosd` display-mask. |
| `nvof` / `nvofvisual` | 9.1 | `planned · none` | videotemplate OF note | HIP optical flow (DIS/Farneback/RAFT), not NVIDIA OF SDK hardware. |
| `nv3dsink` | 9.0 | `planned · none` | apps pick vs eglsink | Same host bin as `nveglglessink` (wayland/glimagesink/fakesink). |
| `nvdsvideotemplate` / `dsexample` | 9.1 | `planned · none` | GREEN in-tree | Custom-lib templates. VPI matching is OpenCV/HIP inside the template, not VPI. |
| DS3D `nvds3dfilter` / bridge / mixer | 9.1 | `planned · none` | open yaml plugins | HIP/CPU point-cloud filters; not NVIDIA-only silicon. |

---

## 6. Codecs

NVIDIA path is NVDEC/NVENC behind `nvv4l2*`. We keep the names; backends are VA / libav / x264.

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `nvv4l2decoder` factory + DS props | 9.1 | `progress · partial` | `src/libs/gstelements/v4l2dec/` #70 | vah264/h265/av1/jpeg → avdec → dummy NV12. Unmapped NVIDIA props are no-ops. |
| VA decode as default gst path | 9.1 | `planned · none` | #157 | VCN/VA is the GPU/media-engine ~1:1 of NVDEC. Not yet the gst zero-copy path. |
| `nvv4l2h264enc` / `h265enc` / `h26xenc` | 9.1 | `progress · partial` | `src/libs/gstelements/v4l2enc/` #48 #53 | vah264enc → x264/x265 → dummy Annex-B. Savant needs `nvv4l2h26xenc`. VCN encode is the GPU ~1:1 of NVENC. |
| `nvjpegdec` / `nvjpegenc` | 9.1 | `planned · none` | DS plugin doc | Closed NVIDIA JPEG. GPU JPEG is VA `vajpegdec` / host jpeg; not this name yet. |
| `nvimagedec` / `nvimageenc` | 9.0 | `planned · none` | BOUNDARY GREEN | Open-sourced in DS 9.0; not in our gstelements. |
| `nvarguscamerasrc` | 9.1 | `planned · none` | frozen `nvds_parse_nvarguscamerasrc` | Same pattern as `nvv4l2decoder`: keep factory name + `sensor-id` / `sensor-mode` / WB/exposure. Backend is `v4l2src` or libcamera (`/dev/videoN`), not libargus. Unmapped ISP props are no-ops. Output into mux as raw/VA, not Jetson NVMM. |

---

## 7. Tracking

NvMOT ABI is open. `libnvds_nvmultiobjecttracker.so` (NvDCF) is closed and replaced, not ported.

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `nvtracker` element (`ll-lib-file`) | 9.1 | `done · partial` | `src/libs/gstelements/nvtracker/` #78 | DS 9.1 names. |
| NvMOT ABI | 9.1 | `done · full` | `includes/nvdstracker.h` #25 | Frozen header. |
| IOU tracker | 9.1 | `done · full` | `src/libs/tracker/iou/` `abi/nvmot_iou.sym` | |
| SORT | 9.1 | `done · full` | `src/libs/tracker/sort/` #44 | Open algorithm; not NVIDIA NvSORT binary. |
| ByteTrack | 9.1 | `done · full` | `src/libs/tracker/bytetrack/` #44 | MIT path; boxmot GPL avoided (`TRACKER-LICENSES.md`). |
| NvDCF | 9.1 | `planned · none` | SPEC §5 CLOSED-SET | NVIDIA blob is closed. GPU ~1:1 is a HIP visual tracker (correlation / ReID) behind NvMOT — not written. |
| NvDeepSORT ReID | 9.1 | `planned · none` | DS tracker doc | ReID via `InferenceProvider` on GPU; not shipped. |
| MaskTracker | 9.0 | `planned · none` | DS 9.0 notes | GPU seg+track is implementable; NVIDIA preview stack is closed. |
| Sub-batching / REST config reload | 9.1 | `planned · none` | DS tracker doc | |

---

## 8. Messaging

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `nvmsgconv` element | 9.1 | `done · partial` | `src/libs/gstelements/msgconv/` #114 | Minimal snprintf JSON (`objectId`, `classId`, `frameId`, `bbox`). |
| DeepStream protobuf / json-glib schemas | 9.1 | `planned · none` | DS msgconv doc | |
| `nvmsgbroker` mem: / file: | 9.1 | `done · full` | `src/libs/nvmsgbroker/` #116 | BaseSink (cannot chain fakesink). |
| kafka:// adapter (compile) | 9.1 | `done · partial` | `msgapi_kafka.c` #116 | Optional pkg-config `rdkafka`. |
| redis:// adapter (compile) | 9.1 | `done · partial` | `msgapi_redis.c` | Optional `hiredis`. |
| kafka/redis live roundtrip | 9.1 | `progress · none` | #146 #158 | Tests SKIP without broker or libs. Must not FAIL. |
| AMQP adapter | 9.1 | `planned · none` | DS msgbroker doc | GREEN in NVIDIA tree. |
| MQTT adapter | 9.1 | `planned · none` | DS msgbroker doc | |
| Azure IoT adapter | 9.1 | `planned · none` | DS msgbroker doc | |
| dummy-payload live EOS | 9.1 | `done · full` | `tests/apps/nvmsg_live` #118 | |
| pipeline-live (mux → infer → osd → msgconv → broker) | 9.1 | `done · partial` | `tests/apps/pipeline_live` #126 | Test-only dir. |

---

## 9. Apps and bindings

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `deepstream-test1` dummy EOS | 9.1 | `done · partial` | `tests/apps/sample_test1` #136 | Unmodified `deepstream_test1_app.c`. Dummy still 0 objects. |
| `deepstream-test1` YOLO objects>0 | 9.1 | `done · partial` | #152 | `person_clip.jpg`; max 14 on 7900 XT. SKIP without onnx/MGX. |
| test1 via yaml parser | 9.1 | `done · partial` | `tests/apps/test1_yml` #122 | videotestsrc → mux → nvinfer → osd → convert → fakesink. |
| `deepstream-test2` (PGIE+tracker+SGIE) | 9.1 | `done · partial` | `tests/apps/test2_e2e` #86 | nvinfer + nvtracker + osd e2e, not unmodified app.c. |
| `deepstream-test3` multi-URI | 9.1 | `planned · none` | DS sample apps | Needs urisrcbin. |
| `deepstream-test4` IoT | 9.1 | `progress · partial` | pipeline-live | Shape covered; not unmodified test4. |
| `deepstream-test5` / `deepstream-app` | 9.1 | `planned · none` | SPEC §2.3 | Phase 4 exit criterion. |
| `NvDsYamlParser` | 9.1 | `done · partial` | `src/libs/yml_parser/` #92 | YAML groups → GObject props; unknown keys skipped. |
| nvinfer e2e encode | 9.1 | `done · partial` | `tests/apps/nvinfer_e2e` | Profile=7 High444; this tree’s x264enc rejects baseline until #66. |
| T4 NVIDIA golden corpus | 9.1 | `planned · none` | #7 | Parked; not this GPU. |

---

## 10. REST / IoT / observability

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `nvds_rest_server` `/api/v1` | 9.1 | `planned · none` | DS_RestServer.html | Open in NVIDIA tree (`libs/nvds_rest_server`). |
| REST: stream add/remove | 9.1 | `planned · none` | DS_RestServer.html | |
| REST: nvinfer/tracker/analytics reload | 9.0 | `planned · none` | DS 9.0 notes | |
| OpenTelemetry exporters | 9.0 | `planned · none` | DS 9.0 notes | Third-party OSS, not NVIDIA-closed. |
| Prometheus exporters | 9.0 | `planned · none` | DS 9.0 notes | Same. |
| Kafka bidirectional / SASL / TLS | 9.1 | `planned · none` | DS_IoT.html | |
| NMOS (`NvDsNmos`) | 9.1 | `planned · none` | NVIDIA tree libs/nvdsnmos | AMWA IS-04/05 is open; implement with OSS NMOS stacks. |

---

## 11. Python / Service Maker

| Feature | DS | Status | Evidence | Notes |
|---|---|---|---|---|
| `pyds_lite` ctypes + shim | 9.1 | `progress · partial` | `src/bindings/pyds_lite/` #26 #50 | Subset. Official pyds is **deprecated** in DS 9.1. |
| `pyds_lite` live probe | 9.1 | `done · partial` | `tests/apps/pyds_lite_live` #106 | mux → nvinfer → osd; NvDsBatchMeta on src. |
| Official `pyds` | 9.1 | `planned · none` | DS 9.1 notes | Deprecated; NVIDIA points at pyservicemaker. |
| pyservicemaker C++/Python | 9.0 | `planned · none` | BOUNDARY deferred | DS 9.0 apps (action recognition, smart record, test5 Flow API). |

---

## 12. OUT-v1 (not wrapping)

Only NVIDIA products, removed APIs, or sample-app zoos — not gst element names that have a portable backend. Element wraps live in sections 1–11.

| Feature | DS | Status | Why not a wrap |
|---|---|---|---|
| Graph Composer / GFX | 8.0 | `out-v1` | Deprecated NVIDIA GUI since DS 8.0. Not a runtime element. (Also listed in §11.) |
| Sparse4D / V2X / BEVFusion **apps** | 9.0 | `out-v1` | Sample apps. DS3D *elements* are planned in §5. |
| Audio ASR / TTS plugins | 8.0 | `out-v1` | NVIDIA **removed** the DeepStream API; they point at RIVA. No gst name to wrap. |
| `deepstream_libraries` (CVCUDA / NvImageCodec / PyNvVideoCodec) | 9.1 | `out-v1` | Separate NVIDIA Python/CV bundle, own licenses. JPEG/video is VA/`nvimage` in §6. |
| Inference Builder / vLLM Cosmos **plugin app** | 9.0 | `out-v1` | NVIDIA reference microservice. vLLM itself is OSS if we want it later; not a DS gst contract. |
| TAO 6.0 sample zoo as a product | 9.0 | `out-v1` | We do not ship TAO. Models enter as ONNX on `nvinfer`. |

---

## 13. Near-impossible (no GPU ~1:1)

Empty. NVIDIA file formats and closed blobs of a feature that already has a GPU ~1:1 (ONNX+MIGraphX for infer, VCN for decode, HIP for trackers) are notes on that feature, not their own row.

---

## Update

```bash
.grok/skills/deepstream-parity/scripts/dump-deepstream-docs.sh --version 9.1 --tag v9.1.0
# then rescore this file; see .grok/skills/deepstream-parity/SKILL.md
```

Do not vendor NVIDIA HTML into git. Do not dump EULA binaries.
