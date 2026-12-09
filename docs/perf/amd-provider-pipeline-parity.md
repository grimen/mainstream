# AMD provider versus pipeline throughput

Status: all 39 canonical observations and native/local raw-data audits completed (#1003, consuming #1004 unchanged). The separate N16/capacity-eight supplement and its local raw-data audit are also complete. B1 reaches the 95% working target; other tested full graphs retain measured gaps. N16's total streaming memory bound remains unproven. Short diagnostics are labelled separately; 95% is an optimization target, not a correctness requirement or a guarantee for every full graph.

The comparison uses RX 7900 XT (`gfx1100`), YOLOv8s, FP16 provider execution, and the same effective inference batch. The model SHA256 is `b35a053ce4c2eefe2d6ca47f982a5f5f4a50a47c077c3ee12b2a1fffffe9a5b7`. Provider FPS counts useful samples through public `provider_run`, including synchronous completion and output release, with resident normalized, zero-valued device tensors. Pipeline FPS counts useful source frames after decode, conversion, mux, inference, postprocessing and message conversion.

Two measured avoidable costs were dense output readback/CPU parsing and converter synchronization with unrelated GPU work. Both are reduced by the changes below. The residual gap is consistent with concurrent inference, conversion/copies and scheduling sharing the GPU, plus full-graph metadata work. The diagnostics establish contributions and useful improvements; they do not prove an exclusive breakdown of the remaining gap or that it is unavoidable. The current tiled-to-linear VA path still performs a GPU copy.

## Completed throughput cohorts

Every entry is a median of three 300-second runs; parentheses give observed
minimum–maximum, not a confidence interval. Collector validations pass for all
15 pipeline and nine provider runs, and archive revalidation passes.

| Graph / effective inference batch | Historical pipeline FPS (range) | New pipeline FPS (range) | Matched provider FPS (range) | Pipeline/provider | Change of medians vs historical, all changes combined |
|---|---:|---:|---:|---:|---:|
| N1 / B1 | 474.03 (not in committed summary) | 686.31 (661.67–692.03) | 665.37 (662.70–682.27) | 103.1% | +44.8% |
| N4 / B4 | 860.09 (not in committed summary) | 1,010.75 (995.14–1,013.23) | 1,206.46 (1,187.19–1,225.75) | 83.8% | +17.5% |
| N8 / B8 | 943.94 (935.52–948.92) | 1,036.24 (1,033.19–1,103.54) | 1,456.20 (1,450.84–1,460.86) | 71.2% | +9.8% |
| N4 / B4 + IOU | 858.31 (not in committed summary) | 951.01 (931.52–955.82) | 1,206.46 (1,187.19–1,225.75) | 78.8% | +10.8% |
| N16 / mux16 / infer4 | 795.75 (not in committed summary) | 1,026.46 (967.48–1,043.87) | 1,206.46 (1,187.19–1,225.75) | 85.1% | +29.0% |

### What the change column does and does not attribute

The last column compares medians of this run with medians of the historical
baseline. That baseline is a different runtime revision measured in a different
session, so the column contains **every** change between the two, not the
output-decoding change alone. Two separate diagnostics, taken on different
builds and therefore not additive, are the only evidence for a split:

| Change | B8 pipeline FPS | Basis |
|---|---:|---|
| Converter synchronization ([converter report](converter-stream-parity.md)) | 979.45 → 1,068.75 (+9.1%) | medians of three alternating twenty-second pairs; ranges 974.35–997.20 and 1,062.80–1,096.20 |
| HIP output decoding (this change) | 944.0 → 965.6 (+2.3%) | **one** ten-second observation per mode, no repeat and no range |

On these diagnostics the converter change is by far the larger effect. The decoder's
own throughput benefit rests on that single ten-second observation, which is
smaller than the run-to-run spread reported here, and is therefore not an
established effect. What the decoder evidence does establish is the reduction of
output/metadata API cost (see the stage costs below), not a throughput gain of a
given size. No sustained comparison of `MAINSTREAM_NVINFER_YOLO_GPU=0` against
`1` exists on the final runtime; the sustained follow-up covers inference
overlap only. Three alternating pairs of that control would settle the split.

Run-to-run spread is as large as some of these effects. The three B8 runs are
1,103.54, 1,033.19 and 1,036.24 FPS, a 6.8% spread; the N16 runs are 1,026.46,
1,043.87 and 967.48 FPS, a 7.9% spread. For B8 the historical range is in the
committed [baseline report](../../tests/perf/ds_parity/results/20261203-msgprobe-final-abi/REPORT.md)
and does not overlap the new one: from range end to range end the change lies
between +8.9% (1,033.19 / 948.92) and +18.0% (1,103.54 / 935.52), with three
runs on each side. For the other four cells the committed baseline summaries
hold medians only; their three-run ranges are in the baseline archive and are
not reproduced here, so those percentages are differences of medians with no
baseline spread beside them. None of the percentages is a confidence interval.

B1 reaches the working target. The remaining matched shortfalls are 16.2% at
B4, 28.8% at B8, 21.2% with IOU, and 14.9% for N16/capacity-four. The pipeline
uses two inference contexts; the isolated provider benchmark uses one. Their
different concurrency explains why a pipeline/provider ratio can exceed 100%.
All three capacity-four graphs share the same fresh B4 provider series.

## N16 capacity check

A separate configuration experiment keeps sixteen sources and mux batch sixteen,
but requests PGIE batch eight rather than sixteen. The existing runtime then
executes at actual capacity eight, verified from inference counters and finite
stage receipts. Runtime, plugins, model, precision and full-graph controls match
the canonical run; no runtime source changes are introduced by this experiment.

| Actual inference capacity | Pipeline FPS (three-run range) | Matched provider FPS (three-run range) | Pipeline/provider |
|---|---:|---:|---:|
| Four, canonical policy | 1,026.46 (967.48–1,043.87) | 1,206.46 (1,187.19–1,225.75) | 85.1% |
| Eight, separate configuration | 1,032.67 (971.31–1,040.10) | 1,445.70 (1,443.82–1,446.36) | 71.4% |

These are medians of three alternating 300-second pipeline/provider runs.
Capacity eight changes pipeline throughput only 0.6%, with overlapping ranges;
this is insufficient evidence to recommend a default change. Its higher isolated
provider throughput does not translate into a corresponding full-graph gain.
The different provider denominators reflect the different execution shapes.

The three twenty-second probes had a 1,087.30 FPS median, demonstrating why those
short observations cannot replace sustained measurements. Finite EOS receipts
cover all 992 frames at each stage. The separate latency/resource preflights
pass, but last only thirty seconds and do not establish a streaming-memory bound.
All thirteen observations are rechecked from raw files by the
[supplement audit](../../tests/perf/provider_pipeline_parity/results/20261204-capacity8/AUDIT.json).
Its archive contains 131 hashed files, 4,605,859 bytes, SHA256
`0b5c27be24166f594cf6e217a5eddb8ca5abe82357b21c0b617aa4e64bf342ae`;
the canonical archive retains the matching full runtime/source artifacts.

## Cumulative stage costs

These are medians of whole-process cumulative API costs divided by useful
executed samples. They include startup, discarded work and draining, and overlap
across contexts. They are **not exclusive wall-time stages** and must not be
added to predict pipeline FPS. Preprocessing includes its completion wait.

| Graph | Useful inference-slot fill | Preprocess ms/sample | Provider API ms/sample | Output/metadata ms/sample |
|---|---:|---:|---:|---:|
| N1 / B1 | 100.000% | 0.0402 | 2.1154 | 0.0933 |
| N4 / B4 | 99.977% | 0.0256 | 1.1112 | 0.0504 |
| N8 / B8 | 99.959% | 0.0176 | 0.7534 | 0.0308 |
| N4 / B4 + IOU | 99.995% | 0.0219 | 0.9332 | 0.0458 |
| N16 / infer4 | 99.812% | 0.0268 | 1.1184 | 0.0482 |

Padding is negligible in these runs. B8 output/metadata handling is about 96.7%
lower than the historical ~0.94 ms/sample, while pipeline throughput improves
9.8% against the historical baseline with all changes combined (see the
attribution above; the decoder-only observation is +2.3% from one ten-second
run). Concurrent stages had hidden much of that original work. The isolated B8
provider takes about 0.687 ms/sample; its API calls average 0.753 ms/sample inside
the busy graph. Conversion/copies, scheduling and shared GPU execution remain
contributors. These observations do not establish an exclusive attribution of
the residual gap to one operation.

## Offered-load latency

One separate 300-second cohort per cell offers 30 FPS/source. Timestamps begin
at decoded-source output after emission pacing and end at metadata output after
message conversion. Decode upstream of that source point is outside this
latency metric. The cohort drains before teardown; maximum-throughput FPS is
kept separate. The local raw-CSV recheck passes for every cohort.

| Graph | Observed aggregate FPS | p50 ms | p99 ms | Historical p99 ms |
|---|---:|---:|---:|---:|
| N1 / B1 | 30.00 | 138.60 | 239.22 | 240.49 |
| N4 / B4 | 120.01 | 143.93 | 244.22 | 246.80 |
| N8 / B8 | 239.89 | 167.52 | 264.17 | 267.52 |
| N4 / B4 + IOU | 120.00 | 149.80 | 248.40 | 250.65 |
| N16 / infer4 | 478.80 | 174.37 | 283.07 | 276.37 |

The historical values are three-run medians; the new values are single cohorts,
so these differences do not establish statistical improvements. N16 p99 is
2.4% higher in this observation. Identity/metadata errors and pending frames
are zero, and every source satisfies the offered-progress check.

## Extended resources and scope of the result

The B8 and N16 observations each contain 900 steady resource samples, with
benchmark-PID API counters, all-source progress and balanced observed ownership
at teardown. Instrumented resource-run FPS is kept out of the throughput table.

| Scope | B8 | N16 / infer4 |
|---|---:|---:|
| Observed RSS range, MiB | 1,191.87–1,244.07 | 1,279.96–1,470.65 |
| File descriptors | 364 | 716 |
| HIP pinned bytes | 3,763,272 | 1,881,640 |
| Live HIP streams / events | 12 / 10 | 20 / 10 |
| Live external imports / mappings | 80 / 160 | 160 / 320 |
| Live VA surfaces | 160 | 320 |

The handle and pinned-storage scopes above stay constant during measurement,
and all observed API ownership groups finish at zero. This establishes reuse
and balanced retirement of those scopes. It does not establish a bound for the
whole streaming process: N16 total live HIP allocations rise from 594 to 880
(peak 886), and its final three 100-second RSS medians rise through 1,354.09,
1,370.46 and 1,459.80 MiB. Component attribution remains open under the existing
[N16 resource follow-up #976](https://github.com/grimen/mainstream/issues/976).
The observation store is preallocated and prefaulted. Successful teardown is
distinct from bounded streaming retention; the raw counter audit deliberately
leaves its bounds verdict unassessed.

The [resource summary](../../tests/perf/provider_pipeline_parity/results/20261204-final/RESOURCE_SUMMARY.json)
retains all nine RSS bins, live-allocation ranges, final ownership counts and
the raw-file digests. Native tests additionally prove fixed-shape private-buffer
reuse, stream retirement, and failure/retry behavior.

## Sustained baseline

These are medians of the frozen three-run, 300-second baseline; they are not results of the new implementation.

| Effective batch / graph | Provider samples/s | Pipeline frames/s | Pipeline/provider |
|---|---:|---:|---:|
| B1 | 679.95 | 474.03 | 69.7% |
| B4 | 1,211.68 | 860.09 | 71.0% |
| B8 | 1,447.61 | 943.94 | 65.2% |
| B4 + IOU tracker | 1,221.82 | 858.31 | 70.2% |

The historical N16/full-mux-B16 graph executes inference in capacity-four chunks; its 795.75 pipeline FPS must be compared with B4 provider execution, not the separately measured B16 provider rate. A separate public-provider B16 supplement establishes B16 capability but does not change this pipeline policy.

Full baseline spreads, protocols and immutable archives are in [the final baseline report](../../tests/perf/ds_parity/results/20261203-msgprobe-final-abi/REPORT.md). Provider runs exclude preprocessing, decoding, parser work, metadata and source scheduling. Offered-load p99 latency is a separate measurement from maximum throughput.

## Output decoding change

The open reference parser explicitly advertises one private, versioned capability for `NvDsInferParseYoloV11`. The runtime never selects acceleration from a callback name alone. An opted-in, contiguous FLOAT `[B,4+C,A]` output can be scanned and decoded on HIP. It transfers candidate counts and surviving candidates, restores anchor order, and uses the existing CPU thresholding, clustering/NMS, coordinate transformation and metadata attachment.

Unadvertised custom parsers, unsupported shapes/types/strides, full tensor-metadata requests and nonfinite tensors retain the existing CPU path. A failed decoder storage allocation disables the decoder for that engine and keeps the CPU callback; decode failures propagate, and pending work retains its referenced provider output/context until retirement succeeds. Private device and pinned storage are reused, with bounded capacity and no detection truncation. `MAINSTREAM_NVINFER_YOLO_GPU=0` forces the original callback path for controlled comparisons. Public provider and NVIDIA interfaces are unchanged.

Native tests compare candidate fields exactly with the open CPU implementation, including threshold equality, class ties, clipping, sparse/dense output, full and partial B1/B4/B8 batches and anchor order. Integration tests compare metadata through clustering, letterbox transforms and reversed source/batch mappings, verify dense tensor-metadata fallback and nonfinite fallback, and check output release. Fault tests cover allocation, copy and synchronization failure, retained ownership and fixed-shape buffer reuse.

## Short measurements and causal limits

One ten-second B8 comparison, with five discarded seconds, observed:

| Same build / graph | Frames or samples/s |
|---|---:|
| Full pipeline, CPU reference callback | 944.0 |
| Full pipeline, opted-in HIP decode | 965.6 |
| Public provider, B8 | 1,479.31 |

Across the two pipeline inference contexts, output/metadata time drops from approximately **0.932 to 0.029 ms per sample**. Provider time remains approximately **0.68 ms per sample**. All source-progress, metadata, device-input, graph-replay and teardown validations pass; the HIP decode counters show positive coverage and no fallback. This single observation improves pipeline throughput about 2.3%, despite removing about 97% of the measured output-stage time. Summed context costs overlap and cannot be subtracted from elapsed pipeline time to predict a new FPS.

A separate twenty-second ablation observes:

| Diagnostic graph | Frames/s |
|---|---:|
| Full graph, HIP decode | 958.8 |
| Inference skipped after the initial batch | 1,718.35 |
| Inference skipped, message conversion removed | 1,792.35 |
| Inference enabled, message conversion removed | 1,008.8 |

Removing message conversion deliberately violates the full-graph payload validator; those runs remain marked invalid for parity and are used only as labelled diagnostics. The skipped-inference rate shows that the standalone front end can exceed the B8 provider rate. It does **not** establish that the same rate is possible concurrently with inference.

A separate synchronization-only observer records 964.75 pipeline FPS and 1,471.05 provider FPS. In its pipeline trace, each of 25,045 converted frames incurs two converter-origin device-wide calls: input `nv_va_surface_sync_for_device` (5.90 seconds cumulative) and `hip_launch_convert` completion (10.09 seconds cumulative). These API totals include startup/teardown around the twenty measured plus five discarded seconds; concurrent waits overlap. The observer changes no API arguments or results and passes a concurrent stub regression. These traces motivated the converter follow-up described below, while preserving public input coherence.

## Evidence and verification

The converter follow-up is implemented and documented in the [converter report](converter-stream-parity.md). It retains generic input coherence, carries a readiness proof only for the current completed private VA borrow, and completes conversion on a reused nonblocking stream. Its three alternating twenty-second B8 checks improve the median from 979.45 to 1068.75 FPS (9.1%), with ranges 974.35–997.20 and 1062.80–1096.20. Narrowing only the final wait had produced a much smaller, overlapping result; the complete change also removes redundant input synchronization. All accepted observations bind to their archived controller and binaries.

A further three-pair B8 diagnostic compares the same final runtime with inference overlap enabled versus disabled. Medians are 1063.75 versus 815.20 FPS; ranges are 1010.90–1112.35 and 764.40–824.40. Overlap remains enabled. A single isolated provider context is not a hard throughput ceiling for a graph using two inference contexts, especially at B1. Conversely, conversion, preprocessing, copies and inference can compete for GPU execution and bandwidth. Stage sums overlap and do not provide exclusive wall-time attribution.

The actual decoded VA allocation is tiled. The current portable HIP row-pointer path requires a completed linear copy before conversion; zero host bridges do not imply zero GPU copies. Its producer readiness and the remaining copy costs are detailed in the converter report. A future borrowed-output, direct tiled-input or fused preprocessing path needs an explicit layout and ownership contract; that architect question is tracked in [#1007](https://github.com/grimen/mainstream/issues/1007). This report does not call every remaining overhead unavoidable or assign the entire residual gap to one component.

The isolated experiment root is `provider-pipeline-1003` on the native lab host. `smoke-r1`, `frontend-r1` and their raw logs/CSV/configuration/telemetry records remain separate from historical evidence. The [initial archive and raw-data audit](../../tests/perf/provider_pipeline_parity/results/20261203-initial/AUDIT.json) contain 177 hashed members, runtime binaries and the source of the new decoder. The archive SHA256 is `98fd8774bc0686e75be153bc3dfdf5164b9685e578b3ab0ecdeb6e0e72c94539`; large input assets and compiled MXR caches are represented by their recorded digests. Relocated log, CSV window, useful-rate, binary and source-identity checks pass.

The integrated root is `provider-pipeline-final-1003`. Its
[canonical archive audit](../../tests/perf/provider_pipeline_parity/results/20261204-final/AUDIT.json)
recomputes every accepted raw rate/CSV window, model and batch match, GPU-decode
coverage, graph replay, source identity and resource ownership check. Native and
local re-audits pass. The archive contains 4,878 hashed files and is 40,602,627
bytes, SHA256 `a24e93e6a5adc98b94a6854d3c51a27391ecfec70d8d12de131cdfeaebe75c52`.
It includes runtime binaries/plugins, the declared source closure and build
recipes, controller versions, configuration, per-run observations and rejected
preflight evidence. Large model/video/compiled-cache inputs are represented by
their digests. Compiled-cache hashes are captured before and after each run.
The runtime source revision is `8ce28c2b`; later commits add report/diagnostic
tools without changing that measured runtime. `audit_final.py` checks this
rather than trusting the recorded value: it exports the declared source trees
of the commit named in `ARCHIVE.json` and requires the same 1,921-file closure,
path for path and digest for digest, as the archived measured sources. If the
commit is not present in the checkout the audit says so on standard error and
skips only that comparison. `archive_final.py` no longer writes a fixed
revision: it takes `--checkout` and `--runtime-commit`, refuses to archive when
the measured sources differ from that commit, and records the full commit id.

The audits raise explicit errors instead of using `assert`, so they check the
same things under `python -O`. Plugin, benchmark-binary, controller and
observer digests must be found at their expected archive paths, not merely
somewhere in the archive, and follow-up durations are taken from each
follow-up's recorded command line rather than from the result being checked.
The committed archives pass both audits unchanged and reproduce the committed
`AUDIT.json` files byte for byte.

### How the derived files are produced

| File | Producer | Inputs |
|---|---|---|
| `SUMMARY.json` | `summarize_final.py` | `sustained-r1/final-comparison.json` (protocol, times, per-cell summary, latency cohorts, controls, launch environment copied unchanged), its SHA256, the model digest shared by all rows, and the archive SHA256 from `ARCHIVE.json` |
| `RESOURCE_SUMMARY.json` | `summarize_final.py` | for each `resource` row: its evidence JSON, `*.resources.jsonl` and `*.api.<pid>.jsonl` |
| `STAGES.json` | `stage_summary.py` | the `gpu` rows' logs |
| `throughput.svg`, `throughput.png` | `plot_summary.py` | the manifest summary |
| `AUDIT.json` | `audit_final.py`, `audit_capacity.py` | the whole archive |

In `RESOURCE_SUMMARY.json`, `resource_summary` and `api_metrics` are copied
from the evidence (`api_metrics` keeps the retained handle and heap scopes
`hip_*`, `va_*` and `glibc_heap.*`; cumulative copy-byte and pool-call counters
stay in the raw evidence). `bins` are medians of `rss_kib / 1024` over
consecutive 100-second, right-open bins of the measurement window.
`final_api_counts` is the single final counter sample. `interpretation` is the
only authored text; it is a constant in the script, not a computed value.

From `tests/perf/provider_pipeline_parity`:

```sh
python3 summarize_final.py results/20261204-final          # write both files
python3 summarize_final.py results/20261204-final --check  # exit non-zero on any difference
```

Both commands verify the archive SHA256, unpack only the manifest and the six
resource files they need, and take a few seconds. The committed files are
reproduced byte for byte. `audit_final.py` runs the same comparison on the
fully unpacked archive, so an edited summary fails the audit. The check is not
a CTest case because it reads the 40 MB archive; the functions behind it are
covered by `test_summarize_final.py` on synthetic evidence, registered with
CTest alongside the other harness tests as `provider_pipeline_harness_*`.

The [summary](../../tests/perf/provider_pipeline_parity/results/20261204-final/SUMMARY.json)
and [per-run stage costs](../../tests/perf/provider_pipeline_parity/results/20261204-final/STAGES.json)
bind derived tables to the raw manifest/log digests. The plot's error bars show
three-run minimum–maximum ranges.

![Throughput and matched provider ratios](../../tests/perf/provider_pipeline_parity/results/20261204-final/throughput.svg)

The initial controller records binary, plugin, input, configuration and source hashes, explicit CPU/HIP controls, graph and GPU-decode coverage, exact measurement windows, all-source progress and run spread. It rejects missing, duplicate, failed or mismatched provider/pipeline series. Its 3,004-file source/include comparison passes. The integrated run additionally matches 1,921 declared source/header/CMake inputs with the local checkout; 47 selected link/dependency records contain no closed-library inputs. The canonical boundary script scans zero build files in this CMake tree, so its empty clean scan is not used as actual link coverage.

All thirteen focused native tests pass in the integrated build, including the four new inference targets, staging, custom-parser contract, clustering, overlap, device inference and converter tests. All five focused CPU CTests pass after guarding HIP-only declarations. The existing secondary-crop assertion in `test_nvinfer_custom_parser.c:223` fails both with the changed engine and with the unchanged baseline engine relinked into the same regression; both logs and compile/link commands are preserved. The canonical linker oracle also reports pre-existing `nvds_meta` version-function and `provider_migraphx` INT8-symbol golden mismatches in unchanged dependency implementations. Its native run additionally reports the unchanged `gst_helper` stream-EOS family. These results do not establish that the entire repository gate is green.

The final protocol uses separate thirty-second warm-ups, three 300-second useful-rate observations per pipeline cell and per effective provider batch, and ten discarded pipeline seconds before every measured window. It separately collects one 300-second offered-load cohort at 30 FPS/source for each cell, and 900-second B8/N16 resource observations. Finite EOS stage receipts and repeated short-file looping are separate correctness diagnostics. An initial resource preflight used an unscoped observer filename and was rejected; the corrected collector uses `%p` filenames and accepts only samples from the actual benchmark PID.

The measured optimizations improve every canonical pipeline cell, but reach the
working provider-throughput target only at B1. Increasing N16 inference capacity
alone does not close the gap. Further copy/layout work needs the contract tracked
in #1007; N16 streaming-memory attribution remains under #976. Independent review
is required before merge. Neither the unmet throughput targets nor the unproven
whole-process memory bound is presented as resolved.
