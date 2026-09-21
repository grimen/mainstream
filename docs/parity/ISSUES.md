# PARITY ↔ GitHub issues

Map of `docs/PARITY.md` to epics/stories on `grimen/mainstream`. Grouped stories, not one issue per leaf.
**Refs #55** (meta, stays open). Do not duplicate #154–#158.

Labels: `epic`, `story`, `parity`. Implementation worktrees still use `packet`.

## Epics

| Epic | PARITY | Open stories |
|---:|---|---|
| [#169](https://github.com/grimen/mainstream/issues/169) | §1 Memory | #154 #156 #181 #213 #214 |
| [#170](https://github.com/grimen/mainstream/issues/170) | §2 Metadata | #212 |
| [#171](https://github.com/grimen/mainstream/issues/171) | §3 Inference | #155 #190–#194 |
| [#172](https://github.com/grimen/mainstream/issues/172) | §4 Stream graph | #181 #182 #183 #202 |
| [#173](https://github.com/grimen/mainstream/issues/173) | §5 Convert/OSD/analytics | #154 #184–#189 |
| [#174](https://github.com/grimen/mainstream/issues/174) | §6 Codecs | #157 #198 #199 |
| [#175](https://github.com/grimen/mainstream/issues/175) | §7 Tracking | #195 #196 #197 |
| [#176](https://github.com/grimen/mainstream/issues/176) | §8 Messaging | #158 #200 #201 |
| [#177](https://github.com/grimen/mainstream/issues/177) | §9 Apps | #7 (parked) #208 |
| [#178](https://github.com/grimen/mainstream/issues/178) | §10 REST/IoT | #203 #204 #205 |
| [#179](https://github.com/grimen/mainstream/issues/179) | §11 Python | #206 #207 |
| [#180](https://github.com/grimen/mainstream/issues/180) | §12 DeepStream Libraries | #209 #210 #211 |

## Open holes (reuse)

| Issue | Effort | Box | AMD |
|---:|---|---|---|
| [#154](https://github.com/grimen/mainstream/issues/154) device-resident HIP | L | gpu | HIP no H2D/D2H |
| [#155](https://github.com/grimen/mainstream/issues/155) MIGraphX device tensors | L | gpu | libmigraphx_c device |
| [#156](https://github.com/grimen/mainstream/issues/156) VA/DMABUF gst path | L | gpu | VA+HIP through mux/convert/nvinfer |
| [#157](https://github.com/grimen/mainstream/issues/157) VA decode/encode gst path | L | gpu | VCN/VA |
| [#158](https://github.com/grimen/mainstream/issues/158) kafka/redis live | M | cpu | local brokers |
| [#7](https://github.com/grimen/mainstream/issues/7) T4 goldens | XL | **n** | not this PC |

## Open stories (new)

| Issue | Parent | Effort | Box | Title |
|---:|---:|---|---|---|
| #181 | #169/#172 | L | gpu | Mux HIP batch-compose + config-file parser |
| #182 | #172 | L | gpu | nvurisrcbin wrap |
| #183 | #172 | XL | gpu | nvmultiurisrcbin + REST |
| #184 | #173 | L | gpu | HIP/VA nvdewarper |
| #185 | #173 | L | gpu | nvmultistreamtiler HIP compositor |
| #186 | #173 | M | gpu | nvblender + nvsegvisual |
| #187 | #173 | L | gpu | GPU OSD text / glyph atlas |
| #188 | #173 | XL | gpu | nvof HIP optical flow (later) |
| #189 | #173 | XL | gpu | DS3D (later) |
| #190 | #171 | XL | gpu | IPlugin → HIP + MIGraphX |
| #191 | #171 | L | gpu | nvdspreprocess + nvdspostprocess |
| #192 | #171 | M | cpu | Custom bbox parsers |
| #193 | #171 | L | gpu | INT8 MIGraphX quant |
| #194 | #171 | XL | gpu | nvinferserver (later) |
| #195 | #175 | XL | gpu | NvDCF-class HIP tracker |
| #196 | #175 | L | gpu | NvDeepSORT ReID |
| #197 | #175 | XL | gpu | MaskTracker (later) |
| #198 | #174 | M | cpu | nvarguscamerasrc → v4l2src |
| #199 | #174 | M | gpu | jpeg/image elements |
| #200 | #176 | M | cpu | AMQP/MQTT/Azure adapters |
| #201 | #176 | M | cpu | msgconv protobuf schemas |
| #202 | #172 | M | cpu | unixfd + udp wraps |
| #203 | #178 | L | cpu | nvds_rest_server |
| #204 | #178 | M | cpu | OTel + Prometheus |
| #205 | #178 | L | cpu | NMOS (later) |
| #206 | #179 | L | cpu | pyds_lite completeness |
| #207 | #179 | XL | cpu | pyservicemaker (later) |
| #208 | #177 | XL | cpu | deepstream-app / test5 |
| #209 | #180 | XL | gpu | CV-CUDA HIP cvcuda.* |
| #210 | #180 | L | gpu | nvImageCodec turbojpeg/VA |
| #211 | #180 | L | gpu | PyNvVideoCodec VCN/VA |
| #212 | #170 | M | cpu | metamux / metainsert / metaextract |
| #213 | #169 | L | gpu | nvdsxfer / nvdsucx |
| #214 | #169 | M | gpu | MapEglImage GBM/EGL |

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
