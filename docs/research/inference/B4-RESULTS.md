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
| tiny_add | 1 | fp32 | 27.748 | 1.458 | 0.072 | 0.075 | 8029 |
| tiny_add | 8 | fp32 | 27.866 | 1.461 | 0.075 | 0.120 | 8030 |
| tiny_add | 1 | fp16 | 32.351 | 1.438 | 0.073 | 0.073 | 8199 |
| tiny_add | 8 | fp16 | 32.923 | 1.491 | 0.075 | 0.083 | 8202 |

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
| Primary detector | YOLOv8n/s ONNX (ultralytics) | RAN (see timings) | /tmp/mainstream-serial/tests/models/yolo11n.onnx |
| Secondary classifier | ResNet-50 ONNX (ONNX model zoo) | RAN (see timings) | /tmp/mainstream-serial/tests/models/resnet50-v2-7.onnx |
| Segmentation | yolov8n-seg ONNX (ultralytics) | RAN (see timings) | /tmp/mainstream-serial/tests/models/yolo11n-seg.onnx |
| PeopleNet-like detector | OMZ person-detection (Apache-2.0) | RAN (see timings) | /tmp/mainstream-serial/tests/models/person-detection-retail-0013.onnx |

### Matrix timings (only rows that ran)

| Model | bs | prec | compile (ms) | .mxr load (ms) | seq median (ms) | stream median (ms) | .mxr bytes |
|---|---:|---|---:|---:|---:|---|---:|
| Primary detector | 1 | fp16 | 61853.704 | 269.304 | 4.390 | 4.067 | 6592710 |
| Primary detector | 8 | fp16 | 112958.337 | 283.288 | 15.644 | 15.600 | 6708313 |
| Secondary classifier | 1 | fp16 | 70718.060 | 190.822 | 2.527 | 2.069 | 53465430 |
| Secondary classifier | 8 | fp16 | 100530.125 | 216.096 | 4.783 | 4.047 | 64758257 |
| Segmentation | 1 | fp16 | 88745.400 | 305.381 | 5.494 | 5.324 | 10511589 |
| Segmentation | 8 | fp16 | NOT RUN | — | — | — | — | MIGraphX rejects the batch-8 override at a fixed batch-1 `Reshape` |
| PeopleNet-like detector | 1 | fp16 | 40594.906 | 386.515 | 5.996 | 5.950 | 6234663 |
| PeopleNet-like detector | 8 | fp16 | NOT RUN | — | — | — | — | MIGraphX rejects the batch-8 override at a fixed batch-1 `Reshape` |

The December 13 RX 7900 XT run reproduced both parse failures with the pinned
ONNX files. YOLO11n segmentation fixes an attention reshape to `[1, 2, 128, 400]`.
The OMZ person detector fixes its box head reshape to `[1, 32640]`. A batch-8
input override keeps those internal constants. In the pipeline check, each model
processed 64 samples in 64 FP16 batch-1 calls under the batch-8 request, with zero
provider failures.

A positive control used the operators and weights from the pinned
`resnet50-v2-7.onnx` with its symbolic `N` dimensions set to 1 in the tensor
annotations. With `batch-size=8` and inferred input dimensions, `nvinfer`
reported eight calls for 64 samples, zero failures, and FP16 program cache
entries keyed to batch eight.

### nvinfer pipeline throughput

RX 7900 XT, ROCm 10.2.0, and GStreamer 1.28.9 on 2026-12-13. Each run processed
300 NV12 frames from each of eight synthetic sources. FPS uses pipeline wall
time with warm FP16 caches. Host monitoring covered all six timed intervals and
recorded zero active CI workers or containers.

| Model | Requested batch 1 (FPS) | Requested batch 8 (FPS) | Execution at requested batch 8 |
|---|---:|---:|---|
| YOLO11n segmentation | 34.9 | 93.5 | Batch-1 chunks, 2,400 calls |
| OMZ person-detection-retail-0013 | 71.0 | 233.6 | Batch-1 chunks, 2,400 calls |
| ResNet-50 with static input annotation | 244.7 | 791.8 | Batch-8 program, 300 calls |

Every run completed 2,400 samples with zero provider failures. Use
`EXPECT_BATCH8=chunks` with `tests/perf/static_batch/measure.sh` to verify the
original segmentation and OMZ exports. The script's default requires a
batch-8 FP16 program when the pipeline requests batch eight.

## Provider API

`provider_create` / `provider_destroy` / `provider_api_version` exercised. A4's injectable `mgx_api` shim is unchanged: `provider_migraphx.c` dlsym names (`migraphx_module_parse_onnx`, …) do not match `migraphx.h` (`migraphx_parse_onnx`, `migraphx_program_compile`, `migraphx_save`, `migraphx_load`). Rewiring that is an A4 bugfix, not this packet. Functional compile/cache/run therefore uses the public C API directly.

## ORT MIGraphX-EP fallback

NOT RUN — no matrix model was compiled (files absent), so no native-path failure to fall back from. ORT-MGX-EP is not wired in this packet.

## Benchmark-spec seed (#8)

Tiny-Add is a compile/cache/run smoke, not a detector baseline. Replace these seeds with matrix numbers when the four ONNX files are on-box. Procedure matches BENCHMARK-SPEC.md §4 (3-run median after 1 warmup) at micro-bench scope — not the 5-minute sustained window.
