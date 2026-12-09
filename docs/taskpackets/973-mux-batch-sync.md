# Packet #973 — mux composition batch synchronization

**Issue:** #973  
**Branch:** `packet/perf-mux-batch-sync`  
**Priority:** P1  
**Effort:** M

## Contract

Implement the frontend completion-boundary phase from `OPTIMIZATIONS_1.md`:

- Queue eligible device-resident HIP composition for all frames in a mux batch and synchronize once before publication.
- Preserve the existing synchronous `gst_nv_mux_hip_compose_frame` behavior for other callers and host-scratch inputs.
- Keep source and destination surfaces alive through the batch completion; do not recycle outputs before synchronization.
- Preserve pixel format, scaling, padding, metadata, error handling, and host fallback behavior.
- Do not add cross-batch overlap in this packet.

## Ownership

- `src/libs/gstelements/mux/gstnvstreammux.c`
- `src/libs/gstelements/mux/mux_hip.cu`
- `src/libs/gstelements/mux/mux_hip.c`
- `src/libs/gstelements/mux/mux_hip.h`
- `tests/libs/gstelements/mux/test_nvstreammux_gpu.c`
- `docs/taskpackets/973-mux-batch-sync.md`

Do not edit `includes/`, surface seam headers, nvinfer, provider, or unrelated files.

## Tests first

Derive tests from the mux publication and existing synchronous compose contracts:

- Two distinct device inputs queued into different batch slots complete with one explicit batch synchronization and preserve their output pixels.
- The legacy compose call still completes its own work before returning.
- Host-mapped inputs and mixed host/device batches preserve synchronous fallback and correct output.
- Failed launches and final synchronization errors do not publish the batch.

No FPS assertions in unit tests.

## Verification gate

- Focused mux and converter tests on the RX 7900 XT.
- Native gates on the AMD host, serially for GPU tests.
- YOLO11n B4/B8 benchmark with the same inputs/configs as previous packets; record run spread and zero-copy counters.
- Sustained run shows no new VSZ/FD growth or teardown failure.

## Done criteria

Tests and focused gates pass, one synchronization per eligible composed batch is demonstrated, benchmark and sustained evidence are recorded, the PR contains `Closes #973` and `Refs #55`, and issue #973 plus Projects V2 are synchronized.
