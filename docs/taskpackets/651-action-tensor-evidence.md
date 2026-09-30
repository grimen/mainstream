# Packet #651 — Action-recognition tensor and ROI evidence

Issue: https://github.com/grimen/mainstream/issues/651
Parent acceptance: #457. This packet supplies a real-runtime evidence path; it does not declare #457 accepted on a CPU-only result.

## Ownership and inputs

- Own tests/apps/issue_651/** and issue-specific build registration under tests/apps/issue_651 only. Coordinate any shared harness registration with its owner before changing shared build files.
- Read the open sample at src/apps/sample_apps/deepstream-3d-action-recognition, its 3D preprocess configuration, and the public NvDsPreProcessTensorMeta/classifier headers. Use the unmodified deepstream-3d-action-recognition binary and custom sequence-preprocess library.
- The #457 owner supplies tests/apps/issue_457/verify.py in draft PR #652 (packet/457). That path is absent from integration/v0.1 at this packet's base. CPU collector work may proceed from this packet and the public metadata contract, but integration with that verifier and this packet's final done gate require #652 to land first. Do not copy its draft file or create a substitute under #651 ownership.
- The known clip, exact config bundle, and a usable pinned ONNX action model with SHA-256 are required runtime inputs. Missing or unusable inputs are a blocked acceptance gate, not a skipped success.

## Contract

Provide a launcher/probe that invokes the unchanged sample with its configuration, observes metadata from the running GStreamer pipeline, and writes one machine-readable evidence JSON file with the fields below. After #652 lands, adapt that evidence to tests/apps/issue_457/verify.py under #651 ownership. Bind the observed binary, config files, custom library, clip, and model by path and SHA-256. Record command, process exit, direct bus EOS/error, device/backend, caps and memory identity, and source/frame IDs. The probe must read NvDsPreProcessTensorMeta from the actual batch and classifier metadata attached to the four configured ROIs; it may not infer either from stdout labels or a hand-authored trace.

The 3D tensor shape is [4, 3, 32, 224, 224]. The first valid zero-based output frame is 31 when the configured stride and subsample are one and zero. For each observed result, correlate the tensor with source ROI 0–3, frame identity, and nonempty classifier label. Require internally consistent per-ROI sequence ordering and finite tensor dimensions. Preserve event order so a verifier can distinguish a true EOS from process termination or a timeout. A label-only run, a tensor-only run, or a trace detached from the process fails.

## Tests first and local gate

Before implementation, derive CPU fixtures from the public metadata contract and this packet: valid four-ROI result, wrong tensor rank/shape, result before frame 31, missing ROI or label, mismatched source/frame, missing EOS, stale file, and forged provenance. Tests must exercise the evidence parser/probe boundary rather than mirror helper functions. Once #652 lands, add a compatibility run against its verifier; until then, report that check as pending dependency rather than passed. Run the issue-specific CPU tests and the repository's local formatting, lint, and boundary guard relevant to changed files. Record commands and results in the implementation PR.

After #652 lands, an opt-in AMD integration test launches the real binary with the pinned model and known clip, verifies direct metadata and EOS, then feeds the fresh evidence to #457's verifier. It fails with a named missing prerequisite or runtime error; it must not silently pass or synthesize GPU evidence. Defer this test while #448 owns the GPU.

## Done and forbidden actions

Done when #652 has landed, the CPU negative/positive contract is green, the launcher captures all required fields from one fresh real run, #457's verifier accepts that AMD run, and exact artifact/model hashes are recorded. The implementation PR must be draft until deferred AMD acceptance and independent review; its body must include Closes #651 and Refs #55. Keep #457 open until its separate complete gate passes.

Do not edit the sample source/config, frozen includes or seam headers, closed-set code, or #457's verifier without its owner. Do not substitute DS3D point-cloud elements, a direct inference shortcut, printed labels, or operator-authored tensor/ROI evidence.
