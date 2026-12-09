# RX 7900 XT pipeline diagnostics after sealed graph startup

All twelve short observations at `6b83637a` complete successfully. The Release application uses explicit two-slot primary overlap, recorded graph controls, timing counters, warmed FP16 engines, and 30 required stable samples after discarding ten PERF rows. Graph-enabled cells show one startup capture per context, successful streaming replay, zero fallbacks, all-source progress and clean teardown. GPU clocks are unpinned; no before/after speedup is inferred from single observations.

| Model | Cell | Graph | Aggregate pipeline FPS | Stable samples |
|---|---|---:|---:|---:|
| yolo11n | n8_b8_tracker0 | 1 | 717.000 | 32 |
| yolo11n | n1_b1_tracker0 | 0 | 399.576 | 33 |
| yolo11n | n1_b1_tracker0 | 1 | 407.424 | 33 |
| yolo11n | n4_b4_tracker0 | 1 | 679.030 | 33 |
| yolo11n | n4_b4_tracker1 | 1 | 727.394 | 33 |
| yolo11n | n16_b16_tracker0 | 1 | 619.152 | 33 |
| yolov8s | n8_b8_tracker0 | 1 | 789.750 | 32 |
| yolov8s | n1_b1_tracker0 | 0 | 348.000 | 32 |
| yolov8s | n1_b1_tracker0 | 1 | 390.031 | 32 |
| yolov8s | n4_b4_tracker0 | 1 | 768.594 | 32 |
| yolov8s | n4_b4_tracker1 | 1 | 790.938 | 32 |
| yolov8s | n16_b16_tracker0 | 1 | 784.312 | 32 |

These are single short throughput diagnostics. The graph includes custom parsing and optional IOU tracking with a fakesink; the frozen metadata/message-probe workload, three 300-second runs, matched-load source-to-metadata p99, complete metadata/looping validation and resource bounds remain separate requirements. Pipeline FPS does not fill the provider-only infer FPS gate. N16 has sixteen full-mux sources and the conservative internal inference capacity four.

Every per-run log digest was verified against its archived file. Source/app/plugin/compiler/build/model/cache/harness hashes, controls, configurations, commands, telemetry and process-scoped resource samples are preserved. No model weights, compiled programs or binaries are included. Historical failed capture attempts are archived separately under `20261203-graph-startup/`; failed evidence is retained.
