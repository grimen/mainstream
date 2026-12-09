# Packet #999 — Retained primary output staging

**Issue:** #999  
**Branch:** `packet/perf-primary-output-stage`  
**Priority:** P1  
**Effort:** L

## Contract and ownership

Stack on #998. Own `src/libs/gstelements/nvinfer/**`,
`tests/libs/gstelements/nvinfer/**` and this packet. #984 owns all benchmark
harness and evidence. Never edit frozen headers, provider semantics, external
parsers, upstream code or other ownership trees.

Retain bounded output-host capacity per independent engine and stage selected
primary device outputs once per eligible sample using pinned host memory and a
private nonblocking copy stream where supported. Transfer only actual samples,
allowing readback and parsing to interleave between engines while keeping one
provider execution per inference chunk. Preserve synchronous provider
output lifetime, dtype/shape/partial-batch slicing, external parser
serialization, detections and tensor/metadata lifetime. No late graph capture
or hidden global device synchronization. Every error/teardown path retires
owned stream and pinned buffers safely. A fallback must be explicit, measured
and incapable of consuming stale output. Keep legacy paths unchanged.

## Tests first and verification

Native allocation/copy/stream observers plus real numerical outputs must prove:
fixed-shape calls reuse capacity; contexts never alias; partial/full batches and
changed values preserve exact detections/tensors; failed allocation/copy/wait
never attaches stale metadata; and teardown balances owned resources. Run
primary, parser, numerical-device and graph regressions. No FPS assertions.

One AMD HIP workload at a time. Prepare tests now, then wait for the frozen
#984 baseline before running GPU gates or native builds that could confound it.
Do not implement until the new gate is observed failing on the old path.
Compare alternating matched pipeline observations before attributing benefit.

## Done criteria

Native gates and failure paths pass, measured evidence is preserved by #984,
a draft PR targets main with `Closes #999` and `Refs #55`, and issue/project
state is synchronized. Independent cross-family review remains required.

## Verification progress (2026-12-03)

- Tests-only `fbe631af`: native gate failed with 25 staging/reuse/error assertions;
  the numerical and detection checks passed.
- Implementation `2bf5c149`: primary staging and numerical/device/parser gates
  passed with graph replay enabled. The combined #1000 stack passed 12 native
  gates in 45.65 seconds, including mux, batching, EOS, graph and parser checks.
- Pinned storage and the copy stream belong to each engine. Downloads finish
  before parsing, while attached tensor metadata retains its independent owned
  buffers. A stream that cannot drain stops further execution; close retries
  retirement and retains referenced storage if completion remains unconfirmed.
- #984 archived 24 alternating short B1 observations. Output staging raises
  three-run median throughput from 386.07 to 410.07 FPS (+6.2%), with disjoint
  run ranges and overlapping matched-load p99 ranges. Raw evidence and native
  gates are in `tests/perf/ds_parity/results/20261203-staging-streams-b1/`
  on the acceptance branch. Final sustained acceptance and independent review
  remain pending.

- The combined runtime `25c439e1` now completes all 30 sustained pipeline runs.
  Raw post-collection audit passes; all five matched-load p99 and zero-copy
  gates pass. B1 is 31.3% above the prior AMD sustained series; larger cells are
  2.4–8.6% lower under separate, unpinned-clock runs. The combined result does
  not isolate staging's contribution. Evidence is in #984's
  [sustained report](https://github.com/grimen/mainstream/blob/4bafc419/tests/perf/ds_parity/results/20261203-msgprobe-sustained-r2/REPORT.md).
  Sustained provider, internal-resource and independent-review acceptance remain
  pending.

- Alternating B8 observations now reproduce a larger-batch regression: baseline
  886.03 FPS (872.33–889.10), staging 699.90 (694.00–763.27), combined 728.33
  (722.03–782.73). All twelve observations pass raw audit, with disjoint
  baseline/staging ranges. Performance acceptance is reopened while the output
  copy/host-memory path is investigated; the B1 benefit does not close this cost.
  Evidence: [B8 attribution](https://github.com/grimen/mainstream/blob/d06d25a5/tests/perf/ds_parity/results/20261203-staging-streams-b8/REPORT.md).

## Actual-sample readback revision

Tests-only commits `0ca9a105` and `4a4decd8` add an actual-sample D2H byte
budget and an error after the first completed sample. On the former whole-batch
path, the native gate fails three padded-row byte checks and two interleaving
checks. Implementation `779a0e63` stages each actual sample into reused pinned
storage before parsing, while retaining one provider execution per chunk.
Seven native gates pass with graph replay enabled, and numerical/device plus
staging checks pass again with graph replay disabled. Exact tensor values,
independent metadata ownership, clean retries and repeated-wait lifetime
protection remain covered. A later sample failure rejects the batch and leaves
failed/later samples without stale metadata; the existing caller drops failed
batches. Alternating B1/B8 performance acceptance is running and remains open.

The completed short comparison passes raw audit for all 24 observations. B8
actual-sample readback reaches median 942.20 FPS (923.10–992.30) versus 767.47
(754.33–799.87) for whole-batch readback: +22.8% with disjoint ranges. Its range
overlaps the pre-staging baseline, so the prior regression is recovered without
claiming a further improvement over that baseline. B1 ranges overlap at
475.47 versus 477.57 FPS. The
[raw evidence and gates](https://github.com/grimen/mainstream/blob/08d1d95d/tests/perf/ds_parity/results/20261203-sample-staging-b1b8/REPORT.md)
are archived by #984. The full sustained matrix and resource/loop checks are
running on frozen combined runtime `0645bb53`; their acceptance remains open.
