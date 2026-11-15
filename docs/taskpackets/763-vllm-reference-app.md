# Packet 763 — unchanged vLLM reference app on AMD

Issue: https://github.com/grimen/mainstream/issues/763
Parent: #427

## Contract

Run `src/apps/reference_apps/deepstream-vllm-plugin/vllm_ds_app_kafka_publish.py` unchanged against production Mainstream and a real vLLM model on the RX 7900 XT. Use AMD's RDNA ROCm wheels and a public image-only VLM that fits 20GB. The test must observe an application `vlm-result` signal and validate its dry-run JSON payload. No fake model/module, application source edit, process hook, or EOS-only acceptance.

## Ownership

- `docs/taskpackets/763-vllm-reference-app.md`
- `tests/apps/vllm_plugin/**`
- `tests/CMakeLists.txt` (vLLM registration only)
- `src/bindings/pyservicemaker/buffer.py` (GstBuffer metadata/tensor adapter)
- `src/bindings/pyds_lite/pyds_shim.c` (raw-surface test fixture)
- `src/bindings/pyds_lite/__init__.py` (fixture binding)
- `docs/PARITY.md` (vLLM row only)
- `docs/parity/CHANGELOG.md` (one entry)
- `docs/parity/VLLM-PLUGIN.md`

Do not edit NVIDIA application sources or frozen headers. Production runtime changes require a separately identified contract gap.

## Verification

- The harness proves the NVIDIA application source hash before execution.
- A real public VLM loads through AMD's ROCm vLLM stack and returns a nonempty result for a finite video.
- The unchanged app reaches EOS and emits valid dry-run JSON with stream and segment fields.
- Relevant Python/runtime tests, native gates, formatting/lint, linker oracle, and boundary guard run locally on the AMD host.

## Done

The issue's Done criteria pass locally, the branch contains only owned changes, and the PR contains `Closes #763` and `Refs #55`.
