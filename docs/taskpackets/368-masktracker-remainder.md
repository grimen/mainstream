# Packet #368 — MaskTracker remainder

**Issue:** [#368](https://github.com/grimen/mainstream/issues/368) · **Parent:** #175 · **Refs:** #55
**Base:** `integration/v0.1` · **Implementation branch:** `packet/368` · **Effort:** L
**Target:** PARITY §7, Tracking / MaskTracker, partial → full on the AMD box.

## Ownership and clean-room inputs

Own `src/libs/tracker/masktracker/` and `tests/libs/tracker/masktracker/`; public NvMOT, `NvOSD_MaskParams` and segmentation metadata headers are read-only. #197/#292 already supply CPU mask-plus-IoU association, optional HIP pairwise overlap, a public config and basic tests. This packet closes observable gaps in that subset; it does not port SAM2 or another segmenter. Do not reopen #197 or duplicate #279–#283.

## Contract to finish

1. Associate same-class detections using instance-mask overlap and box proximity. Distinct masks must preserve IDs when box IoU favors the wrong target. Preserve NvMOT batch ABI, stable per-stream IDs, configured target limits, probation/shadow behavior and `tracker_confidence` semantics.
2. Accept the documented upstream-mask forms (`NvOSD_MaskParams`, `NvDsInferSegmentationMeta`, tagged `MaskTrackerMask` in `pPreservedData`) with explicit ownership/lifetime rules. Zero-size, invalid threshold, truncated, absent and out-of-frame masks must not read out of bounds or reuse a stale mask; define a deterministic box-only fallback.
3. CPU and HIP overlap calculations must agree for the same asymmetric fixtures, including non-square masks and partially clipped boxes. A HIP request must be observable as device work, not a silent CPU fallback recorded as GPU acceptance. Class mismatch and stream removal must not leak identities or masks.
4. Configuration validation must make the documented matching thresholds and weights effective; reject invalid dimensions/weights or record a clear error. No closed-set tracker library or NVIDIA model is an input.

## Verification gate

Write tests first from the public metadata and config contracts. CPU fixtures must assert exact ID continuity for ambiguous boxes, distinct masks, multiple mask carriers, missing/malformed masks, separate streams, removal and target-cap behavior. Construct expected mask IoU independently of the implementation and include a case that would fail if only bbox IoU ran. Run local unit, linker-oracle and boundary-guard gates; record commands/results in the implementation PR.

An opt-in AMD CTest case must prove the HIP overlap path ran (a path counter or equivalent evidence) and compare association decisions and overlap values with CPU. The opt-in case fails if HIP/device prerequisites are requested but absent; a default probe may skip. Defer device execution until #448 releases the GPU. CPU-only work is a draft PR with the issue still `incomplete`, not full acceptance.

## Done / forbidden

Done when the CPU and AMD opt-in contracts, local gates and independent review pass. Implementation PR uses `Closes #368` and `Refs #55`. Work only the ownership paths; do not change `includes/`, seam headers, unrelated trackers or upstream NVIDIA trees without an in-file notice plus `patches/` entry. Do not read EULA binaries or link from `docs/audit/CLOSED-SET.md`.
