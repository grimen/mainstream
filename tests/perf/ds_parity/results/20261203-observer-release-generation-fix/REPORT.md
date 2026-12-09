# Resource observer release-generation correction

The first final-runtime 900-second N16 application completed successfully, but
its resource evidence is rejected. Exit status is zero, every source progresses,
metadata is valid and teardown balances all recorded ownership; two untracked
releases invalidate API coverage. The raw record and rejecting audit are retained.
This is not accepted resource-bound evidence.

A deterministic CPU fixture exposes a generation race: the backend releases a
handle, another thread allocates the same pointer or VA ID, then the original
release wrapper returns. Recording release only after that return lets the new
creation collide with the old registry entry. The old observer fails HIP sync,
HIP async, VA-buffer and VA-surface reuse cases, including VA ID zero. This proves
a possible loss mechanism; the old native record does not identify which API
families supplied its two missing observations.

The corrected observer detaches the old record before calling the real API,
without holding the registry lock across that call. Success retires the captured
generation; failure restores it. A new generation can be tracked independently.
Aliases remain deduplicated. A genuine unobserved allocation still produces an
untracked-release error, and failed API status/output behavior is preserved.
Per-group error totals now aid diagnosis without weakening acceptance.

Tests were added in `2164c58c`, followed by the fix in `8a3d1382`. All 61 harness
tests pass in the isolated public-library container; the host passes with seven
dependency skips. The corrected native observer passes a separate ten-second
compatibility observation. Its new 900-second repeat is pending. No runtime,
frozen interface, model, measurement executable or timed pipeline is changed.

The 31 previously completed main resource observations also pass independent raw
audit. Their observer version remains explicitly separate from the corrected
extended repeat. Structural validity is not a resource-bound conclusion or proof
of zero instrumentation overhead. Final interpretation awaits the repeat.

The lossless archive retains the rejected native logs, CSV, API/process/telemetry
samples and execution hashes, the raw rejection and main-series audits, before
and after observer sources, deterministic fixture, test source and red/green/full
suite logs. Every archive member is decompressed and rechecked against its
original digest and byte count. No model, clip, engine or executable is included.
