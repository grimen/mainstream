# Narrow bbox callback serialization

All 32 short observations passed source-progress, log-digest, graph-replay and clean-exit checks. These are diagnostics, not the sustained parity gate. Before is `6b83637a`; after is `e1dd2d56`, both Release with graph and explicit overlap enabled. Models, assets, controls, cache and per-run executable/plugin hashes are recorded in the archive.

| Cell/model | Before median FPS (range) | After median FPS (range) | Assessment |
|---|---:|---:|---|
| B1 YOLO11n | 446.88 (423.70–462.75) | 441.70 (429.76–449.73) | Overlapping ranges; inconclusive |
| B1 YOLOv8s | 373.16 (365.81–373.25) | 380.94 (352.50–383.22) | Overlapping ranges; inconclusive |
| B4 YOLO11n | 743.39 (730.42–780.13) | 1,022.18 (1,010.30–1,022.52) | +37.5%; disjoint ranges |
| B4 YOLOv8s | 735.25 (726.50–763.50) | 768.28 (752.09–772.72) | Overlapping ranges; inconclusive |

Each matched row has three alternating before/after runs with at least 30 post-discard samples. R1 also retains single after-only observations for the other four cells of each model; they are not comparative evidence. R2's copied `kind` string incorrectly says B1; its cell names, commands, configurations and results are B4. The raw record is preserved verbatim.

The tests-first concurrency gate failed once under the original lock, then passed after narrowing it. External callbacks remain serialized; independent D2H staging progresses while a callback is held. Numerical/lifetime and six graph-enabled parser/scheduler gates pass. The broader default suite retains the pre-existing secondary-crop failure at line 223, also reproduced on clean main and tracked in #988. Independent cross-family review and #984 sustained/message-probe/latency/resource acceptance remain open.
