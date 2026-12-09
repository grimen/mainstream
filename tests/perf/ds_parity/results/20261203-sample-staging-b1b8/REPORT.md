# Actual-sample retained readback

Each actual sample now downloads to reused pinned host storage immediately before parsing. Provider execution remains once per nonempty inference chunk; padded output rows are excluded. This permits independent engines to interleave downloads with CPU parsing. Attached tensor metadata retains its independent owned storage.

Tests-only commits `0ca9a105` / `4a4decd8` fail five native assertions on whole-batch staging: three actual-byte budgets and two later-sample interleaving checks. Implementation `779a0e63` passes seven graph-enabled native gates, plus numerical/device and staging gates with graph replay disabled. Coverage includes exact B1-reference tensors, full/partial/reordered samples, provider call counts, isolated reuse, retained metadata and allocation/copy/wait failure cleanup. A failed later sample rejects the batch without stale metadata on failed/later frames. The existing caller drops failed batches.

Three frozen runtimes run in alternating forward/reverse order on RX 7900 XT with frozen YOLOv8s, graph/overlap/timing enabled and copy-policy overrides unset. Each cell has a separate 30-second warm-up plus three 30-second measured throughput observations after ten discarded seconds. All 24 observations pass raw hashes, CSV identities, metadata, source-progress, clock, controls and graph-counter audit.

| Cell | Runtime | Median FPS | Run range |
|---|---|---:|---:|
| B1 | Pre-staging `e1dd2d56` | 377.67 | 354.40–382.17 |
| B1 | Whole-batch `25c439e1` | 475.47 | 461.77–478.40 |
| B1 | Actual-sample `0645bb53` | 477.57 | 468.57–480.73 |
| B8 | Pre-staging `e1dd2d56` | 884.20 | 875.13–955.83 |
| B8 | Whole-batch `25c439e1` | 767.47 | 754.33–799.87 |
| B8 | Actual-sample `0645bb53` | 942.20 | 923.10–992.30 |

B8 improves 22.8% versus whole-batch staging with disjoint ranges. Its range overlaps the pre-staging baseline, so the prior regression is recovered without establishing an additional improvement over that baseline. B1 whole-batch/actual-sample ranges overlap; no regression is observed. Clocks were recorded but not pinned. These short throughput diagnostics do not replace the sustained, latency or resource gates.

`evidence.tar.zst` preserves raw observations, configs and controls, runtime/harness/build identities, candidate/baseline engine sources, native red/green build/gates and full post-audit. Every member is reverified in `FILES.json`/`ARCHIVE.json`. Models, engines, videos and executables are excluded. Sustained acceptance of this revision remains pending.
