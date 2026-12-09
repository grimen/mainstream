# Extended N16 resource observation

The same `25c439e1` runtime, diagnostic binaries, observer and ten-second discard complete a 900-second N16/full-mux-B16 observation. Revalidation of raw files, CSV/source identities, actual PID, sample clocks, graph replay, ownership counters and teardown returns no failures. No native build or concurrent HIP workload runs during collection.

The five-minute RSS rise reaches an observed plateau after roughly 300 seconds. The full fifteen-minute peak is 1454.02 MiB, below the prior five-minute profile's 1465.98 MiB peak. The remaining six 100-second median windows stay between 1373.52 and 1401.73 MiB, without a continuing upward sequence.

| Measured seconds | Median RSS MiB | RSS range MiB |
|---|---:|---:|
| 0–100 | 1335.88 | 1221.44–1387.57 |
| 100–200 | 1335.30 | 1292.75–1390.45 |
| 200–300 | 1366.48 | 1336.19–1431.40 |
| 300–400 | 1393.24 | 1334.17–1454.02 |
| 400–500 | 1393.73 | 1336.48–1435.13 |
| 500–600 | 1398.84 | 1355.98–1443.25 |
| 600–700 | 1373.52 | 1352.48–1422.81 |
| 700–800 | 1401.73 | 1374.49–1421.94 |
| 800–900 | 1399.04 | 1375.32–1425.79 |

Descriptors stay at 716. Host-pinned staging stays at 22,579,200 bytes; live HIP events/streams stay at 10/4, imports/mappings at 160/320, and VA surfaces at 320. The visible buffer high-water mark remains 306 throughout measurement. Live heap and queued buffers fluctuate, then all observed ownership groups balance at teardown. GPU0 DRM memory ranges and counters are retained in `ANALYSIS.json` and the archived full audit.

This supports bounded resources during the observed fifteen-minute workload and distinguishes the initial RSS transient from continuing growth. It does not assert an all-duration memory guarantee or assign a leak cause from RSS alone. Surface-object interception remains unmeasured; visible GstBuffer/API/DRM scopes retain the limitations documented in the separate five-cell resource report. The initial raw audit deliberately leaves its bounds verdict unassessed; this report supplies the explicit time-series interpretation.

`evidence.tar.zst` retains raw samples, reused collector and driver source, binary/configuration digests and post-audit code. Every member is reverified in `FILES.json`. Binaries, weights, engines, videos and registries are excluded. Extract to a new root, load `diagnostic/diagnostic.json`, and run `resource_audit.audit_entry(root/"diagnostic", record["runs"][0], record["controls"], 900)`. This is a targeted follow-up, not a new five-cell performance matrix.
