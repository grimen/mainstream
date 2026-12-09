# Native IOU wrapper component repeat

All twelve native CPU observations pass transport, source/binary identity records, raw-log, workload and exact timing-sum audit. Before and after use identical metadata/backend/event/header sources; only the tracker wrapper differs. The after sources match the frozen final runtime. One source has twenty detections, tracker dimensions 960×544, target capacity 1024, one warm-up frame and three measured frames per observation.

| Observed phase | Before median ms/frame | Before range | After median ms/frame | After range |
|---|---:|---:|---:|---:|
| Preparation | 84.983576 | 83.578231–88.505381 | 0.033773 | 0.033760–0.035123 |
| NvMOT_Process | 0.007360 | 0.007057–0.007734 | 0.002605 | 0.002585–0.002678 |
| Output attachment + temporary cleanup | 4.463860 | 4.458423–4.473681 | 0.000248 | 0.000247–0.000267 |
| Observation overhead | 0.002067 | 0.002031–0.002157 | 0.000467 | 0.000461–0.000481 |
| Total observed | 89.451764 | 88.051215–92.988580 | 0.037106 | 0.037073–0.038516 |

Mask capacity is 2,139,095,040 bytes per measured frame before and zero after. This is the advertised output-mask allocation capacity, not a claim that all bytes remain resident simultaneously. IOU backend source is identical and its measured processing stays in microseconds; the experiment does not attribute its small timing difference to a backend code change.

Plain total medians are 88.538472 ms/frame before and 0.038054 ms/frame after. Plain and observed ranges overlap within each version, so the data establish no distinct observer slowdown. Plain phase counters are disabled and therefore unmeasured, not zero-cost phases. This is an isolated CPU component result, not a GPU or end-to-end FPS improvement. The earlier local-host result remains separate; host memory behavior materially changes absolute timings.

Exact source snapshots, build commands, logs, public workload checks and final raw audit are archived and every member is decompressed/reverified. The first local reader used incorrect record labels; that rejection and reader are retained separately. The accepted reader recognizes the documented TRACKER_PROFILE records and preserves all raw captures.
