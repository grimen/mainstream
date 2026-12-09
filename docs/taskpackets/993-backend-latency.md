# Packet #993 — Diagnose B1 backend and submission latency

**Issue:** #993  
**Branch:** `packet/perf-backend-latency`  
**Priority:** P1  
**Effort:** L

## Contract

Continue Phase 4 of `OPTIMIZATIONS_1.md` after provider buffer/binding retention.
First measure GPU kernel time, host submission, synchronization and graph/compiler
cost using deployed public profiling APIs and controlled standalone experiments.
Record actual GPU execution, source/binary/model/compiler/precision/residency
provenance and profiler overhead. Pipeline FPS does not establish raw parity.

If evidence justifies a runtime change, tests precede implementation. Preserve
synchronous completion, full numerical outputs, changing pointers, padding and
aliases, cache identity, errors/retry, and bounded program/context resources.
Keep graph capture/replay opt-in until correctness and benefit are established;
unsupported capture must recover safely.

## Ownership

- `src/libs/infer/providers/migraphx/**` (private implementation)
- `tests/libs/infer/providers/migraphx/**`
- `docs/taskpackets/993-backend-latency.md`

Frozen headers, `includes/`, ABI goldens, and unrelated runtime files are forbidden.
This packet stacks on #992. Cached standalone probes are diagnostics, not
acceptance tests. Run one native HIP workload at a time.

## Tests and verification

Use the frozen provider lifetime/completion contract for any implementation
tests; no FPS assertions. Run provider and nvinfer numerical/lifetime regressions
serially on RX 7900 XT. Compare unprofiled, matched-shape/precision/residency
before/after wrapper runs separately from traces. Keep unsupported/error paths,
resource destruction, and independent contexts covered. Public HIP/MIGraphX
source and documentation are clean-room inputs; no EULA binary derivation.

## Done criteria

An evidence-backed bottleneck diagnosis and any justified correction are
reviewable with raw provenance and relevant native gates. PR targets `main`,
contains `Closes #993` and `Refs #55`, and issue/PR/project states are synchronized.
Independent cross-family review is required. #984 retains final sustained,
metadata, resource, looping and matched-load p99 acceptance; ABI/build policy
questions remain in #988. Do not claim parity while the raw inference target is
unmet or unmeasured.

## First trace (2026-12-02)

`rocprofv3` 1.1.0 / ROCm 7.2.4 successfully traced the public B1 wrapper at
`cd11a65e`. Agent records identify gfx1100 / RX 7900 XT. All 100 inference calls
dispatch exactly 120 model kernels on the controlled stream; launch correlation
IDs distinguish model calls from startup copies. After ten warm-ups, the trace
contains zero `hipMalloc`, `hipFree`, or `hipDeviceSynchronize` calls, and one
stream wait per inference.

Profiled post-warm-up medians: active kernel sum 0.805 ms, first-to-last model
kernel span 1.272 ms, HIP launch API duration sum 0.357 ms, stream wait 0.708 ms,
and host wait-to-wait cycle 2.463 ms. These values overlap and must not be added
together. Profiled rate is 398.420 infer FPS versus the separate unprofiled
466.556 median: profiler overhead materially changes timings and GPU gaps.

This supports a controlled standalone graph-replay experiment, not a proven
uninstrumented bottleneck fraction or a runtime capture implementation. Raw
CSV traces, manifest and summary are preserved under
`.cache/benchmarks/20261202-040128/backend-b1-profile-r1/` on both hosts.

## Standalone graph experiment

Public MIGraphX/HIP APIs capture 120 nodes from the same B1 FP16/offload-copy-zero
program. All 705,600 float outputs match ordinary execution for both zero and
0.25 inputs, with distinct references and output clearing before replay.
Three short 500-call observations give ordinary backend medians 465.606 calls/s
(464.697–467.165) and replay 1053.415 (1052.785–1055.399), a 2.262× speedup.

This is a stable-address backend experiment, not public provider or pipeline
acceptance. Source, binary/model/engine hashes, compiler/commands and raw output
are preserved in `backend-graph-probe-r1/` and archived by #984. GPU clocks are
unpinned. The evidence justifies tests for an opt-in provider path; changing
addresses, capture fallback/errors, output-view lifetime and bounded graph
resources still require production gates before enabling it.

## Opt-in implementation and native gates

`MAINSTREAM_MIGRAPHX_GRAPH=1` requests capture for verified static, stateless
inference programs; the default remains ordinary execution. Each program owns
one reusable graph/executable and its captured output arguments. Changed bindings
invalidate capture; output release frees its view rather than captured storage.
Missing APIs or failed stream/event/capture setup fall back to ordinary execution.
Launch/completion errors propagate and the stream drains before retry or cleanup.

The tests-first graph gate failed three activation assertions. Provider tests
then passed, but the existing concurrent nvinfer numerical test caught implicit
default-stream capture dependencies and, after stream isolation, missing padding/
copy readiness. Nonblocking capture streams plus a reused default-stream event
dependency fix both. Teardown also includes pending default-stream consumer
copies. Graphs, executables, events and streams have native destruction checks.

