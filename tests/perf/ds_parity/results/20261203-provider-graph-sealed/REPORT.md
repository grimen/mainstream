# RX 7900 XT public-provider comparison with sealed capture

Runtime stack `6b83637a` includes the sealed startup admission and bounded D2D input staging. The updated microbenchmark admits capture during ten warm-up calls and seals before timing. Each mode alternates three 1,000-call observations per batch on the same Release binary, model and warmed FP16/offload-copy-zero caches. Successful calls synchronously complete and release output views. Graph observations have one capture, successful replay and zero fallback. Clocks are unpinned; run variation is preserved.

| Model | Batch | Ordinary median infer FPS (range) | Graph median infer FPS (range) | Gain |
|---|---:|---:|---:|---:|
| yolo11n | 1 | 441.205 (386.398–454.276) | 1019.291 (883.334–1025.879) | 2.310× |
| yolo11n | 4 | 1463.122 (1459.757–1482.310) | 2341.135 (2070.338–2382.270) | 1.600× |
| yolo11n | 8 | 2268.792 (2187.356–2272.578) | 3093.973 (2914.243–3158.593) | 1.364× |
| yolov8s | 1 | 431.577 (429.210–434.510) | 641.229 (565.296–680.658) | 1.486× |
| yolov8s | 4 | 975.413 (919.736–991.010) | 1198.699 (1160.334–1236.334) | 1.229× |
| yolov8s | 8 | 1271.492 (1250.647–1297.818) | 1460.221 (1424.116–1461.399) | 1.148× |

All six mode ranges are disjoint. The historical RTX 4060 Laptop B1 TensorRT driver references are 1066.07 for YOLO11n and 624.764 for YOLOv8s. These short desktop-versus-laptop observations do not establish same-class hardware, sustained pipeline, or matched-load p99 parity. Final metadata/message-probe, looping and resource acceptance remain separate gates. The earlier unsealed `122156ad` series remains archived independently.

All 36 raw log digests and the benchmark source digest were verified before archiving. The summary records source/binary/compiler/model/cache/harness provenance, exact commands and per-run graph/timing controls. The archive contains raw observations, telemetry and driver/microbenchmark source; binaries, engines and weights are excluded.
