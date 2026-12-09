# Provider retention follow-up after invalid-shape validation

This matched three-run comparison binds the final input-validation correction at `bebd4586` against `77c6cee6`. YOLO11n FP16, 640×640, device input/output, synchronous public wrapper with output release; 1,000 iterations including ten warm-ups. Before/after runs alternate. Source, binary, compiler, model and cache provenance is preserved.

| Batch | Before median infer FPS (range) | After median infer FPS (range) | Median gain |
|---|---:|---:|---:|
| B1 | 435.975 (431.810–442.326) | 455.614 (447.144–461.343) | 4.50% |
| B4 | 1429.769 (1424.927–1445.060) | 1470.740 (1467.090–1483.839) | 2.87% |
| B8 | 2195.193 (2186.628–2198.801) | 2282.506 (2252.466–2292.552) | 3.98% |

All three batch ranges are disjoint in this follow-up. GPU clocks remain unpinned and these are short diagnostic results. The earlier `cd11a65e` comparison is retained separately; do not combine series medians.

A tests-first invalid-spatial-shape case reproduced twenty failures: bad inputs could grow retained staging capacity before rejection. Early compiled-descriptor checks now reject names/ranks/dimensions/byte-size mismatches before allocation. The rejection/no-allocation/retry gates and six provider/nvinfer tests pass in 19.79 seconds. Raw red/green test logs are archived. B1 raw inference remains below the reference target; graph work and sustained pipeline/resource/latency acceptance stay open. No parity claim is made.
