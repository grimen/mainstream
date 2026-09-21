# PARITY ↔ GitHub issues

Map of `docs/PARITY.md` to epics/stories on `grimen/mainstream`. Grouped stories, not one issue per leaf.
**Refs #55** (meta, stays open). Do not duplicate #154–#158.

Labels: `epic`, `story`, `parity`, plus **P0–P3**. Implementation worktrees still use `packet`.

## Priority (not RICE)

Pipeline-unblock class on GitHub issues only — not a score on PARITY leaves. Effort stays S/M/L/XL. Box=n stays parked. Dependencies are a sequence inside a class.

| Pri | Meaning | Pick next when |
|---|---|---|
| **P0** | GPU spine. Without it the core graph is still host-copy or software-encode. | Always, in DAG order, before new P1 packets that share convert/mux/nvinfer. |
| **P1** | Unmodified-app / developer contract on this box. | After current P0 land, or in parallel when ownership does not collide with the spine. |
| **P2** | Named DeepStream surface, not on the critical path. | When P0/P1 queue is empty or a CPU packet can run beside a GPU spine packet. |
| **P3** | Later / parked / Phase 4 exit / huge new stack. | Do not spawn unless explicitly asked. |

Within a class: hard blockers first, then smaller Effort. Epics are not labeled; they inherit the highest open child. #9 (A8) is a role. #33/#55 are a pre-release gate, not P0–P3.

P0 sequence on this box: **#154 → #156 → #155 → #157**. #156 can start mux attaching NvBufSurface before #154 is fully done. CPU in parallel (no convert/mux/nvinfer collision): **#158** or **#192**.

## Epics

