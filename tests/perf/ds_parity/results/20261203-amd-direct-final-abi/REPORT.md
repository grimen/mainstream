# Final-runtime sustained provider results

Final runtime `90810df3` completes all four public-provider cells: separate
30-second warm-ups and twelve 300-second measurements pass the raw log,
execution, artifact, graph and PID/clock audits. Model, source, build and control
bindings match the completed pipeline manifest. The complete pipeline/resource
export and overall acceptance remain separate.

| Cell | AMD median FPS | AMD run range | Available NVIDIA FPS | Ratio |
| --- | ---: | ---: | ---: | ---: |
| B1 | 679.95 | 677.57–689.69 | 607.79 | 1.119× |
| B4 | 1211.68 | 1209.97–1223.99 | 748.60 | 1.619× |
| B8 | 1447.61 | 1441.89–1461.37 | 743.17 | 1.948× |
| B4 tracker-labelled cell | 1221.82 | 1207.32–1222.00 | 750.29 | 1.628× |
| B16 | Unmeasured in this series | — | 718.45 | — |

These are provider-only rates, including synchronous run and output release.
The tracker-labelled direct row exercises the same B4 provider and does not run
tracking. Both runtimes use device input/output and the same frozen YOLOv8s
model, shapes and FP16 compute protocol. AMD requests graph replay; the NVIDIA
TensorRT reference has CUDA Graph disabled. Those protocol differences remain
explicit. The separate backend-driver logs are retained but never substituted
for the public-provider metric.

All four measured inference ratios exceed 0.8 against the available RTX 4060
Laptop reference. RX 7900 XT and RTX 4060 Laptop are different hardware classes;
this does not establish a same-class comparison. The separately queued B16
numerical/sustained attempt uses a newer wrapper binary and must retain its own
provenance. No B4 measurement stands in for B16.

The initial local audit ran before rsync finished. Its incomplete-copy failures
are preserved under `rejected-premature-local-audit/`. After the transfer exited
successfully, `AUDIT-r2.json` rehashed and reparsed the complete four-cell copy
without errors; binding-manifest hashes remained unchanged. This was a local
observation error, and no native measurement was restarted.

The archive contains 138 files: raw records, manifests, audited summaries, exact harness
sources and controller code. Every compressed member was decompressed and
verified. The NVIDIA reference is independently re-audited here; its raw runs
are preserved in `20261203-nvidia-direct-sustained/`. Resource, short-loop,
extended-window, finite-stage and final B16 checks remain pending before the
latest runtime's final acceptance conclusion.
