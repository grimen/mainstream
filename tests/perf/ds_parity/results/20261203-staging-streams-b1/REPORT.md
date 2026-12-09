# Alternating B1 staging and stream-completion diagnostic

RX 7900 XT, Release, frozen YOLOv8s FP16, graph replay and bounded overlap
enabled. Each variant has a separate warm-up and three alternating 30-second
measurements, with ten seconds discarded in each process. Matched-load latency
runs offer 30 FPS. All 24 raw observations, including warm-ups, pass hash,
metadata, source-progress, CSV, clock and resource-coverage revalidation.

| Runtime | Throughput median FPS | Run range FPS | Matched-load p99 median µs |
|---|---:|---:|---:|
| Parser-scope baseline `e1dd2d56` | 386.07 | 384.73–386.33 | 234445 |
| Retained output staging `f4c57311` | 410.07 | 407.37–415.90 | 234447 |
| Staging plus producer-stream waits `dcb6b724` | 480.47 | 460.33–483.33 | 234457 |

Output staging improves the median by 6.2%; stream completion adds 17.2% over
staging, for 24.5% overall. The throughput ranges are disjoint. The latency
ranges overlap (234363–234561 µs overall). These short observations support the
two optimizations; final 300-second acceptance is a separate series.

`evidence.tar.zst` retains raw runs, configs, the driver, audit and native gate
logs. `FILES.json` records every member's size and digest; each compressed member
was decompressed and verified. `PROVENANCE.json` binds revisions, controls and
the unchanged model. Extract with `tar --zstd -xf evidence.tar.zst`; case roots
are `baseline/`, `staging/` and `combined/`.

Correct tests-first evidence is `primary-output-stage-red` (25 staging/error
assertions; numerical checks pass) and `stream-waits-contract-red` (12 ordering
assertions; pixels and tensors pass). Setup and wrong-color failures are retained
under their original filenames and are not accepted red gates. The combined
stack passes 12 native gates, plus two default-mode checks. Persistent copy-stream
failure coverage stops new execution and retains storage until safe retirement.
Independent review remains pending.
