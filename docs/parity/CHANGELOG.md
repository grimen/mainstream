# Parity dump / score changelog

## 2026-09-21 — one story per done · partial leaf (#299)

- Board Ready (~30) did not match 91 `done · partial` leaves because remainders were 12 epic-grouped stories (#286–#297).
- Split to **#300–#390** (91 stories). Each PARITY `done · partial` row Evidence cites its leaf issue. #286–#297 closed as superseded.
- Count check: Status `done · partial` = 91 = open remainder stories. `planned`/`progress` still #279–#283 and #7.

## 2026-09-21 — remainder to done · full (#285)

- Target is `done · full` wherever a portable wrap exists. Promoted 27 leaves whose wrap was already complete (`done · partial` + Effort —) → `done · full`.
- Scoreboard: `done · full` 13 → 40, `done · partial` 118 → 91, `progress` 1, `planned · none` 5, `out-v1` 5.
- Filed grouped remainder stories #286–#297 (one per epic #169–#180). Do not reopen closed packets. Board tracks remaining Effort on every `done · partial` leaf.

## 2026-09-21 — rescore vs shipped integration/v0.1 (#278)

- Tree stamp `a4827cf` → `3042deb`. Stories #154–#214 and leftover #258–#272 are closed; PARITY still said 73 `planned · none`.
- Rescored leaves from `src/libs/` + tests + live issues. Scoreboard: `done · full` 13, `done · partial` 118, `progress` 1, `planned · none` 5, `out-v1` 5 (142 leaves).
- Still planned: MapNvmmBuffer (#279), UYVY (#280), test3 (#282), official pyds (#283), T4 goldens (#7). Still progress: mux NTP / adaptive-batching (#281).
- Reopened epics #169 #172 #173 #179 for those remainders. #177 stays open for #7+#282. Board `users/grimen/projects/4` tracks the same open set.

## 2026-09-21 — MaskTracker instance-mask NvMOT (#197)

- §7 MaskTracker: `planned · none` → `done · partial`. Open mask+IoU associator behind NvMOT (`libnvds_masktracker.so`); HIP pairwise mask overlap when a device exists. Consumes `NvOSD_MaskParams` / `NvDsInferSegmentationMeta`; not a SAM2 port. Closed `libnvds_nvmultiobjecttracker.so` is replaced, not ported.

## 2026-09-21 — NvDCF HIP visual tracker (#195)

- §7 NvDCF: `planned · none` → `done · partial`. Open MOSSE/NCC + color/HOG behind NvMOT (`libnvds_nvdcf.so`); HIP crop+NCC when a device exists. Closed `libnvds_nvmultiobjecttracker.so` is replaced, not ported.

## 2026-09-21 — P0–P3 on roadmap issues

- Pipeline-unblock class (not RICE) on GitHub stories + `docs/parity/ISSUES.md`. P0 = GPU spine (#154 → #156 → #155 → #157). Epics inherit highest open child. Leaves in `PARITY.md` unchanged.

## 2026-09-21 — GitHub epics/stories

- 12 epics #169–#180. Grouped stories #181–#214. Reused #154–#158. Shipped packets mapped in `docs/parity/ISSUES.md` (not reopened).

## 2026-09-21 — Box flag: cpu / gpu / n

- `cpu` or `gpu` = this PC (CPU + AMD only). `n` = T4 goldens or out-v1 products. Local Kafka/Redis still `cpu`.

## 2026-09-21 — Effort t-shirt + AMD stand-in on every leaf

- Columns: Status, Effort (S/M/L/XL/—, remaining complexity, no calendar time), AMD (HIP / VA-VCN / MIGraphX / GStreamer / OSS).

## 2026-09-21 — DeepStream Libraries (Python CV) as own section

- Promoted off out-v1. Meta-wheel is CUDA-pinned installer (not shipped). Three modules: CV-CUDA Apache-2.0 → HIP `cvcuda`; nvImageCodec Apache-2.0 → CPU/VA codecs (not nvJPEG CUDA extras); PyNvVideoCodec MIT over Video Codec SDK → VCN/VA / nvv4l2 Python.

## 2026-09-21 — out-v1 audit: wrap if a non-NVIDIA backend exists

- Moved wrappable gst APIs off out-v1: tiler, blender, frameselector, modelmux, segvisual, DS3D elements, nvof, nv3dsink, udp, unixfd, xfer/ucx, metamux, videotemplate/dsexample, audio mux, NMOS, MapNvmmBuffer, OF/dewarp meta, multi-input composite.
- DLA folded into nvinfer (keys no-op, GPU runs the net). VPI folded into videotemplate (OpenCV/HIP).
- Dropped duplicate NVIDIA-EGL and Triton-ensemble rows.
- **Still out-v1 (6):** Graph Composer, Sparse4D/V2X/BEVFusion apps, ASR/TTS (API removed → RIVA), `deepstream_libraries` bundle, Inference Builder/Cosmos app, TAO zoo as a product.

## 2026-09-21 — `nvarguscamerasrc` is a wrappable source API

- Moved off out-v1. Factory name + yaml `nvds_parse_nvarguscamerasrc` map to `v4l2src`/libcamera like `nvv4l2decoder` maps to VA. libargus/CSI/ISP is the backend we do not clone.

## 2026-09-21 — IPlugin is a developer interface

- Added section 3 leaf: `NvDsInferPluginFactoryRuntimeGet` / `nvinfer1::IPlugin`. GPU ~1:1 is HIP enqueue + MIGraphX custom ops behind the same `custom-lib-name` load. Not collapsed into ONNX infer or bbox parsers.

## 2026-09-21 — fold TensorRT `.engine` into nvinfer

- Dropped the last near-impossible leaf. `.engine` / CUDA IPlugin is NVIDIA packaging of GPU infer; ONNX+MIGraphX is the same `nvinfer` job (section 3).
- §13 is empty. Scoreboard `planned · near-impossible` = 0.

## 2026-09-21 — `near-impossible` = no GPU ~1:1

- Retagged the first-pass “9 near-impossible” rows. A HIP/VA/VCN/MIGraphX stand-in is not near-impossible.
- **Still near-impossible (1):** TensorRT `.engine` + CUDA IPlugin v2 ABI.
- Moved to planned (GPU path exists, not written): `MapEglImage`, nvdewarper core, NvDCF, MaskTracker.
- Moved to out-v1 (not a GPU algorithm / Jetson platform): `MapNvmmBuffer`, DLA, `nvarguscamerasrc`.
- Dropped the NVDEC/NVENC silicon row (duplicate of VA decode/encode #157).

## 2026-09-21 — first dump and score

- **NVIDIA:** DeepStream 9.1.0 (`v9.1.0`, published 2026-07-14)
- **Dump:** 2026-09-20T22:12:42Z, 54 ok / 0 fail, cache `~/.cache/mainstream/deepstream-docs/9.1/`
- **Mainstream:** `integration/v0.1` @ `a4827cf` (HIP convert scratch reuse, #153)
- **Created:** `docs/PARITY.md`, this catalog, project skill `/deepstream-parity`
- **Holes already filed:** #154 device-resident HIP, #155 MIGraphX device tensors, #156 VA/DMABUF gst path, #157 VA decode/encode, #158 kafka/redis live roundtrip
