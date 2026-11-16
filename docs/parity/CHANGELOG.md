# Parity dump / score changelog

## 2026-11-16 — application conformance and current matrix refresh

- Stock test1–test5 and `deepstream-app` are `done · full`; the old CUDA/TensorRT
  stand-in limitations are removed from current status. `square-seq-grid` is also
  full after #842. The T4 golden-harness row is removed from the runtime-feature
  matrix because it is a comparison tool, not a DeepStream surface.
- Runtime matrix: **128 full**, **10 partial**, **0 progress**, **0 planned**,
  **5 out-v1**, **143 leaves**. Application rows remain separate.
- Application matrices now record 32/33 SDK apps, 18/18 Python apps, 11/14 TAO apps,
  and 41/42 Savant samples. Supported reference, Service Maker, YOLO, vLLM, local
  Kinesis, and raw/HEVC fake-camera GigE paths have functional AMD evidence.
- Special-hardware and special-software exceptions remain visible in PARITY but are
  not counted as passes. The obsolete historical open-hole map in `ISSUES.md` was
  removed; project 4 is the current work queue.

## 2026-11-15 — unchanged vLLM reference app

- The stock `deepstream-vllm-plugin` app runs on the RX 7900 XT with AMD's ROCm vLLM stack and Qwen2.5-VL-3B-Instruct. Three consecutive final runs each processed eight frames, emitted a real `vlm-result` JSON payload, reached EOS, and shut down cleanly.
- Service Maker `Buffer.extract` now exports NvBufSurface pixels through DLPack with correct Buffer/GstBuffer ownership, including unconsumed capsules and raw qdata-backed fixtures. The Python site and GStreamer Python plugin paths are derived from the selected runtime.

## 2026-11-15 — stock NVMM surface mapping

- CUDA-device mux outputs expose the actual `NvBufSurface` through `gst_buffer_map`, including after unmap and buffer copies, while pooled raw storage remains reusable. The NVMM tiler accepts surface-sized input units.
- On the RX 7900 XT, the #950 mux/demux/tiler/convert/decoder/object-encoder suite passes. Integrated with #949, pristine test1–test4 link production components and reach EOS with VA decoding; test4 publishes JSON containing the detector box.

## 2026-11-15 — pristine test1–test4 production link

Pinned NVIDIA source hashes are audited and test1–test4 link only production Mainstream libraries and system GStreamer plugins. On the RX 7900 XT with #950, all four reach EOS with VA decoding. Test3 checks all 24 frames and object counts; test4 uses the production object encoder and publishes three JSON payloads containing the detector box. No application source, per-test stand-in, or process hook is used.

## 2026-10-06 — plug-and-play inventory is the three app trees

Every program under `src/apps/sample_apps` (35), `src/apps/reference_apps` (11), and `src/apps/tao_apps` (8 C apps and 6 Python apps) is in the §9 inventory. `common/` is not an app. A row is `done · full` only when that NVIDIA source runs unchanged.

