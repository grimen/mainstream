# Inference Prep — MIGraphX / ONNX Runtime / Models (no-GPU research)

**Date:** 2026-09-16

## MIGraphX C API

- `migraphx.h` (v-develop API header) saved here: **251 `migraphx_*` functions**. Object model: `migraphx_program`, `migraphx_module`, `migraphx_arguments`, `migraphx_argument`, `migraphx_shape`, `migraphx_value`, `migraphx_compile_options` (incl. `migraphx_compile_mode_{eager,balanced,max}` — fast-compile vs fast-execution tradeoff, relevant for our compile-per-batch cache).
- Load paths: `migraphx_load` (from `.mxr`), ONNX parse APIs for compile-at-runtime; `.mxr` save for pre-compiled.
- Provider plan: `nvdsinfer_backend.cpp` (open) defines our seam — implement `InferenceProvider` as: parse ONNX → set compile options (offload copy, fp16 flag) → `compile` → save/load `.mxr` keyed by (model-hash, shape, batch, precision) → `run` with `migraphx_arguments` built directly from `NvBufSurface` plane pointers (zero-copy where layout allows).
- Fixed-shape policy: cache key includes batch size; padding path for small terminal batches. Benchmark `compile_mode` options on target HW (spike item).

## ONNX Runtime (MIGraphX EP)

- ROCm EP is **deprecated** (last shipped for ROCm 7.0) — do not build against it.
- Use ORT + **MIGraphX EP**: wheels from AMD repos (`onnxruntime-migraphx` e.g. `1.23.2+rocm7.14.1` from `rocm.frameworks.amd.com`, or plugin `onnxruntime-ep-migraphx` from `stable.repo.amd.com`), pinned per Python version (cp312 verified).
- Known warts (from upstream issues): RPATH/lib discovery quirks in some wheel/PyENV combos — container mitigates; verify `MIGraphXExecutionProvider` listed at import in the CI image build.
- Role: compat fallback for models with ops MIGraphX-native path can't compile; ops fall back to CPU EP within ORT.

## Test-model matrix (v1 validation set)

| Slot | Model | Source | Why |
|---|---|---|---|
| Primary detector | **YOLOv8n/s** ONNX | ultralytics assets (GitHub) | Ubiquitous, open parser exists in fork (`libnvdsinfer_custom_impl_Yolo`) |
| Secondary classifier | ResNet-50 ONNX | ONNX model zoo | Exercises ROI path |
| Segmentation | yolov8n-seg ONNX | ultralytics | Mask metadata path |
| "PeopleNet-like" detector | open-model-zoo person-detection (Intel OMZ, Apache-2.0) | storage.openvinotoolkit.org | Non-YOLO detector + retail-class labels parity with DS samples |

Fetch gitignored weights (URLs + full sha256 in `docs/models-info/README.md`):

```bash
scripts/fetch-models.sh            # yolo11n, yolo11n-seg, resnet50-v2-7, OMZ person-detection
scripts/fetch-models.sh --check    # missing files are OK (cpu-ci)
```

Compile scripts to run on first AMD host (`migraphx-driver` on hardware):

```bash
migraphx-driver compile --onnx yolov8s.onnx --binary --enable-offload-copy \
  --fp16 --output yolov8s_bs1.mxr            # per batch-size variant as needed
migraphx-driver perf --onnx yolov8s.onnx --fp16   # latency/throughput profile
```

## Perf literature conclusion (replaces v0.1 §14 guesses)

No public MIGraphX-vs-TensorRT head-to-head for detection models exists (searched; public MI300X benchmarks are LLM-centric: MI300X ≈ H100 competitive on memory-bound inference; arXiv 2510.27583 measures 85% software efficiency on FP16 GEMM). **Our own Phase 0/2 measurements will be the primary source.** Target to beat: DS-published numbers on T4/A100 for the same models (DS perf guide pages are public and citable for the NVIDIA side).
