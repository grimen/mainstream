# Output component diagnostic contracts

The standalone diagnostic calls the recorded open engine's existing
`stage_primary_outputs`, custom-parser bridge and `attach_det` helpers without
changing production source or adding runtime interfaces. It supplies one
Float32 `[1,84,8400]` output with twenty distinct synthetic boxes/classes and
0.9 confidence. All attached classes, confidence and coordinates are checked.

CPU tests pass successful results through the real bridge and metadata helper;
failed, corrupt and non-finite parser results cannot complete. A CPU build
refuses device mode and reports host staging as unmeasured. The complete
58-test harness suite passes in the isolated public-library container. Existing
source-specific CMake warning exceptions are retained; two unused dead HIP
branches are warnings in the CPU-only component build. No runtime source or
test golden is edited.

The native diagnostic is queued after all timed workloads, B16/finite checks and
the native tracker repeat. It will seed a device tensor before warm-up, warm ten
samples, then alternate three plain/observed pairs of 1,000 samples. The pinned
host region and copy stream are retained by the existing helper. Every sample
must produce twenty correct detections; every run must finish after successful
copy-stream synchronization and resource release. A failed drain prevents early
buffer release and makes the run incomplete.

Readback timing covers the actual per-sample staging helper and its stream wait.
Parsing covers the bridge, callback, argument preparation and uncontended mutex.
Attachment covers detection descriptor preparation and the existing helper.
Clustering, other frame-size transforms, tensor metadata and destruction are
outside this component measurement. Native identity, source/parser/binary hashes,
commands, run spread and instrumentation overhead will be recorded separately.

This is a synthetic component diagnostic. It does not execute the model or
provider, and cannot supply inference FPS or end-to-end acceptance. Native device
timings remain pending. The archive preserves the exact queued package,
controllers and red/green test history; every member was decompressed and
verified.
