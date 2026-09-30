# Packet #653 — Joined stream ID and Triton ensemble count

Issue: https://github.com/grimen/mainstream/issues/653
Parent acceptance: #459; nvinferserver runtime prerequisite: #329.

## Ownership and inputs

Own the smallest observation change in src/apps/sample_apps/TritonBackendEnsemble/nvdsinferserver_custom_impl_ensemble/nvdsinferserver_custom_process_ensemble.cpp, an issue-specific tests/apps/issue_653/** contract, and the required patches/ entry if the upstream source changes. The shipped sample app/config and Triton backend model remain under their existing owners. Coordinate the observer's evidence schema with #459's harness owner before coupling the two.

The open processor already receives OPTION_NVDS_SREAM_IDS and INFERENCE_COUNT in inferenceDone(); the optional ENABLE_DEBUG line currently prints a count with only batch index. The backend's batched INPUT log is not a joined per-result observation. Preserve that distinction.

## Contract

Expose a stable, machine-readable record for each actual inferenceDone result that joins stream ID, backend INFERENCE_COUNT, batch/result identity, and run identity at the point where both values are available. Bind each record to the real nvinferserver component; do not pair separate asynchronous log lines by timestamp or batch index. If the arrays are absent, have incompatible lengths, or a result cannot be joined uniquely, emit a hard error for the acceptance path. Make output deterministic under concurrent batches and retain enough ordering/identity to prove each stream's count advances independently.

#459's acceptance harness must consume this joined observation alongside real vehicle classifier labels and direct EOS. A CPU-only fixture can establish parser/schema behavior; only the pinned model, real Triton backend, and AMD run can establish acceptance. The sample's public app/config behavior and backend count semantics must remain unchanged.

## Tests first and local gate

Write tests from the source callback contract before implementation: two interleaved streams with independent count sequences; reordered batches; duplicate/missing stream IDs; count-array length mismatch; non-advancing or cross-stream count; absent labels; absent EOS; malformed/stale observation; and a good joined sequence. Require exact per-result joins, not merely presence of both kinds of line. Run local CPU tests, relevant build, formatting/lint, and boundary guard. Record commands and exact results in the implementation PR.

The opt-in AMD gate runs the unchanged sample/config through nvinferserver and its custom backend, records the joined records from one fresh process, checks vehicle classifier labels and EOS, and feeds #459's verifier. Missing #329 runtime or pinned model is an explicit failed/blocked prerequisite, never a green skip. Defer device execution while #448 owns the GPU.

## Done and forbidden actions

Done when the joined path survives concurrent-batch tests and real AMD evidence demonstrates independently advancing counts per stream, labels, EOS, and artifact provenance accepted by #459. Open a draft implementation PR with Closes #653 and Refs #55; keep #459 open pending its complete acceptance.

Do not replace nvinferserver with direct ORT, edit the sample app/config or backend count algorithm, rely on raw backend INPUT logs as joined evidence, or read closed-set binaries. Do not edit frozen headers. Any upstream source modification requires an in-file change notice and a corresponding patches/ entry; if that owner review cannot be obtained, stop at a reviewed observer and record the blocker.
