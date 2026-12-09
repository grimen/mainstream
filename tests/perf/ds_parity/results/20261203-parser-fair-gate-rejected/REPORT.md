# FIFO callback admission experiment withdrawn

The candidate preserves serialized external bbox callbacks but replaces mutex admission with a private FIFO gate. Tests were written first; the missing-gate build failed, then CPU ordering/exception tests and six native numerical, parser, staging and overlap gates passed. No public symbol was added. This establishes correctness coverage, not a throughput benefit.

Two frozen runtimes ran in alternating order on RX 7900 XT with YOLOv8s, graph/overlap/timing enabled and all copy-policy overrides unset. Each cell has a separate 30-second warm-up and three 30-second throughput observations after ten discarded seconds. All sixteen observations pass raw post-collection audit.

| Cell | Baseline median FPS (range) | FIFO median FPS (range) |
|---|---:|---:|
| B1 | 474.17 (473.23–482.83) | 478.80 (477.77–481.67) |
| B8 | 776.97 (739.57–790.83) | 757.87 (754.17–758.90) |

Both comparisons have overlapping ranges; no throughput improvement is established. The candidate is withdrawn in `0f981716`, restoring the original narrow callback lock and its tests. The native candidate is preserved for provenance. Clocks were recorded but not pinned. These short diagnostics do not replace the sustained matrix.

`evidence.tar.zst` retains raw runs, controls/configuration and build hashes, collector and candidate sources, CPU red/green logs, native build/gates and full post-audit. Every archive member is reverified; models, engines, videos and executables are excluded. The rejected experiment makes no change to the original parser-critical-section optimization.
