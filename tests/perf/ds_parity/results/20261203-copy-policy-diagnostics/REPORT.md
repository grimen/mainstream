# Output-copy policy diagnostics

A diagnostic preload adapter changes only public HIP host-allocation flags and output-copy packetization; production source and the frozen model remain unchanged. Four numerical/error staging gates precede each round. The isolated copy/CPU-scan test preserves checksums at B1/B8 and shows similar transfer/readback times across policies; it is not model inference or a parity measurement.

Round 1 completes sixteen raw-audited observations (four warm-ups and three 30-second post-discard B8 runs per policy):

| Policy | Median FPS | Run range |
|---|---:|---:|
| Default | 763.23 | 733.33–763.40 |
| Non-coherent pinned | 787.97 | 764.33–793.53 |
| Per-sample chunks, one final wait | 777.67 | 773.20–803.30 |
| Per-sample chunks and waits | 770.23 | 748.33–790.00 |

The small median changes do not recover the earlier 886 FPS parser-scope baseline. Clocks remain unpinned; no cache-policy root cause or production change is inferred from this trial. Raw logs confirm the selected adapter policy, and manifests bind its source/library digests. The first round inherits the process's SDMA environment; round 2 captures that axis explicitly.

Round 2 tests SDMA enabled/disabled with default and combined non-coherent/chunked staging. All four initial numerical gates pass, but the third measured SDMA-disabled/default-policy run loses its GPU context and aborts with `amdgpu` hard-recovery output. Its missing RESULT/CSV and nonzero exit remain failures. Later observations are absent because the collector correctly stops. The experiment is incomplete; incomplete candidates receive no three-run median, and SDMA disabled is not promoted. This identifies the failed configuration, not a proven driver or application root cause.

A subsequent device probe sees gfx1100 and the default-SDMA numerical staging gate passes. The later fair-parser comparison uses the unchanged default copy configuration; adapter libraries are removed from its environment.

`evidence.tar.zst` preserves both rounds, failed/missing evidence status, native gates, adapter and collector source, the isolated probe, raw hashes and full post-audits. Every member is reverified in `FILES.json`. Binaries, engines, videos and weights are excluded. These diagnostics cannot supply sustained inference or parity gates. The SDMA switch is documented by [AMD](https://rocm.docs.amd.com/projects/HIP/en/latest/how-to/debugging.html); its documentation does not establish safety or benefit for this pipeline.
