# Sustained NVIDIA direct inference reference

RTX 4060 Laptop GPU, frozen YOLOv8s FP16, explicit batch, device-resident input
and output, CUDA Graph disabled. Each cell has a separate 30-second warm-up and
three 300-second measured runs. All 20 executions pass raw-log, artifact,
execution-record, PID-resource, telemetry, shape and elapsed-window audits.

| Cell | Inference FPS, three-run median |
|---|---:|
| B1 | 607.790 |
| B4 | 748.604 |
| B8 | 743.168 |
| B4, tracker-configured pipeline cell | 750.288 |
| B16, N16 pipeline cell | 718.448 |

Tracker and source count identify the associated pipeline cell; the direct tool
executes inference only. FPS includes the verified batch factor. These rates are
the reference for a separate public MainStream provider measurement. They do
not establish AMD parity or a same-class hardware comparison.

`evidence.tar.zst` includes raw logs, commands, execution/resource/telemetry
sidecars, result JSON, the original collector package and the post-run audit.
`FILES.json` records every member's size and digest, reverified after compression.
`PROVENANCE.json` identifies the collector and auditor revisions. Extract with
`tar --zstd -xf evidence.tar.zst`, then call `direct_audit.audit_series()` with
the extraction directory and runtime `nvidia` to repeat the audit.