Final native provider/default/graph/missing-API gates pass (4/4, 3.41 s), as do
nvinfer base/functional/scheduler/numerical-device gates with graph mode enabled
(4/4, 19.00 s), including independent and padded B8 contexts. Error tests cover
begin/end/instantiate/launch/wait, readiness-event setup, partial stream setup,
retry and borrowed output lifetimes. Loader publication is serialized and
compile-target snapshots use atomic state. Frozen interfaces stay unchanged.

## Matched public-wrapper results (2026-12-03)

The same Release provider at `122156ad` was measured with graph mode disabled
and enabled, alternating three observations per batch. Each observation uses
1,000 synchronous public-wrapper calls including ten warm-ups, device input/
output, output release, and the same warmed FP16 compiled cache. GPU clocks are
unpinned. The graph path improves every measured batch with disjoint ranges:

| Model | Batch | Ordinary median infer FPS | Graph median infer FPS | Gain |
|---|---:|---:|---:|---:|
| YOLO11n | 1 | 457.763 | 1042.421 | 2.277× |
| YOLO11n | 4 | 1484.686 | 2683.548 | 1.807× |
| YOLO11n | 8 | 2281.232 | 3232.124 | 1.417× |
| YOLOv8s | 1 | 427.213 | 672.118 | 1.573× |
| YOLOv8s | 4 | 1003.213 | 1248.062 | 1.244× |
| YOLOv8s | 8 | 1310.805 | 1486.804 | 1.134× |

The historical RTX 4060 Laptop B1 references are 1066.07 and 624.764 infer FPS
respectively. This short desktop-versus-laptop comparison supports the opt-in
implementation, without establishing same-class hardware or pipeline parity.
All 36 raw log digests were verified. #984 archives the complete provenance,
ranges, commands and native test logs in
`results/20261203-provider-graph/`. Pipeline throughput, matched-load p99,
metadata/looping checks and sustained resource acceptance remain open in #984.

## Pipeline capture recovery follow-up

The first real-model B8 pipeline check caught a capture-invalidated stream that
the synthetic failure hooks did not reproduce. A tests-first regression now
calls a forbidden synchronization during an actual capture; it initially failed
five completion/retry/resource assertions. Recovery retires the invalidated
stream instead of retrying `EndCapture` on released HIP capture state, then
completes through a fresh ordinary stream. A failed replacement-stream creation
propagates without output views and succeeds on retry. Timing mode records
capture/replay/ordinary/fallback counts so an enabled control is not mistaken
for successful graph use.

All eight focused native provider and graph-enabled nvinfer gates pass after
this correction (22.61 s). The original failed pipeline and red regression log
are retained. The next pipeline series must use the corrected source revision;
the earlier public-wrapper series remains bound to `122156ad`.

A second B8 run showed that recovering the provider stream does not repair a
frontend synchronization rejected concurrently by HIP. Capture creation now
requires the hidden private `mgx_graph_capture_scope` startup helper. Admission
defaults closed and sealing is irreversible for the context. Replay remains
available after sealing. Program-owned device input capacity, filled with a
bounded D2D copy, keeps captured addresses stable across full/partial batches
and changing caller pointers. No system-memory input copy is introduced.

Tests first established the missing admission integration and two lost-replay
failures after sealed pointer changes. All four provider gates now pass (3.48 s),
including actual invalidation, setup failure/retry, staging-copy failure, finite
full outputs, no late capture and destruction. #996 integrates the startup
scope in nvinfer; #984 must update its public-wrapper warm-up and remeasure the
corrected revision. The original `122156ad` speedups remain historical evidence,
not performance claims for this revised staging path.

## Review corrections: staging cost, default path, retired streams

Input staging into program-owned storage is now paid only while replay is
possible: the switch is on, no failure has disabled the graph, the program
stream can capture, and capture is admitted now or a graph is already captured.
Otherwise the run binds caller inputs directly, as the default does, and staging
that is no longer needed is freed at the next binding update. The switch alone,
without admission, therefore allocates and copies exactly like the default; the
provider gate compares the two in one process.

A failed destruction of an invalidated capture stream no longer leaves the
context failing forever. The stream is abandoned (never waited on or destroyed
again), a fresh ordinary stream replaces it, and the same run completes
ordinarily. The failure matrix has a case for it next to the create-failed one.

With `MAINSTREAM_MIGRAPHX_GRAPH` unset the success path is the pre-existing one:
`hipStreamCreate`, no event, no staging, one `run_async` plus one stream
synchronization. A retry after a failed run again goes straight to execution
with no drain before it, and the run-time metadata lookup failure reports
through the context error string like every other run failure. What still
differs from before on the default path, deliberately:

- program teardown synchronizes the program stream before destroying it;
- each run does one extra lookup of the program's cached parameter metadata
  (registry mutex and list walk) to pass the admission state;
- MIGraphX loader publication is mutex-serialized and the compile-target
  snapshot is atomic.

These corrections were made on a machine without ROCm. The four provider gates
and the graph-enabled nvinfer gates have not been rerun on them, so the pass
counts above describe the revision before this section.
