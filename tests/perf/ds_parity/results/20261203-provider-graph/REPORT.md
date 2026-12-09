# RX 7900 XT public-provider graph comparison

Matched graph-off/graph-on measurements at `122156ad` use the same Release binary, static provider, models and warmed FP16/offload-copy-zero caches. Each mode has three alternating observations per batch, 1,000 synchronous public `provider_run` calls with ten warm-ups and output release. GPU clocks are unpinned; these are short inference diagnostics, not the five-minute pipeline acceptance gate.

| Model | Batch | Ordinary infer FPS, median (range) | Graph infer FPS, median (range) | Gain |
|---|---:|---:|---:|---:|
| yolo11n | 1 | 457.763 (456.389–460.387) | 1042.421 (1039.979–1046.474) | 2.277× |
| yolo11n | 4 | 1484.686 (1452.412–1485.288) | 2683.548 (2639.359–2691.037) | 1.807× |
| yolo11n | 8 | 2281.232 (2269.908–2290.476) | 3232.124 (3172.957–3235.012) | 1.417× |
| yolov8s | 1 | 427.213 (406.999–428.211) | 672.118 (625.522–698.820) | 1.573× |
| yolov8s | 4 | 1003.213 (989.685–1021.234) | 1248.062 (1209.490–1254.852) | 1.244× |
| yolov8s | 8 | 1310.805 (1275.262–1322.188) | 1486.804 (1461.649–1487.384) | 1.134× |

All six before/after ranges are disjoint. The historical RTX 4060 Laptop B1 references are 1066.07 infer FPS for YOLO11n and 624.764 for YOLOv8s. These are different hardware classes, and the short wrapper observations do not establish same-class or end-to-end parity. Pipeline throughput, matched-load source-to-metadata p99, metadata/message-probe correctness, sustained resource bounds and short-file looping remain separate gates.

Graph replay remains opt-in with `MAINSTREAM_MIGRAPHX_GRAPH=1`. Native default/graph/missing-API provider gates pass (4/4), and graph-enabled nvinfer base/functional/scheduler/numerical-device regressions pass (4/4). Those tests cover finite numerical outputs, changing contents and addresses, padding, aliases, independent contexts, failure/retry and graph/event/stream destruction. Initial failed intermediate experiments remain in the cache history.

`summary.json` records source/binary/compiler/model/cache digests, controls, exact commands and every per-run log digest. All 36 recorded log digests were verified against the files archived here. `raw-evidence.tar.gz` contains the driver and public microbenchmark source, raw observations, telemetry and final native test logs. Compiled programs, binaries and model weights are excluded.
