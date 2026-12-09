# Optimized YOLOv8s sustained message-probe pipeline

Runtime `25c439e1` includes retained primary output staging and producer-stream completion. All five cells, two modes and three 300-second measured runs after separate warm-up/discard complete successfully. Post-collection rehashing and revalidation of all AMD runs against the committed NVIDIA reference returns no errors.

| Cell | AMD FPS | NVIDIA FPS | AMD/NVIDIA | AMD p99 ms | NVIDIA p99 ms |
|---|---:|---:|---:|---:|---:|
| n1_b1_tracker0 | 468.94 | 479.24 | 0.979 | 240.522 | 207.637 |
| n4_b4_tracker0 | 737.05 | 594.15 | 1.241 | 260.132 | 224.567 |
| n8_b8_tracker0 | 754.04 | 571.39 | 1.320 | 270.294 | 258.784 |
| n4_b4_tracker1 | 722.00 | 587.92 | 1.228 | 251.310 | 221.787 |
| n16_b16_tracker0 | 739.33 | 563.95 | 1.311 | 283.835 | 312.881 |

All five matched-load p99 ratios pass the 1.5× gate, and every AMD zero-copy ratio is 1.0. All-source progress, metadata, clock windows, CSV identities, graph replay, configuration/control identity and resource-sample coverage pass. Internal resource bounds remain a separate check.

Against the prior AMD parser-scope sustained series, B1 throughput rises 31.3%; the larger cells are 2.4–8.6% lower. These matrices were collected at separate times with unpinned clocks, limiting causal attribution. The alternating short B1 staging/stream comparison is retained separately. The larger-cell reductions remain part of the measured tradeoff.

Acceptance remains incomplete. Provider-only sustained measurements and final internal-resource/short-loop checks are pending. RX 7900 XT versus RTX 4060 Laptop does not establish a same-class hardware claim. N16 uses inference capacity four, so a same-shape AMD B16 provider comparison remains unavailable. Pipeline FPS does not supply the infer_fps gate.

The archive preserves all AMD raw runs, configs, collector sources/drivers and the first rejected provider preflight. That preflight passed an invalid ten-iteration argument; it made no inference measurement, and the resource queue held. Its corrected retry uses separate filenames. The completed pipeline matrix was preserved.

`FILES.json` records every compressed member’s original size and digest; each member was decompressed and verified. `PROVENANCE.json` binds runtime, benchmark, model and controls. Extract with `tar --zstd -xf raw-evidence.tar.zst`; AMD evidence is under `pipeline/amd/`. Re-run `compare_e2e.py` with the extracted `pipeline/` root and the committed NVIDIA reference. Models, videos, engines, registries and executables are excluded. Independent cross-family review remains pending.
