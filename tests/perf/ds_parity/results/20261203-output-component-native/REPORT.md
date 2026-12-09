# Native output staging, parsing and attachment components

All six alternating plain/observed observations pass transport, source/reference-parser bindings, raw-log, workload and exact timing-sum audit. This uses the existing output-staging helper, custom-parser bridge/callback and attachment helper on the frozen runtime sources. Each process warms ten samples and measures 1000 synthetic single-sample outputs of shape `[1,84,8400]`, with twenty checked boxes/classes/confidences per sample. Device input is seeded before warm-up; there is no timed H2D, provider or model execution.

| Observed phase | Median ms/sample | Range ms/sample |
|---|---:|---:|
| D2H staging + stream wait | 0.655736 | 0.622790–0.659639 |
| Custom-parser bridge + callback | 0.449611 | 0.448644–0.454998 |
| Metadata attachment | 0.002777 | 0.002596–0.002836 |
| Remaining measured interval | 0.000017 | 0.000017–0.000017 |
| Total observed | 1.107960 | 1.080640–1.111078 |

Every sample stages 2,822,400 bytes from device output into retained pinned storage. Plain total median is 1.078106 ms/sample, range 1.069100–1.158801, overlapping observed totals 1.080640–1.111078. The data establish no distinct observation slowdown, not zero instrumentation cost. Disabled plain phase counters are unmeasured. Per-phase medians are independent summaries; exact per-run sums are rechecked in the raw audit.

The staging phase includes the exact existing helper and its stream wait. Parsing includes bridge argument preparation and the actual reference callback. Attachment times the existing attachment helper; clustering, other-size transforms, tensor metadata, destruction and nonselected paths are outside this scope. These synthetic component timings are not pipeline latency, inference FPS or a claim that their medians can be added to other benchmark medians.

The lossless archive retains raw observations, compile/source/reference identities, the exact diagnostic/test package and the accepted arithmetic/source/raw reader. Every member is decompressed and checked against its original digest and byte count. No model, parser binary, engine or executable is shipped.
