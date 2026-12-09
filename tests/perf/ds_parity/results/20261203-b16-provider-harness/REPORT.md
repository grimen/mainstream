# Isolated B16 provider capability harness

The public provider contract declares shape/batch inputs without a batch-eight
limit. The benchmark's previous eight-sample cap did not establish that the
provider itself cannot execute B16. Revision `da0bb828` therefore admits sixteen
samples in this isolated benchmark and verifies every output's leading batch
dimension. The pipeline's conservative capacity-four fallback is unchanged.

A separate numerical preflight obtains sixteen independent batch-one FP16
references from distinct inputs, destroys that context, then compares every
B16 output value in order. It requires contiguous float32 device tensors,
matching output dimensions and finite values. Tolerances are fixed before
collection: absolute 0.02 plus relative 0.02 per value. Graph admission is
confined to ten warm-up calls and sealed before comparison; correctness copies
are outside inference timing. The raw report includes actual output dimensions,
compared-value count, mismatches/non-finite counts and worst error ratio.

Tests precede implementation. CPU counterexamples detect corrupted samples,
non-finite values and incorrect output batch dimensions. All 54 harness tests
pass in the isolated public-library container; host tests pass with five
dependency skips. Rejected intermediate builds and red/green logs are retained.
These CPU tests do not establish native B16 support or performance.

The queued native probe uses the frozen YOLOv8s model and `90810df3` provider
library. It starts only after the existing pipeline/provider/resource/extended
and partial-policy chains finish and their exports pass verification. Numerical
and five-second capability checks gate a separate thirty-second warm-up and
three 300-second runs. Any failure stops this attempt and preserves its evidence;
no failed rate is promoted or replaced by B4 throughput.

Native capability remains unmeasured. This supplemental experiment uses a newer
benchmark binary with stricter output checks and keeps its provenance separate
from the already-running four-cell provider series. It cannot retroactively
relabel that series or change the full-mux pipeline's inference capacity.

The archive preserves exact source, model-pinned plan, CPU contracts, failed and
successful logs, and queued-controller identity. Every member is decompressed
and verified against its original digest and size in `FILES.json`.
