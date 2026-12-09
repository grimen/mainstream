# Packet #1000 — HIP producer stream completion

**Issue:** #1000  
**Branch:** `packet/perf-stream-waits`  
**Priority:** P1  
**Effort:** L

## Contract and ownership

Stack on #999. Own `src/libs/gstelements/mux/mux_hip.{c,cu,h}`,
`src/libs/gstelements/nvinfer/nvinfer_preproc_hip.{c,cu,h}`,
`tests/libs/gstelements/mux/**`, `tests/libs/gstelements/nvinfer/**` and this
packet. #984 owns all benchmark tooling/evidence. No frozen interface, provider
semantics, upstream file or other runtime tree changes.

These producers submit their kernels/copies to the HIP legacy default stream.
Their synchronous entry points and deferred completion helpers must complete
those writes before returning, while leaving unrelated nonblocking streams
independent. Preserve pixels/tensors, errors, buffer/map lifetime, partial/full
batches, CPU fallback, EOS and teardown. No late graph capture, premature reuse
or new steady allocation churn. Cold setup and legacy host-memory paths remain
separate from the warm device-source/device-destination independence gate.

## Tests first and verification

A bounded GPU hold on the producer stream must prevent premature return. After
releasing that hold, each producer must finish while a second held nonblocking
stream remains pending. Use a third stream for release, and a device wall-clock
timeout on both holds so a failing gate cannot leave an infinite kernel. Warm
all resource setup on the same worker thread before the gate. Check exact mux
pixels and known preprocess values; no FPS assertions.

Prepare tests while #984 measures. Do not run another HIP workload or confound
its native measurement with builds. Observe the old path failing before
implementation. Then run mux, preprocess, numerical-device and graph regressions
and compare alternating B1 observations plus matched-load p99 before any benefit
claim. Final sustained acceptance remains #984.

## Done criteria

Native gates and failure paths pass, evidence is retained by #984, draft PR
targets main with `Closes #1000` and `Refs #55`, issue/project state synchronized,
and independent cross-family review remains required.

## Verification progress (2026-12-03)

- Test setup fixes explicitly enable HIP in the mux test directory and include
  GLib before HIP compatibility macros. The neutral color reference uses the
  existing byte-rounded BT.601 contract (77 for Y=82 and U=V=128). Earlier setup
  and wrong-color failures are retained separately in #984 evidence.
- Tests-only `6fd746b7`: all pixels/tensors pass, with exactly 12 expected ordering
  assertions across six synchronous/deferred cases.
- `dc6eb61b`: all six cases pass in 0.90 seconds. Device copies queue on stream 0
  and producer completion waits on that stream. Existing host fallback paths and
  mean-file handling keep their prior behavior.
- Combined with #999 at `319e7921`, all 12 selected native mux, EOS/batch,
  preprocess, primary, parser, graph and allocation gates passed in 45.65 seconds.
  #984 archived alternating B1 evidence: 410.07 FPS with staging becomes 480.47
  FPS with producer-stream completion (+17.2%), with disjoint throughput ranges
  and overlapping matched-load p99 ranges. The combined improvement over the
  386.07 FPS baseline is 24.5%. These are three-run 30-second diagnostics;
  final sustained acceptance and independent review remain pending. Raw runs
  and gate logs are in `results/20261203-staging-streams-b1/` on the acceptance
  branch.

- Combined runtime `25c439e1` completes all 30 sustained pipeline runs and passes
  raw post-collection audit. All five p99 and zero-copy gates pass; pipeline FPS
  is 98–132% of the RTX 4060 Laptop reference. Versus the prior AMD sustained
  series, B1 improves 31.3% while larger cells are 2.4–8.6% lower. Separate run
  times and unpinned clocks limit attribution. #984 retains the
  [full evidence and tradeoff](https://github.com/grimen/mainstream/blob/4bafc419/tests/perf/ds_parity/results/20261203-msgprobe-sustained-r2/REPORT.md).
  Provider, internal-resource and independent-review acceptance remain pending.

## Review follow-up (not yet run natively)

- A device composition that fails after queueing an earlier plane now drains
  stream 0 before returning, so a failed call leaves none of its own copies in
  flight. No test injects a HIP copy failure; this path is checked by reading.
- The gate reads pixels and tensor values on the release stream as soon as the
  producer returns, before the test waits on the producer stream itself, and
  checks that the unrelated stream is still pending afterwards.
- Both holds last up to 20 seconds of device wall-clock time. The producer must
  stay blocked for 250 ms and then finish within a quarter of the hold bound,
  so a loaded host does not fail the gate while a producer that waits for the
  unrelated stream still does.
- A skip exits with status 77, which CTest reports as skipped even when a
  library printed before the `SKIP` line.
- `stream_waits` and the mux and preprocess regressions must be rerun on the
  AMD host before these changes count as verified.
