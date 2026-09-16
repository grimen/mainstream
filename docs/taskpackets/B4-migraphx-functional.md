# Packet B4 — MIGraphX Provider Functional Validation

**Model:** GLM · **Wave:** 2 · **Blocked by:** A4 (skeleton), AMD box (RDNA3 sufficient)

## Objective
Flip A4's provider from mock-shim to real MIGraphX linkage and validate the 4-model matrix end-to-end: compile, `.mxr` cache behavior, op coverage, and bs=1/8 latency numbers that seed the benchmark spec (#8).

## Inputs (read-only)
- A4's landed provider + `tests` (mock seams you replace)
- `docs/research/inference/NOTES.md` — model matrix (YOLOv8s, ResNet-50, yolov8n-seg, OMZ person-detection), compile script commands
- `migraphx.h` + on-box ROCm install

## Ownership
- `tests/libs/infer/providers/migraphx/functional/**`, model artifacts under `tests/models/**` (LFS)

## Tasks
1. Real-linkage switch: remove shim, link `libmigraphx_c.so`; smoke `compile→save→load .mxr→run` on one model.
2. Matrix runs: per model — op coverage report (`migraphx-driver` failures → log), fp16 vs fp32 compile, cache-key correctness across batch sizes 1/2/4/8, `.mxr` load-vs-compile time.
3. Latency table: bs=1/8, sequential+stream, 3-run median; record GPU (RDNA3) — feeds benchmark baseline (mark non-target-hardware).
4. Fallback validation: any model failing MIGraphX-native → ORT MIGraphX-EP path from AMD wheel index; record which path each model took.

## Verification gate
All 4 models run inference through the provider API on RDNA3; cache + batch-variant tests green; latency/coverage tables committed.

## Done means
Phase-2 `nvinfer` detector path is functional on our stack; benchmark spec has measured seeds.

## Forbidden
Provider logic changes beyond bug fixes (issue to A4/A8); benchmarking beyond the matrix; touching ONNX Runtime provider internals (validate, don't modify).
