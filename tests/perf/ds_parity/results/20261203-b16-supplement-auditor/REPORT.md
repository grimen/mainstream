# Supplemental B16 audit contracts

The B16 numerical and sustained attempt uses a newer wrapper benchmark with
output-shape checks. Its post-collection audit therefore produces a separate
proof; it never replaces the core four-cell provider manifest or its binary
identity. Native B16 results remain pending.

Before exposing a rate, the auditor requires the exact numerical, preflight,
30-second warm-up and three 300-second execution sequence. It rehashes raw logs,
execution records, PID-scoped resource clocks and telemetry. Artifact paths and
digests must agree with the recorded compile commands and queued source package.
Resource windows must cover each execution and remain ordered across processes.

The numerical result must compare all 11,289,600 B16 output values against
independent B1 references at the predeclared 0.02 absolute and relative tolerances,
with no mismatches or non-finite values. Batch shape, graph replay call counts,
useful-sample rates and three-run median/spread are recomputed from raw results.
Source, provider-library, build configuration, model and controls must match the
final core runtime. A B4 padded result cannot enter the B16 metric.

The CLI also re-audits the completed core pipeline and direct series and refuses
to overwrite a prior audit. It preserves a failed supplement as an invalid proof
with no inference rate. A separate local worker waits for the B16 export, checks
transport and pinned audit-source hashes, and then invokes this read-only audit.

Contract tests cover changed logs, missing/duplicate runs, source/library/model
identity, controls, package changes, numerical and boolean counters, partial
batches, short windows, wrong PIDs, resource gaps, artifact changes, timeouts,
summary changes and invalid graph calls. All 60 harness tests pass in the isolated
container; the host passes with seven dependency skips. These are synthetic
evidence-parser fixtures, not GPU measurements or performance-threshold tests.

The archive preserves the exact auditor/tests, command plan, waiting worker and
local gates. Every member was decompressed and verified. Passing these tests
does not establish native B16 support, performance parity or a same-class NVIDIA
comparison.
