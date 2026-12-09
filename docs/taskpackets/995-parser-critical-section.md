# Packet #995 — Narrow custom bbox parser serialization

**Issue:** #995  
**Branch:** `packet/perf-parser-critical-section`  
**Priority:** P1  
**Effort:** M

## Contract and ownership

Keep unknown external bbox parser callbacks serialized. Independent engine
output staging and postprocessing must progress outside that callback lock.
Preserve parser failure/no-fallback behavior, detections, thresholds/clustering,
coordinate conversion, metadata lifetime and independent contexts. Never assume
an external parser is reentrant. No frozen interface or upstream parser edits.

Own `src/libs/gstelements/nvinfer/**`,
`tests/libs/gstelements/nvinfer/**`, and this packet. Stack on packet #996
(branch `packet/perf-graph-startup`, pull request #997). Issue #984 owns
benchmark tooling and evidence; its pull request is #985 (branch
`packet/perf-parity-acceptance`). Do not edit other trees or other packets.

## Tests first and verification

A deterministic two-context native gate holds one callback while requiring
another context's output D2H staging to finish. Callback overlap remains
forbidden and both frames retain the fixture's known detection. Run numerical,
custom parser failure, partial/full batch and tensor lifetime regressions on
RX 7900 XT. One HIP workload at a time; no FPS assertions. Compare matched short
pipeline observations before attributing benefit. Final sustained, matched-load
p99, metadata/looping and resource acceptance remain #984.

## Done criteria

Native gates and measured evidence are reviewable, PR targets `main` with
`Closes #995` and `Refs #55`, and issue/PR/project state is synchronized.
Independent cross-family review is required.

## Native correctness progress

The tests-first gate reproduced one failure: output D2H could not finish while
another context's external callback was held. Serialization now covers only the
external bbox callback in the C++ ABI bridge, using an exception-safe lock.
Layer construction, output staging, clustering, coordinates and metadata remain
independent. Unknown external callbacks still never overlap.

The new gate and numerical/lifetime regressions pass with graph replay enabled.
The broader default suite passes six of seven checks; the remaining secondary
crop assertion at `test_nvinfer_custom_parser.c:223` is the same failure already
reproduced on clean `main` and tracked in #988. Its failed log is preserved;
this packet does not change crop semantics. Six graph-enabled parser-contract,
cluster, functional, scheduler and numerical-device gates pass. Matched pipeline
performance evidence remains pending before any benefit is attributed.

## Matched performance evidence

Three alternating 30-second post-discard runs per revision show YOLO11n B4
743.39 FPS (730.42–780.13) before versus 1,022.18 (1,010.30–1,022.52) after,
+37.5% with disjoint ranges. YOLOv8s B4 and both B1 comparisons have overlapping
ranges and remain inconclusive. All 32 short observations pass source progress,
graph replay and clean exit. Verified raw logs, controls,
configuration/cache/build hashes and native test logs are preserved under
`tests/perf/ds_parity/results/20261203-parser-scope/`. That directory is not on
this branch: it lives on the #984 evidence branch (pull request #985, as of
`5504de10`). These diagnostics do not replace sustained or latency acceptance.

## Follow-up admission experiment withdrawn

A private FIFO callback gate passed CPU ordering/exception tests and six native
correctness gates, but its alternating B1/B8 throughput ranges overlap the
existing mutex baseline. B8 medians are 776.97 FPS baseline versus 757.87 FIFO;
B1 is 474.17 versus 478.80. No benefit is established. Commit `0f981716`
withdraws the candidate and restores the original narrow callback lock and tests.
The original optimization remains unchanged and awaits independent review.
The #984 evidence branch (pull request #985, commit `5504de10`) retains all
sixteen raw observations, candidate sources, native gates and CPU red/green
evidence in the
[rejected experiment report](https://github.com/grimen/mainstream/blob/5504de10/tests/perf/ds_parity/results/20261203-parser-fair-gate-rejected/REPORT.md).
