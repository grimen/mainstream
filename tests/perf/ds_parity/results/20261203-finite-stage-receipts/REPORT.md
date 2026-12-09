# Finite EOS stage receipts

All five NVIDIA cases pass a fresh raw-evidence audit. The 2-second stream-copy command produces 62 decoded frames per source (2.066667 seconds), as counted by ffprobe. Source, decoder, converter, mux, infer and sink totals agree for every source and every case. The finite pipeline drains naturally to EOS. This is a separate correctness diagnostic, not FPS evidence.

| Cell | Frames at each stage | Sources | Provider calls |
|---|---:|---:|---|
| n1_b1_tracker0 | 62 | 1 | unmeasured |
| n4_b4_tracker0 | 248 | 4 | unmeasured |
| n8_b8_tracker0 | 496 | 8 | unmeasured |
| n4_b4_tracker1 | 248 | 4 | unmeasured |
| n16_b16_tracker0 | 992 | 16 | unmeasured |

The source point is decoded-source output before conversion. Encoded access units are not counted as decoded frames. Caps are captured once per observed pad; batch-size histograms and per-source counts preserve partial-batch information. NVIDIA provider calls remain unmeasured; expected chunk counts are not relabeled as observed calls.

The matching AMD diagnostic is queued after all timed/core, resource, partial-policy and B16 work. Its post-validator also requires the actual primary-engine call/sample/failure totals to reconcile with observed mux batches and conservative inference capacity. AMD results remain pending. No timed matrix or runtime code changed.

Tests precede implementation. Reordered-source and partial-batch fixtures preserve borrowed buffer references; negative cases reject dropped frames, malformed metadata, incomplete EOS and wrong provider counts. All 56 harness tests pass in the isolated public-library container; host tests pass with six dependency skips. The collector compiles with public headers and GStreamer libraries without linking vendor implementation libraries.

The post-audit re-reads logs, execution records, configurations and every recorded raw-file digest, rechecks frozen model/parser identity, and recomputes counts/caps. A compressed full audit and source/driver snapshots are retained. The observed NVIDIA PID belongs to the docker client, so its process samples do not establish application resource coverage. Weights, engines, videos, binaries and registries are excluded from this archive. Every compressed member is decompressed and verified against FILES.json.
