# Packet 332 — ORT + MIGraphX execution provider

**Issue:** https://github.com/grimen/mainstream/issues/332
**Base/branch:** `integration/v0.1` → `packet/332`
**Parent:** #171. Refs #55 (do not close #55).

## Ownership

- `src/libs/gstelements/nvinferserver/nvinferserver_ort.c`
- `src/libs/gstelements/nvinferserver/nvinferserver_ort.h`
- `src/libs/gstelements/nvinferserver/nvinferserver_ort_abi.h`
- `src/libs/gstelements/nvinferserver/nvinferserver_engine.c`
- `src/libs/gstelements/nvinferserver/nvinferserver_engine.h`
- `src/libs/gstelements/nvinferserver/nvinferserver_cfg.h` (two non-file fields only)
- `src/libs/gstelements/nvinferserver/CMakeLists.txt` (stop linking `libonnxruntime` into the plugin)
- `src/libs/gstelements/nvinfer/nvinfer_engine.c` (`try_ort_migraphx` must not record dlopen as a backend)
- `tests/libs/gstelements/nvinferserver/test_nvinferserver_ort_ep.c`
- `tests/libs/gstelements/nvinferserver/test_nvinferserver_ort_ep_amd.c`
- `tests/libs/gstelements/nvinferserver/fake_ort_ep.c`
- `tests/libs/gstelements/nvinferserver/CMakeLists.txt`
- this packet

Do not edit `includes/`, `docs/research/contracts/provider.h`, or `nvbufsurface_va.h`. Do not add nvinfer config-file keys. Do not link `libonnxruntime` or `libmigraphx_c` into plugins.

## Contract

Native `libmigraphx_c` stays the v1 default (`NVINFERSERVER_PROV_AUTO` / unset env).

`NVINFERSERVER_PROV_ORT_MIGRAPHX` or `MAINSTREAM_INFER_PROVIDER=ort-migraphx` selects ORT+MIGraphX. The implementation dlopens ORT (no link), resolves `OrtGetApiBase` → `GetApi(23)`, and calls `SessionOptionsAppendExecutionProvider_MIGraphX` with `device_id` **before** `CreateSession`. `session.disable_cpu_ep_fallback=1` is set on that path. A session is not created when the EP symbol is missing or the append/session call fails.

`ORT_MIGRAPHX_MODEL_CACHE_PATH` is set, only when unset, to `MAINSTREAM_MXR_CACHE` or `/tmp/mainstream-ort-mxr`. ORT 1.23.2's MIGraphX EP fails session init if that directory is empty.

Explicit fallback (`ort_fallback_native` or `MAINSTREAM_INFER_FALLBACK_NATIVE=1`) returns `NVINFERSERVER_ORT_EP_FALLBACK_NATIVE` and then the engine may open native MIGraphX. Without that flag the engine fails. It does not keep an ORT CPU session. `nvinferserver_ort_cpu_session_count()` stays 0.

`try_ort_migraphx` in nvinfer only detects a symbol. It must not set a backend string.

## Tests

CPU (`nvinferserver_ort_ep`), no GPU: provider resolve, missing EP symbol, device id observed by a fake EP, explicit fallback vs hard failure, engine does not dlopen ORT on the native default. The fake EP is not a second implementation of the session path; the test calls the shipped functions.

AMD (`nvinferserver_ort_ep_amd`): `HIP_VISIBLE_DEVICES=0`. Runs `tests/models/tiny_add.onnx` (Add of A and B, shape `[1,3,8,8]`) twice through the shipped ORT session. Reference is host `A+B` within abs tol `1e-4`. Proof is finite outputs plus ORT's own log line that nodes were placed on `MIGraphXExecutionProvider` (available-provider list alone is not enough) and `nvinferserver_ort_ep_run_count`. Skip only when ORT or the EP cannot be loaded, unless `MAINSTREAM_REQUIRE_ORT_EP=1`, which fails instead of skipping.

ORT used on this box: AMD wheel `onnxruntime-migraphx` 1.23.2 (ROCm 7.2 index) against ROCm 7.2.4. The plugin dlopens it; it is not linked.
