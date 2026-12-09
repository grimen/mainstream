# AMD YOLOv8s provider reference, 2026-12-02

RX 7900 XT public provider wrapper at `cd11a65e`, FP16, 640×640, device input/output, synchronous run plus output release. Three runs per batch, 1,000 iterations with the first ten as warm-up. Cold compilation takes minutes and is excluded from timed iterations. This is separate from YOLO11n and from pipeline throughput.

| Batch | AMD median infer FPS (range) | RTX 4060 Laptop direct reference | Ratio |
|---|---:|---:|---:|
| B1 | 418.651 (387.006–434.820) | 624.764 | 0.670 |
| B4 | 1022.292 (1006.658–1043.658) | 751.900 | 1.360 |
| B8 | 1257.811 (1234.220–1315.064) | 743.916 | 1.691 |

B1 remains below the 0.8× reference threshold, while B4/B8 exceed it. This is the explicitly labeled laptop-versus-desktop reference, not a same-class hardware parity verdict. Larger-batch throughput alone does not close B1. The NVIDIA reference is the separately archived TensorRT direct series; model hashes match.

Short runs, unpinned GPU clocks and observed spread limit performance conclusions. AMD sustained pipeline, metadata, looping, resource and matched-load p99 acceptance remain open. Tracker direct inference and a same-shape N16/B16 comparison are not measured here. No overall parity claim is made. Raw commands, logs, model/binary/provider-source hashes, compiled-cache hashes and the probe source are preserved in `raw-evidence.tar.gz`.
