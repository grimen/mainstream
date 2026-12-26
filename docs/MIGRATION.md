# Migrating from DeepStream on NVIDIA

This guide moves an existing DeepStream 9.1 application from an NVIDIA GPU to
mainstream on an AMD GPU. The application keeps its element names, properties,
config files, NvDs metadata and `pyds` calls. What changes is the runtime underneath
it, the model format, and anything your own code does with CUDA directly.

`mainstream migrate` does most of the checking for you. This guide explains what it
reports and what you still do by hand.

## In short

1. Your app must target DeepStream **9.1**.
2. Build mainstream once: `just ds-setup`.
3. Run `mainstream migrate path/to/app` and read the report.
4. Replace TensorRT `.engine` files with the ONNX models they came from.
5. Run `mainstream migrate path/to/app --apply` for the safe config rewrites.
6. Fix what the report marks `manual`, run the app with `GST_PLUGIN_PATH` pointing at
   mainstream, and compare its output with the NVIDIA run.

## What maps to what

| On NVIDIA | On mainstream | What you do |
|---|---|---|
| DeepStream plugins in `/opt/nvidia/deepstream/deepstream/lib/gst-plugins` | `build/gst-plugins` | Set `GST_PLUGIN_PATH`. This is the only switch for GStreamer apps |
| `nv*` elements and their properties | Same names and properties | Nothing |
| NvDs metadata, `NvBufSurface`, `memory:NVMM` caps | Same API and caps, over VA-API/DMABUF and HIP | Nothing |
| `pyds` | `src/bindings` | Put it on `PYTHONPATH` |
| Service Maker (C++ and Python) | Built from the forked sources in `src/service-maker` | Rebuild against mainstream |
| TensorRT and `.engine` files | MIGraphX, compiling ONNX | Supply ONNX (see [Models](#3-models)) |
| NVDEC / NVENC | VA-API on VCN, with a software fallback | Nothing |
| CUDA runtime calls (`cudaMalloc`, ...) | `ms_cudart`, implemented with HIP | Link `ms_cudart` |
| Your own CUDA kernels | HIP | Port them with `hipify` |
| NVIDIA tracker libraries | Open trackers behind the same NvMOT ABI | Point `ll-lib-file` at one (see [Trackers](#5-trackers)) |
| `gpu-id` | `gpu-id`, and `HIP_VISIBLE_DEVICES` per process | Nothing |

## 1. Check the DeepStream version

mainstream targets DeepStream 9.1 only. `mainstream migrate` reads the version from
`nvds_version.h`, package metadata, Docker image tags or an existing
`mainstream.toml`:

- 9.1 is supported.
- 9.0 and older are blocked. Upgrade the app to 9.1 on NVIDIA first.
- Newer or unknown versions are `unverified`. Pass `--ds-version 9.1` if you know the
  app is 9.1, or `--allow-unverified` to try at your own risk.

## 2. Build mainstream and check the host

```bash
git clone --recurse-submodules https://github.com/grimen/mainstream.git
cd mainstream
sh scripts/install-just.sh      # if `just` is missing
just ds-setup                   # dependency check, build, first pipeline
mainstream diagnose             # GPU, ROCm, MIGraphX, VA-API, plugins
```

`mainstream diagnose` names every missing piece with a remedy. On a machine without
an AMD GPU it fails only for projects that need real inference.

## 3. Models

TensorRT engines are NVIDIA-only binaries and cannot run here. nvinfer reads your
existing config file; point it at the ONNX model the engine was built from:

```ini
[property]
onnx-file=models/detector.onnx
# model-engine-file=models/detector.onnx_b1_gpu0_fp16.engine   # remove or leave unused
```

MIGraphX compiles the ONNX model at startup. Set `MAINSTREAM_MXR_CACHE` to a directory
to compile each model once and reuse it (the `just` recipes use `build/mxr-cache`).

| Model input | What happens |
|---|---|
| ONNX (`onnx-file`) | Compiled by MIGraphX |
| `.engine` with a matching ONNX next to it | `migrate` reports a safe switch to the ONNX |
| `.engine` only | `manual`: re-export the ONNX from the training framework |
| TAO encrypted (`tlt-encoded-model`) | Not supported: export the TAO model to ONNX |
| INT8 calibration file | Parsed; MIGraphX quantises through its own path |
| `enable-dla` | Ignored with a warning (no DLA hardware) |

Custom bounding-box parsers (`custom-lib-path`, `parse-bbox-func-name`) work when they
are plain C/C++. Rebuild them against the headers in `includes/`. A parser that calls
CUDA must be ported like your other kernels (see [Code](#6-code)). Every nvinfer key and
how it is handled is listed in
[CONFIG-KEY-AUDIT.md](../src/libs/gstelements/nvinfer/CONFIG-KEY-AUDIT.md).

## 4. Configs: run `mainstream migrate`

```bash
mainstream migrate path/to/app                  # read-only report
mainstream migrate path/to/app --apply \
  --sample-root /path/to/samples --ds-version 9.1
```

The report lists every finding with a file, key, explanation and remedy, as one of
`supported`, `safe-rewrite`, `manual`, `missing`, `unsupported` or `unverified`.
`--json` gives the same report as `mainstream.migration.v1`.

`--apply` only makes line-preserving changes to INI configs:

- It replaces the `/opt/nvidia/deepstream/deepstream` prefix with `--sample-root`.
- It renames `config-file` to `config-file-path` where nvinfer expects it.
- It writes `mainstream.toml` so `mainstream run` knows the entry point.

It keeps a `<file>.mainstream.bak` before changing a file and never overwrites one.
YAML configs are checked but not rewritten. Python, C++ and `gst-launch` sources are
never changed.

Things the report flags in `deepstream-app` configs:

| Section | Supported here | Otherwise |
|---|---|---|
| `[source*]` `type` | 2 and 3 (URI), 4 (RTSP) | Convert the input to a URI or RTSP source |
| `[sink*]` `type` | 1 (fake), 2 (EGL), 3 (file), 6 (message broker) | Pick one of these |
| `msg-broker-proto-lib` | mainstream's broker adapters | NVIDIA's protocol libraries are closed: switch adapter |
| `*lib-path` under the NVIDIA prefix | Rebuilt against `includes/` | Rebuild the library or drop it |

## 5. Trackers

`nvtracker` keeps its `ll-lib-file` and `ll-config-file` properties and the NvMOT ABI,
so your tracker configs stay. NVIDIA's tracker library is closed, so point
`ll-lib-file` at one of mainstream's open trackers in `build/libs`:

| Tracker | Library |
|---|---|
| IOU | `libnvds_nvmot_iou.so` |
| NvDCF-compatible | `libnvds_nvdcf.so` |
| DeepSORT | `libnvds_nvmot_deepsort.so` |
| MaskTracker | `libnvds_masktracker.so` |

Track IDs and the exact track lifetimes differ from NVIDIA's closed tracker, so compare
tracking results by behaviour (objects followed, IDs kept across frames), not ID for ID.
Your own tracker library recompiles against the NvMOT headers in `includes/`.

## 6. Code

**GStreamer pipelines and `gst-launch-1.0`.** No change. Set
`GST_PLUGIN_PATH="$PWD/build/gst-plugins"`, and `gst-inspect-1.0 nvstreammux` shows the
DeepStream properties.

**Python apps.** Add mainstream's bindings and plugins to the environment and run the
script unchanged:

```bash
export GST_PLUGIN_PATH="$PWD/build/gst-plugins"
export PYTHONPATH="$PWD/src/bindings:$PYTHONPATH"
python3 deepstream_test_1.py sample.h264
```

CuPy code runs on HIP through the ROCm build of CuPy. NVIDIA's own
`deepstream_python_apps` run unmodified this way (`ctest -R '^python_app_launchers_'`).

**C and C++ apps.** Build against the headers in `includes/` and link mainstream's
libraries instead of NVIDIA's. Calls to the CUDA runtime API (`cudaMalloc`,
`cudaMemcpy`, `cudaGetDeviceProperties`, ...) link
[`ms_cudart`](../src/libs/ms_cudart), which implements them with HIP.

**Your own CUDA kernels.** Port them to HIP. `hipify-perl` or `hipify-clang` converts
most code mechanically; build the result with `hipcc`. Review by hand any code that assumes a
warp of 32 threads (AMD Instinct runs 64-wide wavefronts) and any inline PTX.

**Service Maker.** The C++ and Python APIs come from the forked sources in
`src/service-maker`. Rebuild your Service Maker app against them.

**Savant.** Savant stays the framework; your module YAML and Python are not converted.
Set `model.format: onnx` for each `nvinfer@...` element and run the module as in
[README: Run Savant pipelines](../README.md#run-savant-pipelines). `just savant-setup`
and `just savant-demo` show a full module running unchanged.

## 7. Run and compare

```bash
mainstream run path/to/app
# or without a manifest:
mainstream run path/to/app --config configs/app.txt --ds-version 9.1
```

Then check the result against the NVIDIA run of the same input:

- **Counts and metadata.** Frame counts, objects per frame and classes should match.
  Boxes and confidences can differ slightly, because MIGraphX and TensorRT round
  differently at FP16 and INT8.
- **Accuracy.** `tools/accuracy` measures mAP on a labelled set and gates the drift
  between FP32 and FP16/INT8.
- **Throughput.** `mainstream benchmark <project>` reports end-to-end pipeline FPS;
  `--release` runs the longer measurement.

## 8. Containers

Replace the DeepStream base image with mainstream's ROCm image and pass the AMD
devices through instead of the NVIDIA runtime:

```bash
podman build -f packaging/container/Dockerfile -t mainstream:dev .
podman run --rm --device /dev/kfd --device /dev/dri \
  -e HIP_VISIBLE_DEVICES=0 -e MAINSTREAM_VA_RENDER_DEVICE=128 \
  -v "$PWD:/work" mainstream:dev mainstream run /work/app
```

[PACKAGING.md](PACKAGING.md) covers device access and image layout. No public image is
published yet.

## What does not move

These stay on NVIDIA for now and appear as explicit exceptions in the parity report:

- BEVFusion, V2XFusion and other DS3D lidar fusion (closed custom libraries)
- Savant NanoSAM (needs TensorRT / Torch-TensorRT)
- nvOCDR, TAO's custom CUDA ROI kernel
- Multi-GPU over NVLink, RealSense depth
- Jetson-only features such as DLA

## When something goes wrong

| Symptom | Fix |
|---|---|
| `No such element` for an `nv*` element | `GST_PLUGIN_PATH` does not point at `build/gst-plugins`, or a stale registry remembers a failed load: delete `build/gst-registry.bin` and run again |
| nvinfer fails on startup with an engine file | The config still names a `.engine`; set `onnx-file` |
| Slow first start | MIGraphX is compiling; set `MAINSTREAM_MXR_CACHE` |
| No GPU or VA-API device | `mainstream diagnose`, then [devshell-rocm.md](devshell-rocm.md) |
| Anything else | `mainstream doctor --bundle support.zip` collects redacted reports for an issue |
