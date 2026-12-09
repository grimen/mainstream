# NVIDIA YOLOv8s throughput reference, 2026-12-02

RTX 4060 Laptop GPU, DeepStream 9.1 container, FP16, 1080p H.264 file input, fakesink, no OSD. This is a separate model series from YOLO11n. It is a laptop-versus-desktop reference, not a same-class GPU parity verdict.

All five cells have three valid runs with 304 post-discard one-second samples each. Direct TensorRT inference is measured separately in three 30-second runs per cell, with explicit batch shape, no input/output transfers, and QPS multiplied by the batch size.

| Cell | Pipeline FPS | Pipeline run range | Direct infer FPS |
|---|---:|---:|---:|
| n1_b1_tracker0 | 480.411 | 478.872–483.382 | 624.764 |
| n4_b4_tracker0 | 611.316 | 611.263–619.118 | 751.900 |
| n8_b8_tracker0 | 607.526 | 606.816–608.079 | 743.916 |
| n4_b4_tracker1 | 606.632 | 586.250–621.908 | 751.100 |
| n16_b16_tracker0 | 609.836 | 607.569–610.997 | 719.170 |

All-source progress, measured sample duration, log hashes, successful warm-ups, and clean teardown pass. Raw evidence includes per-run commands, configs, manifests, telemetry, and engine/model digests; binary assets and engines are excluded.

AMD YOLOv8s results, matching output-metadata/message-probe workloads, source-to-metadata p99 at matched offered load, short-file looping, and sustained resource acceptance are still required. This completes the NVIDIA throughput reference only; overall acceptance remains incomplete.
