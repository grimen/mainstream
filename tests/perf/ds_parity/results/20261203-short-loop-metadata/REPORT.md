# RX 7900 XT short-loop detection preflight

Separate B1 runs at `6b83637a` use a 62-frame H.264 clip cut without re-encoding, 30 FPS sink pacing, the custom YOLO parser and two-slot graph-enabled primary inference. They are distinct from throughput and matched-load latency series.

| Model | Output frames | Complete input-clip lengths exceeded | Valid detections | Invalid rows |
|---|---:|---:|---:|---:|
| yolo11n | 872 | 14 | 8300 | 0 |
| yolov8s | 863 | 13 | 10050 | 0 |

Both runs retain stable source progress and clean teardown. Canonical sixteen-field KITTI records have finite valid boxes/confidence. Each inference context captures once during startup, replays throughout looping and reports zero fallbacks. All raw log and per-file metadata digests were verified before archiving.

This proves the separate B1 short-loop/detection preflight at the recorded revision. It does not validate all-cell metadata, the frozen message-probe graph, sustained resource bounds, or source-to-metadata p99. The summary records commands, clip probe/hash, source/app/plugin/build/model/parser/cache/harness hashes and all metadata digests. Raw logs, configs, telemetry, resource samples, KITTI records and the driver source are archived; model weights, engines, binaries and video media are excluded.
