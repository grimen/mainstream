# Final combined-runtime evidence audit

RX 7900 XT vs RTX 4060 Laptop; different hardware classes

Raw evidence: valid. Formal acceptance: incomplete. Resource bounds remain subject to explicit time-series interpretation.

| Cell | AMD pipeline FPS | NVIDIA pipeline FPS | AMD p99 µs | NVIDIA p99 µs | Latency gate | Zero-copy gate |
|---|---:|---:|---:|---:|---|---|
| n1_b1_tracker0 | 474.03 | 479.24 | 240494.00 | 207637.00 | pass | pass |
| n4_b4_tracker0 | 860.09 | 594.15 | 246798.00 | 224567.00 | pass | pass |
| n8_b8_tracker0 | 943.94 | 571.39 | 267519.00 | 258784.00 | pass | pass |
| n4_b4_tracker1 | 858.31 | 587.92 | 250646.00 | 221787.00 | pass | pass |
| n16_b16_tracker0 | 795.75 | 563.95 | 276368.00 | 312881.00 | pass | pass |

| Cell | AMD provider FPS | NVIDIA inference FPS | Inference gate |
|---|---:|---:|---|
| n1_b1_tracker0 | 679.95 | 607.79 | pass |
| n4_b4_tracker0 | 1211.68 | 748.60 | pass |
| n8_b8_tracker0 | 1447.61 | 743.17 | pass |
| n4_b4_tracker1 | 1221.82 | 750.29 | pass |
| n16_b16_tracker0 | unmeasured | 718.45 | unmeasured |

## Extended N16 RSS

| Measured seconds | Median MiB | Range MiB |
|---|---:|---:|
| 0–100 | 1309.53 | 1235.50–1353.55 |
| 100–200 | 1324.27 | 1277.75–1363.98 |
| 200–300 | 1314.09 | 1289.34–1369.65 |
| 300–400 | 1316.09 | 1296.53–1330.56 |
| 400–500 | 1331.34 | 1303.62–1383.42 |
| 500–600 | 1328.84 | 1285.26–1350.17 |
| 600–700 | 1330.39 | 1327.91–1350.67 |
| 700–800 | 1283.19 | 1268.99–1350.66 |
| 800–900 | 1320.34 | 1304.58–1351.53 |

These tables are rendered from re-audited structured results. API/buffer/DRM observation scope, finite resource windows, graph protocols and hardware differences remain explicit. No FPS is substituted for provider-only inference.
