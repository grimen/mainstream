# PARITY ↔ GitHub issues

Historical issue allocation map for `docs/PARITY.md` on `grimen/mainstream` (initial split 2026-09-21). The tables below include stories since closed or rescored; use `docs/PARITY.md` and the project board for current completeness and issue state.
**Refs #55** (meta, stays open). Do not duplicate #154–#158.

Labels: `epic`, `story`, `parity`, plus **P0–P3**. Implementation worktrees still use `packet`.

Board: [users/grimen/projects/4](https://github.com/users/grimen/projects/4). Its live status, rather than this allocation map, shows current work.

## Priority (not RICE)

Pipeline-unblock class on GitHub issues only — not a score on PARITY leaves. Effort stays S/M/L/XL. Box=n stays parked. Dependencies are a sequence inside a class.

| Pri | Meaning | Pick next when |
|---|---|---|
| **P0** | GPU spine. Without it the core graph is still host-copy or software-encode. | Always, in DAG order, before new P1 packets that share convert/mux/nvinfer. |
| **P1** | Unmodified-app / developer contract on this box. | After current P0 land, or in parallel when ownership does not collide with the spine. |
| **P2** | Named DeepStream surface, not on the critical path. | When P0/P1 queue is empty or a CPU packet can run beside a GPU spine packet. |
| **P3** | Later / parked / Phase 4 exit / huge new stack. | Do not spawn unless explicitly asked. |

Within a class: hard blockers first, then smaller Effort. Epics are not labeled; they inherit the highest open child. #9 and #33 are closed. #55 stays open as the pre-release gate, not a P0–P3 story.

P0 spine (#154 → #156 → #155 → #157) is **closed**. #9 and #33 are closed. Target is `done · full` on this box. The initial split filed 91 remainder stories (#300–#390); later merges and the 2026-09-25 epic audit changed their open/closed states. Grouped remainders #286–#297 are closed (superseded). New packet branches come from `main`.

## Epics

| Epic | PARITY | Initial highest | Filed leaf stories (historical) |
|---:|---|---|---|
| [#169](https://github.com/grimen/mainstream/issues/169) | §1 Memory | P1 | #300–#315 (16) · #279 MapNvmm |
| [#170](https://github.com/grimen/mainstream/issues/170) | §2 Metadata | P2 | #316–#320 (5) |
| [#171](https://github.com/grimen/mainstream/issues/171) | §3 Inference | P1 | #321–#332 (12) |
| [#172](https://github.com/grimen/mainstream/issues/172) | §4 Stream graph | P0 | #333–#345 (13) · #281 mux NTP · #753 file-loop EOS |
| [#173](https://github.com/grimen/mainstream/issues/173) | §5 Convert/OSD/analytics | P0 | #346–#359 (14) · #280 UYVY · #754 tee residency |
| [#174](https://github.com/grimen/mainstream/issues/174) | §6 Codecs | P0 | #360–#365 (6) · #752 NVMM caps · #755 jpegdec |
| [#175](https://github.com/grimen/mainstream/issues/175) | §7 Tracking | P2 | #366–#369 (4) |
| [#176](https://github.com/grimen/mainstream/issues/176) | §8 Messaging | P2 | #370–#375 (6) |
| [#177](https://github.com/grimen/mainstream/issues/177) | §9 Apps | P2 | #376–#379 (4) · #282 same-shape test3 · #534 unmodified test3 · #7 T4 |
| [#178](https://github.com/grimen/mainstream/issues/178) | §10 REST/IoT | P2 | #380–#384 (5) |
| [#179](https://github.com/grimen/mainstream/issues/179) | §11 Python | P1 | #385–#386 (2) · #283 official pyds · #764–#767 unmodified python apps |
| [#180](https://github.com/grimen/mainstream/issues/180) | §12 DeepStream Libraries | P2 | #387–#390 (4) |

## Open holes (2026-10-05)

| Pri | Issue | Effort | Box | AMD |
|---|---:|---|---|---|
| P3 | [#7](https://github.com/grimen/mainstream/issues/7) T4 goldens | XL | **n** | not this PC |
| P2 | [#463](https://github.com/grimen/mainstream/issues/463) anomaly app | M | gpu | unmodified `reference_apps/anomaly`; harness not merged |
| P3 | [#475](https://github.com/grimen/mainstream/issues/475) hardware-bound tracking | — | **n** | children #760 #761 #762 #763 |

## Unmodified app bar (2026-10-05)

Every program under `sample_apps`, `reference_apps`, and `tao_apps` runs unchanged, then `deepstream_python_apps` runs unchanged. Closed stories #431–#474 are not reopened. These are the new stories:

| Pri | Issue | Parent | Effort | Box | Title |
|---|---:|---:|---|---|---|
| P0 | #752 | #174 | M | gpu | `nvv4l2decoder` advertises `memory:NVMM` |
| P0 | #753 | #172 | S | gpu | `nvurisrcbin` file-loop still emits EOS |
| P0 | #754 | #173 | M | gpu | stock tee stays on NVMM |
| P1 | #755 | #174 | S | gpu | `nvjpegdec` for the stock image-decode app |
| P1 | #756 | #427 | S | cpu | appsink EOS matches the stock callback |
| P1 | #757 | #427 | L | gpu | upstream `deepstream-app` and test5 |
| P1 | #758 | #427 | L | cpu | stock app link, no per-test CUDA/TRT stub |
| P1 | #759 | #427 | M | cpu | revert eight in-tree app edits (blocked on #752–#755) |
| P3 | #760 | #427 | M | n | RealSense depth camera |
| P3 | #761 | #427 | L | n | multi-GPU NVLink |
| P3 | #762 | #427 | XL | gpu | lidar sensor-fusion app |
| P3 | #763 | #427 | XL | n | vLLM plugin sample |
| P1 | #764 | #179 | M | gpu | python samples, no caps hook (blocked on #752) |
| P2 | #765 | #179 | S | cpu | `platform_info.py` CUDA query |
| P2 | #766 | #179 | M | gpu | redaction, RTSP-in-out, segmask |
| P3 | #767 | #179 | L | gpu | CuPy imagedata sample |
| P1 | #770 | #427 | L | gpu | every `tao_apps` program, unmodified (blocked on #758, #769) |
| P2 | #769 | #427 | M | gpu | nvOCDR C and Python apps |

#179 was reopened for #764–#767. #177 stays open for #7 and the test1–test5 progress rows.

Process (not PARITY leaves): [#55](https://github.com/grimen/mainstream/issues/55) deep-review gate. #9 and #33 are closed. Epics open for this bar: #172 (#753), #173 (#754), #174 (#752, #755), #177 (#7), #179 (#764–#767), #427 (#463, #475, #756–#763, #769, #770).

## Spec gaps after the 2026-10-05 docs/source rescore

These leaves are `done · partial` in `docs/PARITY.md`. The closed stories are not reopened, and this pass did not file replacements. CV-CUDA exclusions stay unfiled as a set (`OPERATOR_CENSUS.md`), not one issue per operator.

| Leaf | Effort | Box | Gap |
|---|---|---|---|
| `NvBufSurfaceGetDeviceInfo` | S | cpu | returns unknown driver/platform; no probe |
| `nvstreammux` classic props | S | gpu | six old-mux Gst properties absent (also absent from Apache `gst-nvmultistream2`) |
| New mux config FPS keys | S | cpu | parsed, not applied: overall max/min fps, max-fps-control, per-source fps |
| `nvmultistreamtiler` | S | gpu | `square-seq-grid` not installed |
| `nvv4l2decoder` | S | gpu | SEI type 5, `sei-uuid`, full-frame, frame-type stored unread |
| NvDCF | M | gpu | bbox unclipping and target re-association absent |
| `nvmsgbroker` | S | cpu | `comp-id`, `new-api`, `sleep-time` absent |
| DS3D filter / bridge / mixer | L | gpu | alignment, depth2point, video databridge, multisensor mixer not loaded |
| `nvinferserver` | M | gpu | local ONNX; `grpc.url` is a health probe |
| CV-CUDA | XL | gpu | public operator index outside the HWC census |
| PyNvVideoCodec | M | gpu | HEVC, AV1, device frames, ThreadedDecoder |

## Current `planned` / `progress` leaves

The only `planned` element leaf is T4 goldens in §9 ([#7](https://github.com/grimen/mainstream/issues/7)). Counted `progress · partial` leaves are test1 (both rows), test2, test3, test4, and test5 / `deepstream-app` (#757, #758). #279, #280, #281, #282, #283, #534, and #300–#390 stay closed. App-table gaps are #463, #752–#767, #769, and #770, recorded in PARITY §9 and not in the 145.

## Filed remainder story index (`done · partial` → `done · full`)

Historical roster from the 2026-09-21 split. The issues below are closed. The 2026-10-05 docs/source rescore moved some of those surfaces back to `done · partial` in PARITY without reopening them. #286–#297 stay closed as superseded. Do not treat this table as the open set.

| Pri | Issue | Parent | Effort | Box | Title |
|---|---:|---:|---|---|---|
| P1 | #300 | #169 | S | gpu | NvBufSurfaceCreate / Destroy / Allocate |
| P1 | #301 | #169 | S | gpu | NvBufSurfaceCopy |
| P1 | #302 | #169 | S | gpu | NvBufSurfaceMap / UnMap / GetMapParams |
| P1 | #303 | #169 | S | gpu | NvBufSurfaceFromFd / Import |
| P1 | #304 | #169 | S | gpu | fdmap live GBM DMABUF |
| P1 | #305 | #169 | M | gpu | VA/DMABUF through mux → convert → nvinfer |
| P1 | #306 | #169 | S | gpu | NvBufSurfaceMapCudaBuffer (HIP ptr) |
| P1 | #307 | #169 | S | gpu | NvBufSurfaceSyncForCpu / ForDevice |
| P1 | #308 | #169 | S | gpu | NvBufSurfaceMapEglImage |
| P1 | #309 | #169 | S | gpu | NvBufSurfTransform (scale/convert) |
| P1 | #310 | #169 | M | gpu | NvBufSurfTransformComposite |
| P1 | #311 | #169 | M | gpu | NvBufSurfTransformCompositeBlend |
| P1 | #312 | #169 | M | gpu | Multi-input composite blend |
| P1 | #313 | #169 | S | cpu | NvBufSurfTransformSyncObjFromFile |
| P1 | #314 | #169 | S | gpu | Gst bufferpool |
| P1 | #315 | #169 | M | gpu | nvdsxfer / nvdsucx |
| P2 | #316 | #170 | S | cpu | gst helper + latency family |
| P2 | #317 | #170 | S | cpu | Analytics metadata |
| P2 | #318 | #170 | S | cpu | nvdsmetamux / metainsert / metaextract |
| P2 | #319 | #170 | S | gpu | Dewarper metadata |
| P2 | #320 | #170 | S | gpu | Optical-flow metadata |
| P1 | #321 | #171 | S | gpu | nvinfer factory + INI/YAML |
| P1 | #322 | #171 | S | gpu | ONNX MIGraphX host tensors |
| P1 | #323 | #171 | M | gpu | ONNX MIGraphX device tensors |
| P1 | #324 | #171 | S | gpu | Secondary GIE |
| P1 | #325 | #171 | S | gpu | HIP nvds_roi_gather RGBA |
| P1 | #326 | #171 | S | cpu | Custom bbox parsers |
| P1 | #327 | #171 | L | gpu | IPlugin / PluginFactory |
| P1 | #328 | #171 | M | gpu | INT8 auto-calibration |
| P1 | #329 | #171 | L | gpu | nvinferserver |
| P1 | #330 | #171 | M | gpu | nvdspreprocess |
| P1 | #331 | #171 | M | gpu | nvdspostprocess |
| P1 | #332 | #171 | M | gpu | ORT + MIGraphX EP |
| P1 | #333 | #172 | M | gpu | nvstreammux classic props |
| P1 | #334 | #172 | S | cpu | mux config-file-path |
| P1 | #335 | #172 | M | gpu | Mux HIP batch-compose |
| P1 | #336 | #172 | S | cpu | Audio mux |
| P1 | #337 | #172 | S | cpu | nvstreamdemux |
| P1 | #338 | #172 | S | cpu | nvurisrcbin |
| P1 | #339 | #172 | M | cpu | nvmultiurisrcbin + REST |
| P1 | #340 | #172 | S | cpu | nvdynamicsrcbin |
| P1 | #341 | #172 | S | gpu | nvvideotestsrc |
| P1 | #342 | #172 | S | cpu | nvreplay |
| P1 | #343 | #172 | M | cpu | smart record gst-nvdssr |
| P1 | #344 | #172 | S | cpu | nvdsmodelmux |
| P1 | #345 | #172 | S | gpu | nvunixfdsrc/sink |
| P1 | #346 | #173 | M | gpu | nvvideoconvert factory |
| P1 | #347 | #173 | M | gpu | Device-resident frames |
| P1 | #348 | #173 | S | gpu | nvdsosd HIP bbox |
| P1 | #349 | #173 | M | gpu | GPU text / glyph atlas |
| P1 | #350 | #173 | S | gpu | nveglglessink |
| P1 | #351 | #173 | S | gpu | nvdsanalytics ROI |
| P1 | #352 | #173 | S | cpu | nvdsanalytics line-crossing |
| P1 | #353 | #173 | M | gpu | nvdewarper core |
| P1 | #354 | #173 | M | gpu | nvmultistreamtiler |
| P1 | #355 | #173 | S | gpu | nvblender |
| P1 | #356 | #173 | S | gpu | nvsegvisual |
| P1 | #357 | #173 | L | gpu | nvof / nvofvisual |
| P1 | #358 | #173 | S | gpu | nvdsvideotemplate / dsexample |
| P1 | #359 | #173 | L | gpu | DS3D |
| P1 | #360 | #174 | S | gpu | nvv4l2decoder |
| P1 | #361 | #174 | M | gpu | VA decode default |
| P1 | #362 | #174 | S | gpu | nvv4l2enc |
| P1 | #363 | #174 | S | gpu | nvjpegdec/enc |
| P1 | #364 | #174 | S | gpu | nvimagedec/enc |
| P1 | #365 | #174 | S | cpu | nvarguscamerasrc |
| P2 | #366 | #175 | S | gpu | NvDCF |
| P2 | #367 | #175 | M | gpu | NvDeepSORT ReID |
| P2 | #368 | #175 | L | gpu | MaskTracker |
| P2 | #369 | #175 | S | cpu | tracker sub-batch / REST reload |
| P2 | #370 | #176 | S | cpu | nvmsgconv |
| P2 | #371 | #176 | S | cpu | protobuf / json-glib schemas |
| P2 | #372 | #176 | S | cpu | kafka/redis live |
| P2 | #373 | #176 | S | cpu | AMQP adapter |
| P2 | #374 | #176 | S | cpu | MQTT adapter |
| P2 | #375 | #176 | S | cpu | Azure IoT adapter |
| P2 | #376 | #177 | S | cpu | deepstream-test2 |
| P2 | #377 | #177 | S | cpu | deepstream-test4 |
| P2 | #378 | #177 | L | cpu | deepstream-test5 / deepstream-app |
| P2 | #379 | #177 | S | cpu | NvDsYamlParser |
| P2 | #380 | #178 | S | cpu | nvds_rest_server /api/v1 |
| P2 | #381 | #178 | S | cpu | REST nvinfer/tracker/analytics reload |
| P2 | #382 | #178 | S | cpu | OpenTelemetry exporters |
| P2 | #383 | #178 | S | cpu | Kafka SASL/TLS leftover |
| P2 | #384 | #178 | M | cpu | NMOS |
| P2 | #385 | #179 | M | cpu | pyds_lite ctypes |
| P2 | #386 | #179 | L | cpu | pyservicemaker |
| P2 | #387 | #180 | S | cpu | meta-wheel import names |
| P2 | #388 | #180 | L | gpu | CV-CUDA |
| P2 | #389 | #180 | M | gpu | nvImageCodec |
| P2 | #390 | #180 | M | gpu | PyNvVideoCodec |

Docs packets: [#278](https://github.com/grimen/mainstream/issues/278) rescore · [#285](https://github.com/grimen/mainstream/issues/285) grouped remainders (superseded) · [#299](https://github.com/grimen/mainstream/issues/299) per-leaf split.

## Shipped (closed packets — do not reopen)

Close comments point at PARITY + parent epic. The original #300–#390 remainder split is historical; current open work and scores are in PARITY and on the board. #286–#297 closed as superseded.

| PARITY (shipped subset) | Closed issue | Notes |
|---|---:|---|
| libnvds_meta done · full | #20 | |
| libnvdsgst_meta done · full | #21 | |
| NvMOT IOU done · full | #25 | |
| NvBufSurface VA/HIP | #42 | remainder MapNvmm #279 |
| SORT + ByteTrack done · full | #44 | |
| nvdsosd CPU | #45 | remainder GPU text shipped #187 |
| mux/demux host | #47 | remainder HIP #181; NTP #281 |
| nvv4l2enc | #48 | remainder #157 |
| nvv4l2decoder | #70 | remainder #157 |
| nvinfer MIGraphX + dummy + NMS/none | #72 | remainder #155 |
| nvtracker element | #78 | |
| test2 e2e | #86 | |
| OSD HIP bbox | #90 | |
| NvDsYamlParser | #92 | |
| NvBufSurfTransform | #94 | remainder #181 #185 #272 |
| NvDsMemoryAllocator | #96 | |
| nvds_log done · full | #98 | |
| HIP roi_gather | #100 | |
| nvdsanalytics | #104 | |
| pyds_lite live | #106 | remainder #206 |
| HIP convert formats | #108 #137 #139 #147 | remainder UYVY #280 |
| fdmap | #110 #148 | remainder #156 |
| nvmsgconv JSON | #114 | remainder #201 |
| nvmsgbroker mem/file done · full | #116 | remainder #158 |
| dummy payload EOS done · full | #118 | |
| test1 yml | #122 | |
| DBScan cluster 1/3 | #124 | |
| NVDS_PAYLOAD_META | #128 | |
| test1 dummy EOS | #136 | |
| cluster-mode 0 groupRect | #149 | |
| NV12 HIP preproc | #151 | |
| test1 YOLO objects | #152 | |
| HIP scratch reuse | #153 | remainder #154 |
| device-resident HIP | #154 | |
| MIGraphX device tensors | #155 | |
| VA/DMABUF gst path | #156 | |
| VA decode/encode | #157 | |
| kafka/redis live | #158 | |
| Mux HIP batch-compose + config-file | #181 | remainder NTP #281 |
| nvurisrcbin | #182 | |
| nvmultiurisrcbin + REST | #183 | |
| nvdewarper | #184 | |
| nvmultistreamtiler | #185 | |
| nvblender + nvsegvisual | #186 | |
| GPU OSD text | #187 | |
| nvof | #188 | |
| DS3D | #189 | |
| IPlugin HIP | #190 | |
| nvdspreprocess + nvdspostprocess | #191 | |
| custom bbox parsers | #192 | |
| INT8 MIGraphX | #193 | |
| nvinferserver | #194 | |
| NvDCF | #195 | |
| NvDeepSORT | #196 | |
| MaskTracker | #197 | |
| nvarguscamerasrc | #198 | |
| jpeg/image elements | #199 | |
| AMQP/MQTT/Azure | #200 | |
| msgconv protobuf | #201 | |
| unixfd + udp | #202 | |
| nvds_rest_server | #203 | |
| OTel + Prometheus | #204 | |
| NMOS | #205 | |
| pyds_lite completeness | #206 | remainder official pyds #283 |
| pyservicemaker | #207 | |
| deepstream-app / test5 | #208 | remainder test3 #282 |
| CV-CUDA | #209 | |
| nvImageCodec | #210 | |
| PyNvVideoCodec | #211 | |
| metamux / metainsert / metaextract | #212 | |
| nvdsxfer / nvdsucx | #213 | |
| MapEglImage | #214 | |
| nvdynamicsrcbin | #258 | |
| nvvideotestsrc | #259 | |
| nvreplay | #260 | |
| smart record gst-nvdssr | #261 | |
| nvdsframeselector + nvdsmodelmux | #262 | |
| mux audio pads | #268 | |
| nvdsvideotemplate / dsexample | #269 | |
| nv3dsink alias | #270 | |
| Kafka SASL/TLS + consume | #271 | |
| NvBufSurfTransformCompositeBlend | #272 | |

cluster-mode 2 NMS and cluster-mode 4 none are covered by #72 (no extra issue).

## OUT-v1

No issues (not wrapping): Graph Composer, Sparse4D/V2X/BEVFusion apps, ASR/TTS, Inference Builder/Cosmos app, TAO zoo.
