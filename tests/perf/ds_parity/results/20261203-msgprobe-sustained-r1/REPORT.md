# YOLOv8s message-probe sustained baseline

Runtime: parser-scope candidate `e1dd2d56`; this predates #999/#1000. Benchmark C/header sources match `7de4d106`. Both AMD RX 7900 XT and NVIDIA RTX 4060 Laptop completed all five cells, two modes and three 300-second measured runs after warm-up/discard. The hardware classes differ.

An independent post-collection audit rehashed logs, latency CSVs and process/telemetry sidecars, recomputed clock/progress/latency checks, and returned no errors.

| Cell | AMD FPS | NVIDIA FPS | AMD/NVIDIA | AMD p99 ms | NVIDIA p99 ms |
|---|---:|---:|---:|---:|---:|
| n1_b1_tracker0 | 357.26 | 479.24 | 0.745 | 239.657 | 207.637 |
| n4_b4_tracker0 | 777.13 | 594.15 | 1.308 | 268.029 | 224.567 |
| n8_b8_tracker0 | 825.04 | 571.39 | 1.444 | 273.976 | 258.784 |
| n4_b4_tracker1 | 757.82 | 587.92 | 1.289 | 246.621 | 221.787 |
| n16_b16_tracker0 | 757.22 | 563.95 | 1.343 | 286.862 | 312.881 |

All five matched-load p99 gates pass (maximum ratio 1.194); all AMD zero-copy gates pass at 1.0. Pipeline throughput is a separate observation and does not supply the provider-only infer_fps gate.

Acceptance remains incomplete: sustained direct inference is pending, internal resource coverage is incomplete, and this desktop-versus-laptop comparison cannot establish a same-class hardware claim. FDs are constant; post-warm-up RSS rises in several cells and has not been explained as bounded ownership. Failed observer smokes are excluded from this archive and from acceptance.

The archive preserves raw text evidence and common message/label configuration. Models, videos, compiled engines, registries and executables are excluded. FILES.json lists the original uncompressed SHA256 and size for every archive member; ARCHIVE.json binds the compressed artifact.

Extract into an empty directory with `tar --zstd -xf pipeline-evidence.tar.zst`. Run `compare_e2e.py --amd-root EXTRACTED --nvidia-root EXTRACTED --output audit.json` from the maintained harness to revalidate the evidence. The audited run records retain their original environment, configuration and source identities.
