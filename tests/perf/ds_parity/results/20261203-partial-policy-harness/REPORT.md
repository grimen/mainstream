# Partial-batch policy diagnostic harness

Benchmark revision `d1be01aa` adds an explicit fixed-capacity diagnostic mode to
the existing provider-only microbenchmark. The original mode compiles the actual
batch size. Diagnostic mode compiles the supplied capacity, feeds only the
actual input samples, and reports useful samples per second. It emits
`PARTIAL_POLICY_RESULT`, so padded results cannot enter the formal same-shape
provider comparison. No runtime policy or frozen interface changes.

Tests precede implementation: eight positive cases failed on the old argument
contract. The corrected harness covers actual batches one through four at
capacity four, graph on/off, separate program/input shapes, exactly one program
resolution before warm-up, warm-up-only graph admission, output release, and
invalid capacity rejection. All 53 CPU harness tests pass in the isolated
public-library container; host tests pass with five dependency skips. No FPS
thresholds occur in unit tests.

The queued native plan pins the existing YOLOv8s model digest, checks its ONNX
input contract (`images`, dynamic batch, float32 NCHW, spatial binding 640), and
rejects static batch, missing batch, incompatible spatial and float16 inputs.
FP16 remains the compute precision; provider tensors remain float32. Each
selected program resolves and warms before timing. A separate cache admits only
actual sizes 1/2/3/4; one context is active per process. This evaluation does not
claim simultaneous in-memory retention of every variant or a production policy
ready for promotion.

Native preflights and alternating three-run 30-second comparisons are queued
only after the frozen pipeline, provider, resource/loop, 900-second follow-up,
export and local resource audit finish. The measurements remain pending. They
are separate diagnostics, not additional formal parity cells; no earlier
measurement is restarted or relabeled.

The archive preserves CPU red/green logs, exact benchmark/test source, the
validated plan, drivers and queued-controller identity. Every member is
decompressed and verified against `FILES.json`.
