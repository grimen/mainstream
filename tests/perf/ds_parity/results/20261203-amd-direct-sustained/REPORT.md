# Sustained AMD public-provider inference

All four supported public-provider cells have three audited 300-second measured runs after separate 30-second warm-ups. Rehashing relocated logs, execution records, PID resources and telemetry and recomputing each median returns no errors. Every run verifies actual batch shape, device input/output, successful graph replay and output release. Backend-driver rates remain separate diagnostics.

| Cell | AMD provider FPS | NVIDIA direct FPS | AMD/NVIDIA |
|---|---:|---:|---:|
| B1 | 679.410 | 607.790 | 1.118 |
| B4 | 1207.006 | 748.604 | 1.612 |
| B8 | 1444.461 | 743.168 | 1.944 |
| B4+IOU label | 1204.702 | 750.288 | 1.606 |
| N16/full-mux-B16 | unmeasured | 718.448 | unmeasured |

The direct IOU-labeled cell measures inference without tracker execution. N16's pipeline uses inference capacity four, so AMD same-shape B16 remains unavailable. All four measured ratios exceed the 0.8 threshold against this available reference; these are RX 7900 XT versus RTX 4060 Laptop with AMD graph replay enabled and NVIDIA CUDA Graph disabled. They do not establish same-class or identical execution-protocol parity.

The first rejected ten-iteration preflight is preserved alongside its corrected, separately named retry. It made no inference measurement. The completed sustained series uses 1000 as its iteration argument and an independently enforced 300-second measured window.

`evidence.tar.zst` retains raw AMD logs and sidecars, result/command manifests, frozen collector sources, controller history and post-audit code. Every member is reverified against its original digest and size in `FILES.json`. Binaries, engines, videos and weights are excluded. Extract to a new root, then run `direct_audit.audit_series(root, "amd", 300)`; use the separately committed NVIDIA direct archive for a merged comparison. `PROVENANCE.json` binds transport, model, runtime and controls.

Provider evidence is complete for B1/B4/B8. The optimized pipeline matrix is recorded separately in `../20261203-msgprobe-sustained-r2/`. The separate five-cell resource/loop audit and extended N16 plateau observation are preserved under `../20261203-resource-profiles/` and `../20261203-n16-resource-extended/`. The alternating B8 comparison reproduces a staging regression under active investigation in #999. Same-class qualification, same-shape AMD B16 and independent cross-family review remain open; formal acceptance remains incomplete.
