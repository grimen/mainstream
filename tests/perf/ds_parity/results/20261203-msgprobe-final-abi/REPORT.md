# Final sustained runtime evidence

Final runtime `90810df3` completes all thirty 300-second pipeline measurements, twelve supported public-provider measurements, the 31 main resource/loop observations and a corrected 900-second N16 resource follow-up. Transport, raw timing/configuration/artifact audits and runtime identity bindings pass with no errors. Formal acceptance remains incomplete: the available RTX 4060 Laptop and RX 7900 XT are different hardware classes, and independent review is pending. The historical core series has no B16 rate, while a separately audited same-shape supplement is now complete.

## Throughput and latency

| Cell | AMD pipeline FPS | NVIDIA pipeline FPS | Ratio | AMD p99 µs | NVIDIA p99 µs | p99 ratio |
|---|---:|---:|---:|---:|---:|---:|
| B1 | 474.03 | 479.24 | 0.989 | 240494 | 207637 | 1.158 |
| B4 | 860.09 | 594.15 | 1.448 | 246798 | 224567 | 1.099 |
| B8 | 943.94 | 571.39 | 1.652 | 267519 | 258784 | 1.034 |
| B4 + IOU | 858.31 | 587.92 | 1.460 | 250646 | 221787 | 1.130 |
| N16 / full mux B16 | 795.75 | 563.95 | 1.411 | 276368 | 312881 | 0.883 |

All five p99 ratios satisfy ≤1.5 at separately matched offered loads of 30/120/240/120/480 frames per second. AMD decode-to-infer zero-copy is 1.0 in every cell, above 0.95. All-source progress, metadata validation and clean teardown pass. Maximum-throughput FPS is not substituted for latency or provider inference. Three valid runs and the full run spread are retained for every cell.

| Cell | AMD provider FPS | Available NVIDIA inference FPS | Reference ratio |
|---|---:|---:|---:|
| B1 | 679.95 | 607.79 | 1.119 |
| B4 | 1211.68 | 748.60 | 1.619 |
| B8 | 1447.61 | 743.17 | 1.948 |
| B4 + IOU | 1221.82 | 750.29 | 1.628 |
| N16 / full mux B16 | Unmeasured | 718.45 | Unmeasured |

The four measured ratios exceed the numeric 0.8 threshold against this available reference. They do **not** close the same-class gate. AMD uses graph replay; NVIDIA CUDA Graph is disabled under its declared protocol. Shapes, FP16 compute and device input/output are matched, with the frozen float32 public tensor convention. The tracker-labelled direct row runs the B4 provider without tracking. Pipeline N16 uses documented capacity-four chunks; the [completed B16 supplement](../20261203-b16-provider-native/REPORT.md) has its own benchmark provenance and does not relabel this core manifest. Its three-run median is 1490.70 FPS (1484.14–1491.09), or 2.075× the available 718.45-FPS B16 reference.

## Finite resource observations

The five 300-second profiles retain constant descriptor counts of 56/188/364/188/716. Pinned capacity is 5,644,800 bytes, events ten and streams four in every cell; imports, mappings and VA surface ownership are constant per source count. GPU memory and live device allocations fluctuate with work but show no accumulating ownership across the measured windows. Every recorded lifetime retires at teardown.

RSS is not assumed flat: first-to-last 60-second medians change by about 0.13/0.41/34.68/1.42/63.63 MiB. The longer N16 follow-up has 100-second RSS medians of 1309.53, 1324.27, 1314.09, 1316.09, 1331.34, 1328.84, 1330.39, 1283.19 and 1320.34 MiB. Its 1383.42 MiB peak stays below the prior 300-second N16 peak of 1409.35 MiB. This stress follow-up shows fluctuation rather than sustained growth over 900 seconds; it does not establish a duration-independent bound. The [completed B8 900-second follow-up](../20261203-b8-resource-extended/REPORT.md) independently approaches 1161 MiB; its final five 100-second medians change about 0.54 MiB and its peak remains below the original short profile. Descriptor/import/event/pinned capacities remain constant and teardown retires all ownership. Different process initial states are explicit; no causal memory-saving or all-duration claim is made.

