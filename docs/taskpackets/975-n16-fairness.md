# Packet #975 — 16-source fairness and progress

**Issue:** #975  
**Branch:** `packet/perf-n16-fairness`  
**Priority:** P1  
**Effort:** L

## Contract

Make 16-source muxing fair and productive from `OPTIMIZATIONS_1.md`:

- Rotate no-config balanced batches past previously served ready pads instead of restarting at the lowest index.
- N16/B8 services every source with bounded gaps while preserving one frame per selected source per batch.
- Diagnose and fix the independent N16/B16 zero-progress stall, including teardown. Use capacity four as a conservative fallback for requested batches above eight while larger fixed batches hang; preserve supported B1/B4/B8 capacities.
- Preserve ordering, partial batches, sparse pad IDs, EOS, metadata mapping, and resource bounds.

## Ownership

- `src/libs/gstelements/mux/gstnvstreammux.c`
- `src/libs/gstelements/nvinfer/nvinfer_engine.c`
- `tests/libs/gstelements/nvinfer/test_nvinfer_migraphx_device.c`
- `tests/libs/gstelements/mux/test_nvstreammux_batching.c`
- `tests/libs/gstelements/mux/test_nvstreammux_multisource.c`
- `docs/taskpackets/975-n16-fairness.md`

Do not edit `includes/`, surface seam headers, provider, or unrelated files.

## Tests first

Derive tests from balanced multi-source batching and EOS contracts:

- Three continuously ready sources with batch two produce source pairs 0+1, 2+0, then 1+2.
- Sparse pad IDs rotate correctly, and a pad with no ready frame is skipped until timeout without reordering metadata.
- N16/B16 emits partial or full batches, every source progresses, and EOS/teardown completes.

No FPS assertions or sleeps in unit tests.

## Verification gate

- Focused mux and nvinfer tests on the RX 7900 XT.
- Native gates on the AMD host, serially for GPU tests.
- N16/B8 and N16/B16 runs record per-source progress, valid counts, and clean teardown.
- Sustained run shows no new VSZ/FD growth.

## Done criteria

Deterministic rotation and N16 progress tests pass, both N16 configurations make progress with clean teardown, evidence is recorded, the PR contains `Closes #975` and `Refs #55`, and issue #975 plus Projects V2 are synchronized.
