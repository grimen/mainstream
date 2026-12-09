# RX 7900 XT primary-chunk diagnostics, 2026-12-02

YOLO11n N16/full-mux-B16, with a conservative B4 inference engine. Release builds before `9bf3666d` and after `77c6cee6` use identical configs, input assets and compiled cache. The three synchronous pairs alternate before/after. Only three nvinfer source files differ. Each run requires thirty stable one-second samples after discarding ten.

| Mode | Median aggregate FPS | Range |
|---|---:|---:|
| before_overlap0 | 150.118 | 148.706–154.182 |
| after_overlap0 | 378.824 | 373.647–386.824 |
| after_overlap1 | 494.545 | 488.727–514.909 |

Synchronous chunking improves the short-run median **2.524×** by executing four useful B4 groups per full N16 buffer instead of sixteen padded B4 calls. Explicit overlap is a diagnostic option; the default N16 overlap policy remains conservative.

All thirteen runs pass source progress, duration and clean teardown checks. Single-run regression observations are B1 315.879, B4 676.000, synchronous B8 496.000, and B4+IOU 687.030 FPS. Native device tests independently check numerical per-frame outputs, reordered/partial/empty selections, retained host/device tensor metadata, and failure propagation (four focused tests pass).

GPU clocks were not pinned and CPU builds overlapped part of this diagnostic session. The regression cells have one run each. These short results do not establish sustained parity, matched-load latency or resource acceptance. Complete provenance, resource samples, logs, commands, config and compiled-engine hashes, and the diagnostic runner are archived in `raw-evidence.tar.gz`; binary assets are excluded.
