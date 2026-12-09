# Packet #1003 — AMD provider-to-pipeline throughput parity

**Issue:** #1003
**Branch:** `packet/1003`
**Priority:** P1

**Effort:** XL

**Working baseline:** main + unchanged runtime `cb5ba648` and harness `12b6e853` dependencies.

Implement the user goal: AMD pipeline FPS should approach AMD provider FPS where possible; remaining differences must be explained in an evidence-backed provider-vs-pipeline parity report.

Baseline: frozen runtime 90810df3 (runtime sources match packet/perf-stream-waits cb5ba648), frozen YOLOv8s on RX 7900 XT. At B8, provider throughput is 1447.61 samples/s versus pipeline 943.94 frames/s. In-pipeline inference averages ~0.68 ms/sample, output/metadata handling ~0.94–0.95 ms/sample; separate output components show ~0.656 ms readback/wait and ~0.450 ms parsing. This is a new AMD-to-AMD objective, independent of the unresolved NVIDIA hardware-class decision in #984.

Contract:
- Compare useful frames/s with warm provider samples/s on the same AMD GPU, model, precision and effective batch sizes. Declare N16 capacity/chunking explicitly; never compare B4 execution to B16 as an equal-shape result.
- Establish a measurement target of >=95% provider throughput as an optimization target, not a correctness assertion. Where unattainable under the tested full graph, measure the limiting stages with controlled ablations and document the residual overhead and scope; a report alone cannot substitute for implementing justified optimizations.
- Remove measured dense output readback/CPU parsing costs through a private, explicitly opted-in GPU postprocessing path for the open reference parser. Preserve arbitrary custom-parser behavior and generic CPU fallbacks. Preserve threshold equality, tie/order rules, clipping, class/ROI transforms, clustering/NMS and metadata lifetime.
- Preserve full tensor metadata when requested, unsupported layouts/dtypes, failure propagation, variable/partial batches, source mapping, EOS/flush, bounded resources and frozen public interfaces.
- Add contract-derived tests before runtime implementation. Validate exact CPU/reference equivalence and native HIP results, including bad inputs, overflow and fallback paths.
- Re-measure bottlenecks after each supported change. Investigate demonstrated frontend/pooling limits as scoped follow-ups if they prevent useful progress; do not assume the provider number is a free end-to-end ceiling.
- Produce docs/perf/amd-provider-pipeline-parity.md with baseline/final rates, run spread, ratio/gap, stage costs, ablations, protocol/source/artifact identities and clearly justified remaining limitations.

Ownership:
- src/libs/gstelements/nvinfer/** (private implementation and build files only)
- tools/yolo_deepstream/deepstream_yolo/nvdsinfer_custom_impl_Yolo/** (open reference-parser opt-in support)
- tests/libs/gstelements/nvinfer/**
- tests/perf/provider_pipeline_parity/**
- docs/perf/amd-provider-pipeline-parity.md
- `docs/taskpackets/1003-provider-pipeline-parity.md` and `patches/issue-1003-yolo-gpu.patch`.

Dependencies: existing runtime stack through #1002 and maintained baseline/evidence #985, consumed unchanged in an isolated worktree created from main. Do not edit other packets or historical evidence.

Verification: focused CPU and native HIP tests; local linker/boundary checks with pre-existing baseline failures explicit; matched alternating diagnostics before sustained three-run 300-second comparisons for agreed cells; all-source progress, numerical/metadata equivalence, p99/looping/teardown/resource checks. One HIP workload at a time.

No edits to includes/, provider.h or nvbufsurface_va.h; no closed NVIDIA binary derivation/linking. Upstream changes require in-file notices and a patches entry. Independent cross-family review remains required before merge.

Refs #55
