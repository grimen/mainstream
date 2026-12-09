# Five-cell resource and short-loop profiles

All 31 native observations pass post-collection structural audit: five compatibility checks, eighteen alternating B1/B8 overhead observations, five 300-second maximum-throughput profiles and three independent short-clip checks. Raw file hashes, execution records, PID/clock coverage, RESULT/CSV identities, graph replay, counter conservation and final release are revalidated. Every reported API ownership group and visible buffer category is balanced at teardown, with no overflow, untracked release or binding/resolution error.

This does **not** close the resource-bound gate. N16 RSS rises across the five-minute window, despite fixed descriptor/import/event/pinned counts and a buffer high-water mark already reached before measurement. Its live heap and queued buffers fluctuate substantially. The separate [900-second follow-up](../20261203-n16-resource-extended/REPORT.md) now shows a plateau after roughly 300 seconds without exceeding the earlier peak. This five-minute report retains the original transient; teardown alone is not used to diagnose a leak or establish stable RSS.

| Cell | First RSS MiB | Last RSS MiB | RSS change MiB | Peak GPU0 VRAM MiB | Peak GPU0 GTT MiB | FDs |
|---|---:|---:|---:|---:|---:|---:|
| n1_b1_tracker0 | 1056.86 | 1057.00 | +0.15 | 691.17 | 38.12 | 56 |
| n4_b4_tracker0 | 1114.55 | 1117.96 | +3.41 | 1662.89 | 104.27 | 188 |
| n8_b8_tracker0 | 1196.98 | 1216.28 | +19.30 | 3090.28 | 200.45 | 364 |
| n4_b4_tracker1 | 1119.66 | 1125.02 | +5.36 | 1658.91 | 106.27 | 188 |
| n16_b16_tracker0 | 1303.78 | 1408.25 | +104.47 | 5264.65 | 388.83 | 716 |

First/last RSS values are medians of the first/last fifth of the measured window. DRM values are per-process AMDGPU fdinfo, deduplicated by client and separated by PCI device. They do not include unrelated processes. The complete API, buffer and allocator ranges are in archived `audit/resource-audit.json`; `AUDIT.json` provides its digest and a review summary; the script deliberately leaves `bounds_verdict` unassessed. `RESOURCE-ANALYSIS.json` retains the specific unresolved N16 observation.

Diagnostic overhead medians (normal / buffers / combined) are 474.13 / 472.70 / 471.73 FPS at B1 and 733.77 / 751.20 / 781.40 at B8. Their run ranges overlap; combined changes are −0.5% and +6.5%. These are diagnostic observations, not causal speedup claims or parity FPS inputs.

All three short-loop cells (B1, B4+IOU, N16) consume more than three clip lengths per source, with valid detections, source progress, metadata and teardown. The URI source loops internally, so bus EOS counts do not measure those restarts.

Scope is explicit: public GstBuffer lifetimes include idle pooled objects when visible; pooled/private observations describe those pads and do not prove GPU-surface pool occupancy. Public pool-call outcomes are process aggregates. Surface-object interception is disabled and remains unmeasured. HIP copy counters measure accepted API payloads, excluding graph-internal traffic. Positive API coverage and clean teardown do not replace steady-state memory analysis.

`evidence.tar.zst` preserves raw profiles, API/helper samples, collector code, drivers and post-audit source. Every member is reverified in `FILES.json`. Binaries, weights, videos, engines and registries are excluded. Extract to a new root, then run `resource_audit.py --root resources --output audit.json`. Independent cross-family review remains pending.
