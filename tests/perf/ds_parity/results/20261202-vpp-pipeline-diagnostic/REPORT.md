# RX 7900 XT pipeline diagnostics after VA state reuse, 2026-12-02

YOLO11n, Release build, thirty required stable samples after ten discarded samples. These are short diagnostics, separate from sustained parity acceptance. The initial seven cases use revision `f4fd2b0d`, preserved on `evidence/perf-va-vpp-reuse-pre-b8-20261202`.

| Mode | Aggregate FPS | Stable samples |
|---|---:|---:|
| b4_overlap | 704.375 | 32 |
| b4_sync | 519.765 | 34 |
| b1_overlap | 339.424 | 33 |
| b1_sync | 263.588 | 34 |
| b8_sync | 483.294 | 34 |
| b4_iou_overlap | 717.939 | 33 |
| n16_full_mux | 146.824 | 34 |

Every source progresses and every run tears down cleanly. The B4 overlap case reaches 704.375 FPS, compared with 193.683 FPS in the earlier Release diagnostic; this cross-revision comparison includes the intervening stage/timing changes and is not an isolated single-change A/B claim. VA processing-state reuse has its separate matched stage comparison.

An alternating same-build B8 comparison at `9bf3666d` uses three valid runs per mode:

| B8 mode | Median aggregate FPS | Range |
|---|---:|---:|
| Synchronous | 493.176 | 480.471–503.294 |
| Explicit overlap | 584.727 | 580.848–599.515 |

B8 overlap improves the short-run median by 18.56%. Default B8 and N16 overlap remains conservative; these results use the explicit diagnostic flag. N16 still uses a four-sample engine and its oversized-buffer legacy path at this revision.

Raw logs, resource samples, commands, configs, model/cache digests, source/plugin/app hashes, and compiler settings are retained in `raw-evidence.tar.gz`. Tensor/metadata numerical checks are separate native tests. Matched-load latency, all-cell detection checks, sustained resource bounds, and the final 300-second AMD matrix remain open. No parity claim is made.
