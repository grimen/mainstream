# Packet A11 — SORT & ByteTrack Trackers (NvMOT)

**Model:** Kimi (or GLM) · **Wave:** Phase 3 · **Blocked by:** A2 (ABI harness proven) · Parallel-safe with all other packets

## Objective
Second and third open trackers under the proven A2 NvMOT harness: `libnvds_nvmot_sort.so` (Kalman + Hungarian assignment) and `libnvds_nvmot_bytetrack.so` (score-aware two-stage association). Config-compatible with NvSORT / ByteTrack-era `config_tracker_*` semantics documented in the public DS plugin guide (Gst-nvtracker sections).

## Inputs (read-only)
- `includes/nvdstracker.h` (frozen ABI) + A2's harness/tests (reuse, don't modify — copy test scaffold)
- DS docs: NvSORT / DeepSORT configuration-parameter tables (public pages, URLs in `docs/research/ecosystem/NOTES.md` refs)
- Open algorithm references: SORT/ByteTrack papers + reference implementations (license-clean: MIT/Apache only, provenance recorded)

## Ownership
- `src/libs/tracker/sort/**`, `src/libs/tracker/bytetrack/**`, matching tests

## Contract
- Same 9 entry points, same symbol-export discipline (A2's `nm -D` test reused).
- SORT: constant-velocity Kalman per track; IoU-Hungarian assignment; `maxShadowTrackingAge`/`probationAge`-style params mapped from custom config.
- ByteTrack: two-stage association (high/low confidence), track-state machine (new/active/lost/removed); params: `track_high_thresh`, `track_low_thresh`, `match_thresh`, `buffer_size`, `min_box_area`.
- ReID hook (DeepSORT/BoT-SORT variant) **deferred** — reserved extension point documented, not implemented (Phase-4+ with ROI spec).

## Method
Tests-first per algorithm with public-dataset-shaped synthetic sequences (MOT-style ground truth baked into fixtures — deterministic, license-free synthetic); accuracy assertions on MOTA-approximate metrics computed in-test.

## Verification gate
Unit green; ABI/symbol test green; accuracy fixtures pass; 1000-frame 64-track CPU-time budget recorded (< 2 ms/frame @64 tracks on CI runner — informs tracker selection guidance).

## Done means
nvtracker offers three open tracker libs; Savant-style configs select via `ll-lib-file`.

## Forbidden
Copying GPL tracker implementations (check every reference's license — record in provenance file); GPU deps; touching A2's tree.
