# PARITY ↔ GitHub issues

Map of `docs/PARITY.md` to epics/stories on `grimen/mainstream`. Grouped stories, not one issue per leaf.
**Refs #55** (meta, stays open). Do not duplicate #154–#158.

Labels: `epic`, `story`, `parity`, plus **P0–P3**. Implementation worktrees still use `packet`.

Board: [users/grimen/projects/4](https://github.com/users/grimen/projects/4). Closed stories are **Done**. Open remainder + process gates are the left column.

## Priority (not RICE)

Pipeline-unblock class on GitHub issues only — not a score on PARITY leaves. Effort stays S/M/L/XL. Box=n stays parked. Dependencies are a sequence inside a class.

| Pri | Meaning | Pick next when |
|---|---|---|
| **P0** | GPU spine. Without it the core graph is still host-copy or software-encode. | Always, in DAG order, before new P1 packets that share convert/mux/nvinfer. |
| **P1** | Unmodified-app / developer contract on this box. | After current P0 land, or in parallel when ownership does not collide with the spine. |
| **P2** | Named DeepStream surface, not on the critical path. | When P0/P1 queue is empty or a CPU packet can run beside a GPU spine packet. |
| **P3** | Later / parked / Phase 4 exit / huge new stack. | Do not spawn unless explicitly asked. |

Within a class: hard blockers first, then smaller Effort. Epics are not labeled; they inherit the highest open child. #9 (A8) is a role. #33/#55 are a pre-release gate, not P0–P3.

P0 spine (#154 → #156 → #155 → #157) is **closed**. Target is `done · full` on this box. Closed packets stay closed; remainder of `done · partial` is a **new** story per epic (#286–#297).

## Epics

| Epic | PARITY | Highest | Open stories |
|---:|---|---|---|
| [#169](https://github.com/grimen/mainstream/issues/169) | §1 Memory | P1 | #286 remainder-to-full · #279 MapNvmmBuffer |
| [#170](https://github.com/grimen/mainstream/issues/170) | §2 Metadata | P2 | #287 remainder-to-full |
| [#171](https://github.com/grimen/mainstream/issues/171) | §3 Inference | P1 | #288 remainder-to-full |
| [#172](https://github.com/grimen/mainstream/issues/172) | §4 Stream graph | P1 | #289 remainder-to-full · #281 mux NTP |
| [#173](https://github.com/grimen/mainstream/issues/173) | §5 Convert/OSD/analytics | P1 | #290 remainder-to-full · #280 UYVY |
| [#174](https://github.com/grimen/mainstream/issues/174) | §6 Codecs | P1 | #291 remainder-to-full |
| [#175](https://github.com/grimen/mainstream/issues/175) | §7 Tracking | P2 | #292 remainder-to-full |
| [#176](https://github.com/grimen/mainstream/issues/176) | §8 Messaging | P2 | #293 remainder-to-full |
| [#177](https://github.com/grimen/mainstream/issues/177) | §9 Apps | P2 | #294 remainder-to-full · #282 test3 · #7 T4 (P3, Box=n) |
| [#178](https://github.com/grimen/mainstream/issues/178) | §10 REST/IoT | P2 | #295 remainder-to-full |
| [#179](https://github.com/grimen/mainstream/issues/179) | §11 Python | P2 | #296 remainder-to-full · #283 official pyds (P3) |
| [#180](https://github.com/grimen/mainstream/issues/180) | §12 DeepStream Libraries | P2 | #297 remainder-to-full |

## Open holes (reuse)

| Pri | Issue | Effort | Box | AMD |
|---|---:|---|---|---|
| P3 | [#7](https://github.com/grimen/mainstream/issues/7) T4 goldens | XL | **n** | not this PC |

Process (not PARITY leaves): [#9](https://github.com/grimen/mainstream/issues/9) A8 continuous · [#33](https://github.com/grimen/mainstream/issues/33) / [#55](https://github.com/grimen/mainstream/issues/55) Claude-lane deep review gate.

## Open stories — still `planned` / `progress`

| Pri | Issue | Parent | Effort | Box | Title |
|---|---:|---:|---|---|---|
| P2 | #279 | #169 | S | gpu | NvBufSurfaceMapNvmmBuffer alias of MapCudaBuffer |
| P2 | #280 | #173 | S | gpu | UYVY HIP convert (8-bit 4:2:2) |
| P2 | #281 | #172 | M | cpu | mux adaptive-batching + sync-inputs NTP pacing |
| P2 | #282 | #177 | M | cpu | deepstream-test3 multi-URI |
| P3 | #283 | #179 | M | cpu | official pyds (later) |

## Open stories — remainder `done · partial` → `done · full`

Do not reopen closed packets. One grouped remainder story per epic.

| Pri | Issue | Parent | Effort | Box | Title |
|---|---:|---:|---|---|---|
| P1 | #286 | #169 | L | gpu | remainder to done · full — §1 memory/surfaces |
| P2 | #287 | #170 | M | cpu | remainder to done · full — §2 metadata |
| P1 | #288 | #171 | L | gpu | remainder to done · full — §3 inference |
| P1 | #289 | #172 | L | gpu | remainder to done · full — §4 stream graph |
| P1 | #290 | #173 | L | gpu | remainder to done · full — §5 convert/OSD/analytics |
| P1 | #291 | #174 | M | gpu | remainder to done · full — §6 codecs |
| P2 | #292 | #175 | L | gpu | remainder to done · full — §7 tracking |
| P2 | #293 | #176 | M | cpu | remainder to done · full — §8 messaging |
| P2 | #294 | #177 | L | cpu | remainder to done · full — §9 apps |
| P2 | #295 | #178 | M | cpu | remainder to done · full — §10 REST/IoT |
| P2 | #296 | #179 | L | cpu | remainder to done · full — §11 Python |
| P2 | #297 | #180 | L | gpu | remainder to done · full — §12 DeepStream Libraries |

Docs packets: [#278](https://github.com/grimen/mainstream/issues/278) rescore · [#285](https://github.com/grimen/mainstream/issues/285) remainder-to-full map.

## Shipped (closed packets — do not reopen)

Close comments point at PARITY + parent epic. Remainder of `done · partial` is #286–#297 (not a reopen).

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
