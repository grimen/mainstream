# RX 7900 XT Release diagnostic, 2026-12-02

YOLO11n, revision `7b2fd0b1`, Release (`-O3 -DNDEBUG`), 60 required stable samples after ten discarded samples, three runs per cell. These short runs do not satisfy the 300-second sustained gate.

| Cell | Valid runs | Median aggregate FPS | Run range |
|---|---:|---:|---:|
| n1_b1_tracker0 | 3 | 213.825 | 211.651–221.571 |
| n4_b4_tracker0 | 3 | 193.683 | 187.127–198.508 |
| n8_b8_tracker0 | 3 | 192.297 | 189.109–195.406 |
| n4_b4_tracker1 | 3 | 193.238 | 190.683–194.113 |

Values are generated from `summary.json`; raw configs, commands, logs, manifests, telemetry, and process samples are in `raw-evidence.tar.gz`. Engine/model binaries are excluded; their recorded digests remain in the manifests.

All-source progress and clean teardown pass for these four short cells. N16, matched-load pipeline latency, all-cell metadata validation, short-file looping, and sustained resource bounds remain open. The earlier AMD Debug measurements are retained in their original series; the build change is not an isolated same-revision A/B performance claim. Perf recording was denied by host policy; the attempted warm-up profile produced no samples and did not profile the measured runs. No parity claim is made.
