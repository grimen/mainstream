# B8 extended resource follow-up

The targeted 900-second B8 follow-up passes native collection, complete
transport/per-file verification, independent raw API/buffer/CSV/PID/clock audit
and a separate ten-second observer compatibility audit. Runtime revision,
source/plugin hashes, compiler/build settings and controls match final
`90810df3`; the measurement executable and frozen model are unchanged.

The earlier 300-second B8 profile's first-to-last 60-second RSS medians rose
about 34.68 MiB. This independent longer run approaches a stable band rather
than continuing that rise: its 100-second RSS medians are 1147.45, 1160.46,
1155.00, 1159.80, 1160.74, 1160.82, 1161.01, 1161.22 and 1161.28 MiB.
The final five medians differ by about 0.54 MiB. Peak RSS is 1167.15 MiB,
below the earlier short profile's 1222.55 MiB. Separate processes have different
initial allocator states; this is a finite-window stability observation, not
a causal memory-saving comparison or proof of a bound beyond 900 seconds.

![Independent B8 process RSS windows](rss-followup.png)

Descriptors remain 364, external imports 80, mappings/VA surfaces 160, events
ten, streams four and pinned capacity 5,644,800 bytes. Live device allocation
counts/bytes fluctuate without accumulating across the window. Last-versus-first
quintile medians fall for live device allocations, allocator in-use bytes and
VRAM, while GTT is unchanged. All observed ownership retires at teardown.
There are no command-submission, metadata, pending-frame or observer errors.

The observed pipeline rate is 934.53 FPS. This is diagnostic throughput under
resource observers, not a replacement formal FPS cell or a causal overhead
estimate. The earlier observed 300-second result and its 3.6% difference from
the plain median remain preserved; observer versions and run variation stay
explicit. The repeat uses the corrected generation-tracking observer.

[SUMMARY.json](SUMMARY.json) contains compact ranges and identity/scope checks.
The lossless archive retains every transported native log, CSV, API/process/
telemetry sample, exact package/driver/plot source and full audits/bins. Every
member is decompressed and rechecked for its original digest and byte count.
No weights, engines, videos, registries or executables are shipped. This resolves
the observed short B8 growth within the tested window while leaving longer
windows and unobserved internals explicitly outside the conclusion.