The extended profile keeps 716 descriptors, 160 external imports, 320 mappings/VA surfaces, ten events, four streams and 5,644,800 pinned bytes. Discrete-GPU VRAM ranges from 4,597,649,408 to 5,528,784,896 bytes and GTT from 403,521,536 to 409,812,992 bytes. Last-versus-first quintile medians do not increase for either GPU-memory metric. No command-submission error, metadata error, pending frame or observer error occurs.

Mux-module pool acquisitions have positive coverage and no non-OK outcomes in the sustained profiles. In the extended window, the observed first-to-last steady samples contain 44,012 successful acquisitions and 44,012 mux surface-creation requests. Creation requests include backing replacement/resizing and are cumulative, not live surface ownership or a private-fallback count. Opaque surface-release callbacks remain untouched. Buffer observations track public object lifetimes, not checked-out pool occupancy.

The separate short clip loops pass at B1, IOU and N16; every source traverses more than three clip lengths, independently of long-file runs.

![Audited RSS, GPU-memory and descriptor windows](resource-windows.png)

The [compact resource summary](RESOURCE-SUMMARY.json) and [resource table](RESOURCE-WINDOWS.md) accompany the plots. Full bins and observer scopes are preserved as `resource-analysis/RESOURCE-WINDOWS.json` inside the verified archive. The plot shows binned medians/ranges; GPU-memory lines are range midpoints, not medians.

## Observation cost and provenance

Eighteen alternating short overhead observations pass. Normal/buffer/buffer-plus-API throughput ranges overlap at B1 and B8. The single observed 300-second B8 profile is 910.01 FPS versus plain 935.52–948.92 FPS (median 943.94), about 3.6% lower. Sampled junction temperatures and median clocks are similar. The evidence does not establish a causal split between observation cost and run variation, or zero long-run overhead. Resource profiles are not used as parity FPS measurements.

The original final-runtime extended application exited cleanly but two untracked releases invalidated its resource observation. The [observer correction](../20261203-observer-release-generation-fix/REPORT.md) preserves that rejection and deterministic HIP/VA handle-reuse regressions. Only the rejected 900-second diagnostic was repeated. The corrected observer also passes an independently audited ten-second native compatibility run. Main resource observations retain their original observer; the corrected long follow-up records its new source, build command and binary hash explicitly. Runtime libraries and the measurement executable remain unchanged.

The core runtime has the same 388 runtime source hashes as `cb5ba648`, with all 747 frozen include/seam files unchanged and thirteen focused native gates passing. Exact compiler/build/control, model, parser, configuration, library, log and sampling hashes are retained. The final model is `yolov8s.onnx`, SHA256 `b35a053ce4c2eefe2d6ca47f982a5f5f4a50a47c077c3ee12b2a1fffffe9a5b7`. Earlier runtimes and the YOLO11n series remain separate.

The lossless archive contains 735 members, including all 715 transported payload files plus transport manifests, exact harness/controller/audit/plot sources and derived raw audits. Every member is decompressed and rechecked for digest and byte count. Weights, clips, engines and executables are excluded; their identities remain recorded. The NVIDIA raw reference is preserved in the prior sustained message-probe and direct-reference evidence.

## Remaining acceptance

All separately scoped B16, finite AMD conservation, partial-policy and native tracker/output observations now pass their raw/source audits; see the sibling result directories under `tests/perf/ds_parity/results/` and the [parity harness guide](../../README.md) (and archived packet #984 in git history) for their individual reports. Same-class hardware definition/reference and independent cross-family review remain open. The measured available-reference numeric thresholds pass, while formal same-class parity remains unmeasured. All 61 maintained harness tests pass in the isolated public-library container; the host passes with seven dependency skips. This report does not mark the optimization goal or PR complete.