- The grouped TAO row is now one row per program, each citing its NVIDIA source file. Both nvOCDR apps are `planned · none` (#769). The other TAO programs stay `progress · partial` from the #474 EOS runs (#770).
- Depth, NVLink, lidar fusion, and the vLLM sample cite `deepstream-3d-depth-camera`, `deepstream-multigpu-nvlink-test`, `deepstream-3d-lidar-sensor-fusion`, and `deepstream-vllm-plugin`.
- `reference_apps/pyservicemaker_sample_apps` is the analytics pair (#443) and the audio pair (#472), flow and pipeline. Service Maker rows #444 and #469 are `src/service-maker`, not that directory.
- Counted element leaves are unchanged (122 / 11 / 6 / 1 / 5). The app table is outside that count.

## 2026-10-05 — unmodified app bar

An app is `done · full` only when the NVIDIA source runs unchanged against Mainstream. EOS ctests that patch `src/apps`, link a CUDA/TensorRT stub, or wrap the process do not meet that bar. Python samples in `deepstream_python_apps` are the same bar and come after the C apps.

- Counted leaves: **122 `done · full`**, **11 `done · partial`**, **6 `progress · partial`** (test1 dummy, test1 YOLO, test2, test3, test4, test5/`deepstream-app`), **1 planned** (#7), **5 out-v1**, **145** leaves. Effort S 11, M 3, L 2, XL 2.
- §9 app table is not in the 145. 41 EOS ctests stay recorded. None is an unmodified stock build. Lidar sensor-fusion (#762) and the vLLM sample (#763) moved from app-level out-v1 to `planned · none`. Section 13 still holds the product rows.
- Stories, not implementation: #752 NVMM caps, #753 file-loop EOS, #754 tee residency, #755 jpegdec, #756 appsink EOS, #757 upstream deepstream-app/test5, #758 stock link, #759 revert eight app edits, #760 RealSense, #761 NVLink, #762 lidar app, #763 vLLM sample. Python epic #179 reopened: #764 no hook, #765 platform_info, #766 remaining samples, #767 CuPy.

## 2026-10-05 — rescore against DeepStream 9.1 docs and source

The same-day entry below scored from closed GitHub issues. This entry replaces that score. Comparison was the 9.1 plugin HTML in `~/.cache/mainstream/deepstream-docs/9.1/`, frozen `includes/`, Apache `src/gst-plugins`, and `src/libs` on `integration/v0.1` @ `4f6271da`. No new features were implemented. Closed stories were not reopened.

- **128 `done · full`**, **11 `done · partial`**, **1 `planned · none`** ([#7](https://github.com/grimen/mainstream/issues/7) T4 goldens, Box=n), **5 `out-v1`**, **145** leaves. One new leaf: `NvBufSurfaceGetDeviceInfo` (returns unknown without probing).
- Partial: old-mux Gst properties (also absent from Apache `gst-nvmultistream2`); new-mux FPS keys parsed and unused; tiler `square-seq-grid`; `nvv4l2decoder` SEI / full-frame / frame-type stored unread; NvDCF bbox unclipping and re-association; `nvmsgbroker` `comp-id` / `new-api` / `sleep-time`; DS3D custom libs not loaded; `nvinferserver` health-probe only; CV-CUDA outside `OPERATOR_CENSUS.md`; PyNvVideoCodec beyond H.264 host frames.
- Kept full where the portable job matches the doc: buffer copy/map/transform (including `2Raw`, `MemSet`, `SyncObjFromFile`), nvinfer ONNX/MIGraphX (TensorRT loaders rejected as packaging), analytics' four groups, encoder property names, NvDeepSORT histogram/ONNX ReID, MaskTracker mask IoU. §9 app table is unchanged (41 accepted, #463, #475).
- Spec gaps are listed in `docs/PARITY.md` and are not re-filed on this pass.

## 2026-10-05 — rescore against integration/v0.1 @ 4f6271da

- Docs dump refreshed (54/0). Baseline stays DeepStream 9.1.0. The `v9.1.0` release page also hosts develop-only 9.1.1 packages. Public release notes have no 9.1.1 feature list, and no new leaf was added for it.
- Element leaves #300–#390, plus #279 MapNvmmBuffer, #280 UYVY, #281 mux NTP, #282/#534 test3, and #283 pyds, are closed. PARITY still had the 2026-09-21 scoreboard (40 full / 91 partial / 1 progress / 5 planned).
- Rescored sections 1–13 from those closures and the tree: **138 `done · full`**, **1 `planned · none`** ([#7](https://github.com/grimen/mainstream/issues/7) T4 goldens, Box=n), **5 `out-v1`**, **144** leaves. `done · full` means the portable v1 contract on this AMD box. CV-CUDA and PyNvVideoCodec are the named subsets in `OPERATOR_CENSUS.md` and `pynvvideocodec`, not the whole upstream surface.
- §9 records epic #427: 41 unmodified apps accepted on this box. Still open: #463 anomaly, #475 hardware-bound / out-v1 tracking. Those app rows are not in the 144.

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
