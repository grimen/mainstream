# Alternating B8 staging/stream attribution

Three frozen runtimes run in alternating forward/reverse order on the same RX 7900 XT with the frozen YOLOv8s input, full-mux B8, graph/overlap/timing enabled and separate 30-second warm-ups. Each has three 30-second measured throughput observations after ten discarded seconds. All twelve raw observations pass post-collection hashes, CSV identities, metadata, source-progress, clock, control and graph-counter audit. This is diagnostic evidence, not a replacement for the 300-second matrix.

| Runtime | Revision | Median FPS | Run range |
|---|---|---:|---:|
| Parser-scope baseline | e1dd2d56 | 886.03 | 872.33–889.10 |
| Retained staging | f4c57311 | 699.90 | 694.00–763.27 |
| Staging plus stream waits | 25c439e1 | 728.33 | 722.03–782.73 |

B8's regression is reproducible with disjoint baseline/staging and baseline/combined ranges: staging is 21.0% lower, and the combined runtime 17.8% lower by median. The staging/combined ranges overlap. The B1 improvement is retained in its separate evidence, but it does not justify accepting this larger-batch cost. Copy-path, host-memory and clock behavior remain under investigation; no cache-policy cause is asserted from this comparison alone. Native numerical and ownership gates remain required for any correction.

`evidence.tar.zst` preserves all raw observations, configs, collector/queue sources and the full post-audit. The queue's first attempt rejected ambiguous controller discovery before any workload; the corrected attempt restricted discovery to Python controllers and waited for resource work and export to stop. Both history and sources are retained. The transport and every archive member are reverified in `FILES.json`/`ARCHIVE.json`. Models, engines, videos and executables are excluded.

This finding keeps #999's performance acceptance open and supplements the larger-cell reductions observed between the separate sustained matrices. Clocks were recorded but not pinned; the report retains that qualification and makes no unmeasured improvement claim.
