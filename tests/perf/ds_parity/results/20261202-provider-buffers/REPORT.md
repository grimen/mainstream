# RX 7900 XT provider buffer-retention diagnostics, 2026-12-02

YOLO11n FP16, 640×640, device input/output, synchronous public provider wrapper including output release. Three alternating before/after runs per batch, 1,000 iterations with the first ten as warm-up. The benchmark source, compiler flags, model and compiled cache match; only `provider_migraphx.c` differs between the recorded sources. Before `77c6cee6`; after `cd11a65e`.

| Batch | Before median infer FPS (range) | After median infer FPS (range) |
|---|---:|---:|
| B1 | 430.713 (429.164–430.776) | 466.556 (461.433–477.880) |
| B4 | 1433.700 (1375.100–1442.438) | 1499.957 (1290.586–1517.268) |
| B8 | 2111.935 (2105.384–2148.621) | 2266.462 (2066.516–2268.460) |

B1 improves **8.32%**, with disjoint run ranges. B4/B8 medians rise but their ranges overlap, so those batches do not establish conclusive improvements. GPU clocks were not pinned and runs are short diagnostics, not the sustained parity series.

The native tests-first allocation gate failed fifteen warm reuse assertions. After retention, six provider/nvinfer tests pass in 20.21 seconds. The allocation observer verifies zero warm wrapper-managed HIP allocation/free/parameter-query calls, changed input pointers at full and partial capacity, zero padding, Identity aliases, cache reload, next-run invalidation, allocation/binding failures and retry, and complete context destruction cleanup. Its final totals are fifteen allocation attempts including one injected failure, fourteen frees, six parameter queries and zero test failures.

The linker oracle still reports the existing helper/meta/calibration/diagnostic export issues tracked by architect #988. Frozen interfaces and ABI goldens are unchanged. Raw B1 remains below the recorded NVIDIA reference target; compiler/graph/kernel work and sustained pipeline/resource/metadata/latency acceptance remain open. No parity claim is made. Complete provenance, commands, raw logs, telemetry snapshots and native gate output are retained in `raw-evidence.tar.gz`; binary assets are excluded.
