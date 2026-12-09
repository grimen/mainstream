# Audited resource windows

These are observed ranges and time bins. A resource-bound conclusion requires explicit interpretation; successful teardown alone is insufficient.

| Cell | First RSS MiB | Last RSS MiB | Peak MiB | FDs min–max | Mux pool misses | Mux surface requests |
|---|---:|---:|---:|---:|---:|---:|
| n1_b1_tracker0 | 1056.94 | 1057.07 | 1057.08 | 56–56 | 0 | 138006 |
| n4_b4_tracker0 | 1092.88 | 1093.29 | 1093.30 | 188–188 | 0 | 63575 |
| n8_b8_tracker0 | 1187.73 | 1222.41 | 1222.55 | 364–364 | 0 | 34067 |
| n4_b4_tracker1 | 1105.92 | 1107.34 | 1107.35 | 188–188 | 0 | 63522 |
| n16_b16_tracker0 | 1301.60 | 1365.23 | 1409.35 | 716–716 | 0 | 14781 |

| Extended N16 seconds | RSS median MiB | RSS min–max MiB |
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

The table reports actual medians within each bin. Complete bin ranges, allocator/live counts, per-device DRM memory, raw sampling intervals and finite observation scopes are in RESOURCE-WINDOWS.json. Mux-module creation requests do not identify private fallback allocations or live surface ownership. No counters are inferred from absent coverage.
