# Packet #991 — Retain MIGraphX program buffers and bindings

**Issue:** #991  
**Branch:** `packet/perf-provider-buffers`  
**Priority:** P1  
**Effort:** L

## Contract

Complete the remaining provider work in Phase 1 of `OPTIMIZATIONS_1.md`.
Retain output, scratch, padding and binding capacity per program/context,
accepting changed input pointers without stale data. Preserve synchronous
completion, model/cache identity, cold/warm loads, output release, aliasing,
output invalidation at the next run, and cleanup on failure or destruction.
Warm fixed-shape run/release cycles perform no application-managed HIP
allocation/free or model reads. Do not equate pipeline throughput with inference.

## Ownership

- `src/libs/infer/providers/migraphx/**` (private implementation only)
- `tests/libs/infer/providers/migraphx/**`
- `docs/taskpackets/991-provider-buffers.md`

Frozen `provider.h`, `nvbufsurface_va.h`, `includes/`, ABI goldens, and unrelated
runtime files are forbidden. This packet stacks on #989 and its dependencies.

## Tests first

Derive tests from the frozen provider lifetime contract: changing input pointers,
warm allocation behavior, next-run invalidation without a prior release, padding/aliasing,
cold/warm loading, release order, failure recovery, and context destruction.
Tests observe provider behavior and allocation calls; no FPS assertions.

## Verification gate

Run relevant provider CPU/native GPU tests serially on RX 7900 XT, plus nvinfer
numerical/lifetime regressions. Independently compare the same public provider
wrapper workload before/after with warm caches, matched precision/shape/residency,
multiple runs, and source/binary/compiler/model provenance. Existing ABI/build
policy questions remain in #988; do not conceal them by changing goldens.

## Done criteria

Allocation and lifetime gates pass, a separate wrapper benchmark establishes
the measured effect, PR targets `main` and contains `Closes #991` and `Refs #55`,
and issue/PR/project 4 states are synchronized. Independent cross-family review
is required. Final sustained parity remains tracked by #984.

## Native verification progress (2026-12-02)

- Tests-first allocation gate failed exactly fifteen warm reuse assertions across
  five Add/Identity host/device/cached-load cases. Numerical output, changing
  pointers, padding tails, release and allocation-failure recovery already passed.
- After retention, provider unit/allocation and nvinfer base/functional/scheduler/
  numerical-device tests all pass on RX 7900 XT (6/6, 20.21 s), and the Release
  application builds. Additional full-capacity pointer changes and an injected
  binding-update error/retry also pass with no warm application HIP allocations.
- Raw parameter shapes and their owning handle live until program destruction.
  Program-owned output/scratch/input capacities survive output release, while
  transient output views retain the frozen next-run/release invalidation rule.
  Context runs and output release share a mutex; independent contexts may overlap.
- Rebinding uses the public C API's named replacement behavior, verified in
  [ROCm 7.2.3 api.cpp](https://github.com/ROCm/AMDMIGraphX/blob/rocm-7.2.3/src/api/api.cpp#L1294).
  A failed binding update leaves its cached pointer unchanged so the next run
  retries the update.
- Matched alternating wrapper diagnostics use YOLO11n FP16 device input/output,
  1,000 iterations (ten warm-ups), identical benchmark source/flags and cache,
  three runs per revision/batch. B1 improves from 430.713 (429.164–430.776) to
  466.556 (461.433–477.880) infer FPS, 8.32%, with disjoint run ranges. B4 medians
  are 1433.700 → 1499.957 and B8 2111.935 → 2266.462, but their ranges overlap;
  no conclusive per-batch improvement is claimed for those two cells. GPU clocks
  were not pinned. Complete evidence is archived by #984.
- Allocation observer reports 15 attempts, including one injected failure,
  fourteen corresponding frees, six parameter queries, no live capacity after
  destruction, and zero failures. Warm cycles have zero application HIP
  allocation/free/query calls.
- Follow-up invalid-spatial-shape tests failed twenty assertions before the
  correction: a rejected input could enlarge retained staging capacity. Validate
  names, ranks, dimensions and float32 byte counts against compiled descriptors
  before reserving staging. The new rejection/retry and no-allocation checks now
  pass with all six provider/nvinfer tests (19.79 s). Earlier throughput numbers
  remain explicitly bound to `cd11a65e`; follow-up performance is measured separately.
- The native linker oracle still fails on the same metadata/helper/calibration
  and existing diagnostic symbol issues tracked by #988. No new exported API or
  frozen header change is introduced. The canonical boundary guard is clean but
  scans zero CMake build files, also tracked by #988.
- B1 raw inference remains below the recorded NVIDIA reference target. Compiler/
  graph/kernel investigation and final pipeline/resource acceptance remain open;
  allocation cleanup alone does not establish parity.

## Output lifetime when a run fails

`provider.h` keeps output tensors "valid until next run or
provider_outputs_release". This packet reads "next run" as the next run that
produces outputs:

- The previous output views are replaced only after a run has succeeded. A run
  that fails never frees them, so a caller may still pass a previous output as
  an input to the same context.
- A run rejected before staging (bad arguments, mixed host/device inputs, a
  device-variant compile failure, or a shape that differs from the compiled
  program) also leaves the previous output contents intact. The allocation test
  reads the unreleased outputs back after a rejected run.
- Once staging starts, the retained staging and output capacity is reused. From
  that point the previous output contents are unspecified, also when the run
  then fails. A device output fed back as an input shares the retained output
  buffer, so that run computes in place. Callers that need the old values must
  copy them before the next run. This is the cost of retaining capacity.

## Cache reload check

The allocation test counts `migraphx_load` and `migraphx_program_compile` calls
resolved by the provider's loader. A context created on an empty cache must
compile its programs and load none; each later context on the same cache must load at
least one program and compile nothing. The test removes its fixture directory
when it passes and keeps it when a check fails.
