# Packet #989 — Chunk primary batches at effective capacity

**Issue:** #989  
**Branch:** `packet/perf-primary-chunks`  
**Priority:** P1  
**Effort:** L

## Contract

Complete the oversized-batch portion of Phase 2 in `OPTIMIZATIONS_1.md`.
Requested B16 retains a conservative inference capacity of four. A full
sixteen-frame device buffer currently fails the private batch fast path and
uses one padded B4 execution per frame.

- Run supported device-resident primary frames in ordered chunks no larger
  than the engine's effective capacity, with one provider call per nonempty chunk.
- Preserve tensor-slot to frame mapping, reordered frame lists, partial tails,
  metadata/output lifetime, errors, and empty selections.
- Keep the conservative compiled capacity and existing legacy/secondary paths.
- Preserve conservative overlap defaults; explicit diagnostics may use overlap
  only when the effective engine capacity is supported.
- Never change frozen interfaces or use host pixel-copy fallback.

## Ownership

- `src/libs/gstelements/nvinfer/nvinfer_engine.c`
- `src/libs/gstelements/nvinfer/nvinfer_engine.h`
- `src/libs/gstelements/nvinfer/gstnvinfer.c`
- `tests/libs/gstelements/nvinfer/test_nvinfer_migraphx_device.c`
- `docs/taskpackets/989-primary-chunks.md`

No provider/seam/header changes, scheduler changes, or unrelated elements.
This branch is stacked on PR #987 and its current-main optimization dependencies.

## Tests first

Compare full sixteen and partial/reordered frame lists with independent
single-sample numerical references. Require exactly
`ceil(actual_samples/effective_capacity)` provider calls, metadata only for
actual samples, retained tensor metadata after later chunks/runs, zero work for
an empty selection, and valid legacy inference. No FPS assertions or sleeps.

## Verification gate

- Focused native device, functional, and scheduler tests serially on RX 7900 XT.
- N16 and B1/B4/B8/IOU regression diagnostics with source, binary, config, and
  compiled-engine provenance, followed by sustained resource, metadata, looping,
  and matched-load latency verification.
- Required native ABI/build questions remain tracked by architect issue #988;
  do not edit frozen headers or ABI goldens to conceal failures.

## Done criteria

Correct ordered chunking, lifetimes, empty/partial handling, and measured
benefit are established. PR targets `main`, contains `Closes #989` and `Refs #55`,
and issue/PR/project 4 states are synchronized. Short results do not establish
parity or close the sustained acceptance packet.

## Native verification (2026-12-02)

- Tests-first commit `aefeedba` failed the full-N16 contract on RX 7900 XT:
  the private batch path returned false and executed zero rather than four calls.
- After ordered chunking, Release native device, functional, scheduler, and base
  nvinfer tests all pass (4/4, 18.76 s). Numerical checks cover selections of
  16, 13, 5, 1, and 0, reversed frame order, independent B1 references, and retained
  host/device output metadata after later chunks and changed input runs.
- Invalid final frame indices execute no chunks. An unsupported surface format
  in the second chunk preserves first-chunk metadata and returns a hard failure,
  preventing the element from retrying already processed frames through legacy
  inference. A chunk failure of any kind (allocation, preprocessing, provider
  execution, unsupported output layout) permits legacy retry only before
  metadata has been attached by any chunk; an invalid frame selection never does.
- B16 keeps compiled capacity four. Default B8/N16 overlap remains conservative;
  explicit `MAINSTREAM_NVINFER_OVERLAP=1` may exercise the effective capacity.
- Alternating same-config short N16 diagnostics (30 required stable samples
  after ten discarded) pass three runs per mode. Before chunking at `9bf3666d`,
  synchronous median is 150.118 FPS (148.706–154.182). At `77c6cee6`, it is
  378.824 FPS (373.647–386.824), a 2.524× improvement. Explicit overlap yields
  494.545 FPS (488.727–514.909); its conservative default remains unchanged.
- Short B1/B4/B8/IOU diagnostics also pass with all-source progress and clean
  teardown: 315.879 / 676.000 / 496.000 / 687.030 aggregate FPS, respectively.
  B1/B4/IOU use explicit overlap; B8 is synchronous. These single regression
  observations do not establish three-run equivalence or sustained acceptance.
- The run script, complete provenance, logs and process samples are preserved
  under `.cache/benchmarks/20261202-040128/primary-chunks-r1/` on both hosts and
  archived by #984. GPU clocks were not pinned; CPU build activity overlapped
  part of the diagnostic session. Final sustained and matched-load gates remain
  open in #984.
