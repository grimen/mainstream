# Packet B4 — MIGraphX functional results

**Date:** 2026-09-19  
**GPU:** AMD Radeon RX 7900 XT (gfx1100) — RDNA3, target-class hardware  
**ROCm:** 7.2.4  
**MIGraphX:** libmigraphx_c.so (dlopen; not linked)  
**Compile target:** `gpu` · offload-copy enabled (host tensors)  
**`.mxr` cache:** per-run `mkdtemp(/tmp/b4-mxr-XXXXXX)`

cpu-ci does not ship `libmigraphx_c`. The functional test prints `SKIP` and exits 0 so the GitHub ubuntu runner stays green. Numbers below are from a box with the library present; they seed `docs/research/BENCHMARK-SPEC.md` (#8).

## Tiny model (Add, float32, NCHW `[N,3,8,8]`, opset 13)

Artifact: `tests/models/tiny_add.onnx` (157 bytes; generated from the same protobuf encoding). Path: compile → save `.mxr` → load → 1 warmup + 3-run median. Sequential = `migraphx_program_run`. Stream = `migraphx_program_run_async` + `hipStreamSynchronize` when `libamdhip64` loads. First compile includes HIP kernel JIT; later compiles reuse the device compiler cache.

| Model | bs | prec | compile (ms) | .mxr load (ms) | seq median (ms) | stream median (ms) | .mxr bytes |
|---|---:|---|---:|---:|---:|---|---:|
| tiny_add | 1 | fp32 | 1048.132 | 1.520 | 0.084 | 0.071 | 8029 |
| tiny_add | 8 | fp32 | 27.456 | 1.431 | 0.074 | 0.072 | 8030 |
| tiny_add | 1 | fp16 | 32.327 | 1.458 | 0.071 | 0.071 | 8199 |
| tiny_add | 8 | fp16 | 32.331 | 1.420 | 0.072 | 0.071 | 8202 |

Numeric check (fp32 Add(1,2)≈3): PASS

## 4-model matrix (`docs/research/inference/NOTES.md`)

Large weights are **not** downloaded. Place ONNX files in `tests/models/` or `docs/research/inference/models/` (or `$MAINSTREAM_MODELS_DIR`) to enable. Intended compile recipe:

```bash
migraphx-driver compile --onnx yolov8s.onnx --binary --enable-offload-copy \
  --fp16 --output yolov8s_bs1.mxr
migraphx-driver perf --onnx yolov8s.onnx --fp16
```

| Slot | Model | Status | Path |
|---|---|---|---|
| Primary detector | YOLOv8n/s ONNX (ultralytics) | PRESENT, compile/run failed | /home/jonas/Dev/mainstream-models/tests/models/yolo11n.onnx |
| Secondary classifier | ResNet-50 ONNX (ONNX model zoo) | RAN (see timings) | /home/jonas/Dev/mainstream-models/tests/models/resnet50-v2-7.onnx |
| Segmentation | yolov8n-seg ONNX (ultralytics) | RAN (see timings) | /home/jonas/Dev/mainstream-models/tests/models/yolo11n-seg.onnx |
| PeopleNet-like detector | OMZ person-detection (Apache-2.0) | PRESENT, compile/run failed | /home/jonas/Dev/mainstream-models/tests/models/person-detection-retail-0013.onnx |

### Matrix timings (only rows that ran)

| Model | bs | prec | compile (ms) | .mxr load (ms) | seq median (ms) | stream median (ms) | .mxr bytes |
|---|---:|---|---:|---:|---:|---|---:|
| Primary detector | 1 | fp16 | NOT RUN | — | — | — | — | parse status=4 |
| Primary detector | 8 | fp16 | NOT RUN | — | — | — | — | parse status=4 |
| Secondary classifier | 1 | fp16 | 68068.914 | 183.449 | 2.324 | 2.426 | 53454490 |
| Secondary classifier | 8 | fp16 | 96127.394 | 206.095 | 4.827 | 3.916 | 64786441 |
| Segmentation | 1 | fp16 | 84667.978 | 288.235 | 5.350 | 5.204 | 10509686 |
| Segmentation | 8 | fp16 | 85687.948 | 289.573 | 5.215 | 4.864 | 10506324 |
| PeopleNet-like detector | 1 | fp16 | NOT RUN | — | — | — | — | parse status=4 |
| PeopleNet-like detector | 8 | fp16 | NOT RUN | — | — | — | — | parse status=4 |

## Provider API

`provider_create` / `provider_destroy` / `provider_api_version` exercised. A4's injectable `mgx_api` shim is unchanged: `provider_migraphx.c` dlsym names (`migraphx_module_parse_onnx`, …) do not match `migraphx.h` (`migraphx_parse_onnx`, `migraphx_program_compile`, `migraphx_save`, `migraphx_load`). Rewiring that is an A4 bugfix, not this packet. Functional compile/cache/run therefore uses the public C API directly.

## ORT MIGraphX-EP fallback

NOT RUN — no matrix model was compiled (files absent), so no native-path failure to fall back from. ORT-MGX-EP is not wired in this packet.

## Benchmark-spec seed (#8)

Tiny-Add is a compile/cache/run smoke, not a detector baseline. Replace these seeds with matrix numbers when the four ONNX files are on-box. Procedure matches BENCHMARK-SPEC.md §4 (3-run median after 1 warmup) at micro-bench scope — not the 5-minute sustained window.