| Epic | PARITY | Highest | Open stories |
|---:|---|---|---|
| [#169](https://github.com/grimen/mainstream/issues/169) | §1 Memory | P0 | #154 #156 #181 #213 #214 |
| [#170](https://github.com/grimen/mainstream/issues/170) | §2 Metadata | P2 | #212 |
| [#171](https://github.com/grimen/mainstream/issues/171) | §3 Inference | P0 | #155 #190–#194 |
| [#172](https://github.com/grimen/mainstream/issues/172) | §4 Stream graph | P1 | #181 #182 #183 #202 |
| [#173](https://github.com/grimen/mainstream/issues/173) | §5 Convert/OSD/analytics | P0 | #154 #184–#189 |
| [#174](https://github.com/grimen/mainstream/issues/174) | §6 Codecs | P0 | #157 #198 #199 |
| [#175](https://github.com/grimen/mainstream/issues/175) | §7 Tracking | P2 | #195 #196 #197 |
| [#176](https://github.com/grimen/mainstream/issues/176) | §8 Messaging | P1 | #158 #200 #201 |
| [#177](https://github.com/grimen/mainstream/issues/177) | §9 Apps | P3 | #7 (parked) #208 |
| [#178](https://github.com/grimen/mainstream/issues/178) | §10 REST/IoT | P2 | #203 #204 #205 |
| [#179](https://github.com/grimen/mainstream/issues/179) | §11 Python | P1 | #206 #207 |
| [#180](https://github.com/grimen/mainstream/issues/180) | §12 DeepStream Libraries | P2 | #209 #210 #211 |

## Open holes (reuse)

| Pri | Issue | Effort | Box | AMD |
|---|---:|---|---|---|
| P0 | [#154](https://github.com/grimen/mainstream/issues/154) device-resident HIP | L | gpu | HIP no H2D/D2H |
| P0 | [#156](https://github.com/grimen/mainstream/issues/156) VA/DMABUF gst path | L | gpu | VA+HIP through mux/convert/nvinfer |
| P0 | [#155](https://github.com/grimen/mainstream/issues/155) MIGraphX device tensors | L | gpu | libmigraphx_c device |
| P0 | [#157](https://github.com/grimen/mainstream/issues/157) VA decode/encode gst path | L | gpu | VCN/VA |
| P1 | [#158](https://github.com/grimen/mainstream/issues/158) kafka/redis live | M | cpu | local brokers |
| P3 | [#7](https://github.com/grimen/mainstream/issues/7) T4 goldens | XL | **n** | not this PC |

## Open stories (new)

Sorted by Priority, then issue number.

| Pri | Issue | Parent | Effort | Box | Title |
|---|---:|---:|---|---|---|
| P1 | #181 | #169/#172 | L | gpu | Mux HIP batch-compose + config-file parser |
| P1 | #182 | #172 | L | gpu | nvurisrcbin wrap |
| P1 | #183 | #172 | XL | gpu | nvmultiurisrcbin + REST |
| P1 | #190 | #171 | XL | gpu | IPlugin → HIP + MIGraphX |
| P1 | #191 | #171 | L | gpu | nvdspreprocess + nvdspostprocess |
| P1 | #192 | #171 | M | cpu | Custom bbox parsers |
| P1 | #206 | #179 | L | cpu | pyds_lite completeness |
| P2 | #184 | #173 | L | gpu | HIP/VA nvdewarper |
| P2 | #185 | #173 | L | gpu | nvmultistreamtiler HIP compositor |
| P2 | #186 | #173 | M | gpu | nvblender + nvsegvisual |
| P2 | #187 | #173 | L | gpu | GPU OSD text / glyph atlas |
| P2 | #193 | #171 | L | gpu | INT8 MIGraphX quant |
| P2 | #195 | #175 | XL | gpu | NvDCF-class HIP tracker |
| P2 | #196 | #175 | L | gpu | NvDeepSORT ReID |
| P2 | #198 | #174 | M | cpu | nvarguscamerasrc → v4l2src |
| P2 | #199 | #174 | M | gpu | jpeg/image elements |
| P2 | #200 | #176 | M | cpu | AMQP/MQTT/Azure adapters |
| P2 | #201 | #176 | M | cpu | msgconv protobuf schemas |
| P2 | #202 | #172 | M | cpu | unixfd + udp wraps |
| P2 | #203 | #178 | L | cpu | nvds_rest_server |
| P2 | #204 | #178 | M | cpu | OTel + Prometheus |
| P2 | #210 | #180 | L | gpu | nvImageCodec turbojpeg/VA |
| P2 | #211 | #180 | L | gpu | PyNvVideoCodec VCN/VA |
| P2 | #212 | #170 | M | cpu | metamux / metainsert / metaextract |
| P2 | #213 | #169 | L | gpu | nvdsxfer / nvdsucx |
| P2 | #214 | #169 | M | gpu | MapEglImage GBM/EGL |
| P3 | #188 | #173 | XL | gpu | nvof HIP optical flow (later) |
| P3 | #189 | #173 | XL | gpu | DS3D (later) |
| P3 | #194 | #171 | XL | gpu | nvinferserver (later) |
| P3 | #197 | #175 | XL | gpu | MaskTracker (later) |
| P3 | #205 | #178 | L | cpu | NMOS (later) |
| P3 | #207 | #179 | XL | cpu | pyservicemaker (later) |
| P3 | #208 | #177 | XL | cpu | deepstream-app / test5 |
| P3 | #209 | #180 | XL | gpu | CV-CUDA HIP cvcuda.* |

## Shipped (closed packets — issues already existed)

Do not reopen. Close comments point at PARITY + parent epic.

| PARITY (shipped subset) | Closed issue | Notes |
|---|---:|---|
| libnvds_meta done · full | #20 | |
| libnvdsgst_meta done · full | #21 | |
| NvMOT IOU done · full | #25 | |
| NvBufSurface VA/HIP | #42 | remainder #154 #156 |
| SORT + ByteTrack done · full | #44 | |
| nvdsosd CPU | #45 | remainder #187 |
| mux/demux host | #47 | remainder #181 |
| nvv4l2enc | #48 | remainder #157 |
| nvv4l2decoder | #70 | remainder #157 |
| nvinfer MIGraphX + dummy + NMS/none | #72 | remainder #155 |
| nvtracker element | #78 | |
| test2 e2e | #86 | |
| OSD HIP bbox | #90 | |
| NvDsYamlParser | #92 | |
| NvBufSurfTransform | #94 | remainder #181 #185 |
| NvDsMemoryAllocator | #96 | |
| nvds_log done · full | #98 | |
| HIP roi_gather | #100 | |
| nvdsanalytics | #104 | |
| pyds_lite live | #106 | remainder #206 |
| HIP convert formats | #108 #137 #139 #147 | remainder #154 |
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

cluster-mode 2 NMS and cluster-mode 4 none are covered by #72 (no extra issue).

## OUT-v1

No issues (not wrapping): Graph Composer, Sparse4D/V2X/BEVFusion apps, ASR/TTS, Inference Builder/Cosmos app, TAO zoo.
