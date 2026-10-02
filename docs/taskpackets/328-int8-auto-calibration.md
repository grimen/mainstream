# Packet #328 — INT8 auto-calibration

**Issue:** #328 · **Refs:** #55
**Base:** `integration/v0.1` · **Branch:** `packet/328`

## Ownership

`src/libs/infer/providers/migraphx/` (corpus loader, quantize path, cache key), the `int8-calib-file` use in `src/libs/gstelements/nvinfer/nvinfer_engine.c`, and `tests/libs/gstelements/nvinfer/test_int8_calib.c`. `includes/` and `provider.h` stay frozen. The corpus is not stuffed into `ProviderConfig.reserved`.

## Contract

`int8-calib-file` is a portable text corpus, not a TensorRT calibration cache:

```
mainstream-int8-calib 1
name <input>
shape <d0> <d1> ...
samples <N>
<N lines of float32 values>
```

When `network-mode=1` and the file is set, `nvinfer_engine_open` loads it and `migraphx_quantize_int8_options_add_calibration_data` receives every sample before `migraphx_quantize_int8`. A missing, empty, or malformed file, or a shape that does not match the compiled input, fails the compile with an actionable error. The engine cache key includes a digest of the file, so a sample change does not reuse the previous `.mxr`. With no file, the existing uncalibrated INT8 path stays (closed packet #193).

## Verification

`nvinfer_int8_calib` is CPU-only (parser, rejection, mock hook, cache key). `nvinfer_int8_calib_amd` runs the shipped provider and `nvinfer_engine_open` on HIP device 0 and compares the quantized conv to FP32. It SKIPs only when `libmigraphx_c` is absent. GPU runs take `MAINSTREAM_GPU_LOCK` when that variable names a lock file, and they are `RUN_SERIAL`.
