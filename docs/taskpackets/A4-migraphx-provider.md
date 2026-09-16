# Packet A4 — MIGraphX InferenceProvider Skeleton

**Model:** GLM (or Codex) · **Wave:** 1 (day 2, after A8 freezes the provider header) · **Blocked by:** A8 header freeze

## Objective
Implement the MIGraphX `InferenceProvider` that slots into the open `nvdsinfer_backend` seam — logic-complete and unit-tested without a GPU; functional tests land in hardware week (B4).

## Inputs (read-only)
- `docs/research/inference/migraphx.h` (251-fn C API) + `docs/research/inference/NOTES.md`
- Fork `src/utils/nvdsinfer/nvdsinfer_backend.h` (the seam — open source)
- Architect-frozen `src/libs/infer/providers/provider.h` (the interface you implement)

## Ownership
- `src/libs/infer/providers/migraphx/**`, `tests/libs/infer/providers/migraphx/**`

## Contract (from provider.h + NOTES.md)
- `load/compile` from ONNX with compile options (fp16 flag, offload copy, `migraphx_compile_mode_*`)
- **`.mxr` cache** keyed by `(model-content-hash, input-shape, batch-size, precision)` — compile-once, load-many; eviction policy documented
- `run`: build `migraphx_arguments` from raw device pointers + strides (zero-copy where layout allows; document when a staged copy is required)
- Batch policy hooks: compile-per-batch-size variants + pad-to-fixed-batch fallback
- Clean error mapping to provider error codes (never throw across the C boundary)

## Method
1. Unit-test the cache-key logic, batch-variant selection, and argument-building (against mock program objects — mock the *migraphx C API boundary*, never the provider contract).
2. Wire real migraphx calls behind a thin shim so the hardware week only flips the shim to real linking.
3. Document the ONNX→ops-coverage report plan (B4 will run `migraphx-driver` against the 4-model matrix).

## Verification gate (CI)
Compiles against provider.h; all unit tests green; zero GPU calls at test time; shim boundary reviewed (cross-family).

## Done means
B4 (hardware) links real MIGraphX and runs the model matrix without provider-logic changes.

## Forbidden
Modifying `provider.h` (issue to A8 instead); calling TensorRT/CUDA anything; blocking on model files (B4 owns those).
