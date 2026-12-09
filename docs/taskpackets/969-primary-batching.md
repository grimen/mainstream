# Packet #969 — true primary inference batching

**Issue:** #969  
**Branch:** `packet/perf-primary-batch-2`  
**Priority:** P1  
**Effort:** L

## Contract

Implement the primary-batch phase from `OPTIMIZATIONS_1.md` without changing frozen headers or the public provider ABI:

- Preprocess eligible primary frames into distinct slices of one contiguous device tensor.
- Execute one provider call per nonempty inference chunk, with no per-frame preprocessing wait.
- Maintain an explicit tensor-slot to frame-meta mapping.
- Split outputs into correct per-sample pointer/shape views and parse only actual samples.
- Preserve numerical results, metadata ownership, partial batches, ordering, and EOS behavior.
- Existing single-frame behavior remains the fallback for unsupported paths.

## Ownership

- `src/libs/gstelements/nvinfer/gstnvinfer.c`
- `src/libs/gstelements/nvinfer/nvinfer_engine.c`
- `src/libs/gstelements/nvinfer/nvinfer_engine.h`
- `src/libs/gstelements/nvinfer/nvinfer_preproc_hip.cu`
- `src/libs/gstelements/nvinfer/nvinfer_preproc_hip.h`
- `tests/libs/gstelements/nvinfer/test_nvinfer_migraphx_device.c`
- `docs/taskpackets/969-primary-batching.md`

Do not edit `includes/`, `provider.h`, `nvbufsurface_va.h`, provider implementation, or unrelated files.

## Tests first

Derive tests from the NVIDIA batching contract and provider output-lifetime contract:

- Two distinct device frames in one eligible batch cause one provider call with actual batch two.
- Distinct inputs remain in their own tensor slices and produce correctly mapped output metadata.
- Partial batches execute once and expose only actual samples.
- Unsupported host/plugin/sequence paths retain the existing fallback.
- Provider output storage remains valid until parsing/metadata copy is complete.

No FPS assertions in unit tests.

## Verification gate

- Focused nvinfer tests plus relevant app tests on the RX 7900 XT.
- Native gates on the AMD host, serially for GPU tests.
- YOLO11n parity benchmark with the same inputs/configs as the previous baseline; record run spread and correctness.
- No parity claim from this packet alone.

## Done criteria

Tests and focused gates pass, the benchmark is recorded, the PR contains `Closes #969` and `Refs #55`, and issue #969 plus Projects V2 are synchronized.
