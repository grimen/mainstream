# Native partial-batch policy evaluation

All eight preflights and 24 alternating 30-second measurements pass the native collector and independent raw audit on frozen runtime `90810df3`. The fixed YOLOv8s model, provider library, source/build hashes and controls match the accepted final core series. This is a separate provider diagnostic; it changes no production policy and supplies no formal inference rate.

| Actual samples | Actual-size useful FPS | Actual-size range | Padded-to-four useful FPS | Padded range | Ratio |
|---|---:|---:|---:|---:|---:|
| 1 | 658.30 | 657.13–667.60 | 310.95 | 308.59–312.25 | 2.117 |
| 2 | 996.15 | 992.40–1012.39 | 611.33 | 611.23–617.03 | 1.629 |
| 3 | 1185.83 | 1175.55–1187.39 | 928.82 | 924.36–933.42 | 1.277 |
| 4 | 1259.32 | 1248.06–1259.96 | 1255.10 | 1248.93–1256.63 | 1.003 |

Actual-size execution improves useful throughput for one, two and three samples with disjoint observed ranges. The size-four ranges overlap, so those runs establish no improvement. Useful FPS counts actual samples; padded slots are not useful work. These are three-run short diagnostics, not the formal 300-second series or production pipeline gains.

Each process resolves and warms its selected program before timing, with ten warm-up calls and confirmed graph replay. Compiler time is outside the measurement. Only one context/program is active per process; the disk cache contains the four supported actual sizes. The model-pinned admission plan checks the frozen dynamic shape and rejects the listed unsupported static/unknown shape and dtype cases. The experiment does not demonstrate simultaneous in-memory retention, production cache budgeting, or automatic variant admission. A production actual-size policy would still need explicit prewarming and bounded residency.

The audit reopens all raw logs, execution records, PID/clock samples and artifact hashes; recomputes rates from successful calls and duration; verifies the declared 32-entry order, three-run summaries, shape/policy and model/library/build/control bindings; and refuses to expose a formal inference rate. Temporary-copy checks reject a missing run, changed library, changed log, shortened window, inflated rate with refreshed hashes, and boolean call count. The accepted original remains unchanged.

The verified lossless archive retains all 130 transported files, exact benchmark/admission package, native and queue drivers, raw-audit helper, corruption-check source and results. Every member is decompressed and checked against its original digest and byte count. Weights, engines and executables are excluded. The frozen production capacity-four policy and core manifest remain unchanged.
