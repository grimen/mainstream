# Packet #367 — NvDeepSORT ReID remainder

**Issue:** [#367](https://github.com/grimen/mainstream/issues/367) · **Parent:** #175 · **Refs:** #55
**Base:** `integration/v0.1` · **Implementation branch:** `packet/367` · **Effort:** M
**Target:** PARITY §7, Tracking / NvDeepSORT ReID, partial → full on the AMD box.

## Ownership and clean-room inputs

Own `src/libs/tracker/deepsort/` and `tests/libs/tracker/deepsort/`; use the public NvMOT declarations without changing them. The existing #196/#292 work supplies the CPU Kalman/Hungarian tracker, HSV histogram stand-in, optional MIGraphX ONNX extractor and `config_tracker_NvDeepSORT.yml`. Derive tests from that documented NvMOT/config contract and public call sites, not from implementation internals. Do not reopen #196 or duplicate #279–#283.

## Contract to finish

1. Preserve the NvMOT entry points, batch-mode query, per-stream ID isolation and class-aware matching. ReID must keep the same ID when a same-class appearance match conflicts with a higher IoU wrong match; different classes must never cross-associate.
2. A detection with no readable crop, zero-size/out-of-frame rectangle or missing surface must have a deterministic geometry-only fallback. A missing or invalid `onnxFile` must be reported explicitly; it must not silently count as an ONNX-backed acceptance result.
3. The histogram path works on CPU without a model. When a valid, redistributable ReID ONNX fixture and MIGraphX are supplied, its embedding path must actually run and preserve IDs on the same identity-switch fixture. Configuration thresholds and weights must have observable effect, with invalid values rejected or documented rather than silently accepted.
4. Bound gallery/history and stream state by the public config; `NvMOT_RemoveStreams` and deinit release only the selected streams. No NVIDIA model weights, tracker binaries, or closed-set components are inputs.

## Verification gate

Write the contract tests **before** changing implementation. Use independent synthetic RGB crops and boxes with a documented expected assignment. CPU CTest must cover the appearance-vs-IoU case, class separation, two streams, missing crop, invalid bounds/config, stream removal and history cap. Run the local unit, linker-oracle and boundary-guard gates (`just gates` or their CMake/CTest equivalents); report exact commands and results in the implementation PR.

Add an opt-in MIGraphX test with a tiny clean-room ONNX fixture. The opt-in test fails when the requested model/runtime is missing, proves the inference path ran, and compares IDs with the CPU fixture; a default dependency probe may skip. The AMD GPU execution of that gate is deferred while #448 uses the device, then must run on the AMD host before this issue is called full. A CPU-only pass remains `incomplete` and keeps the issue open.

## Done / forbidden

Done only when the CPU contract, the actual MIGraphX/AMD path where claimed, local gates and independent review pass; implementation PR is a draft until then and contains `Closes #367` and `Refs #55`. Work only the ownership paths. Do not edit `includes/`, either seam header, unrelated tracker leaves or upstream NVIDIA files; any necessary upstream change requires an in-file notice and `patches/` entry. Do not read EULA binaries or link from `docs/audit/CLOSED-SET.md`.
