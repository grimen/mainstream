<p align="center">
  <img src="docs/brand/logotype.svg" alt="mainstream: DeepStream-compatible video analytics on AMD GPUs" width="520">
</p>

<p align="center">
  <b>Run DeepStream apps on any GPU.*</b><br>
  Real-time video analytics, computer vision and AI inference with the<br>
  NVIDIA DeepStream 9.1 API on open backends: AMD (ROCm) today, Intel next.
</p>

<p align="center">
  <sub>* Today that means AMD, with one card tested regularly: the Radeon RX 7900 XT. Intel is planned. See <a href="#select-your-gpu">Select your GPU</a>.</sub>
</p>

<p align="center">
  <a href="LICENSE"><img alt="License: Apache-2.0" src="https://img.shields.io/badge/license-Apache--2.0-3f7dff"></a>
  <a href="https://github.com/grimen/mainstream/actions/workflows/cpu-ci.yml"><img alt="CPU CI" src="https://github.com/grimen/mainstream/actions/workflows/cpu-ci.yml/badge.svg?branch=main"></a>
  <a href="#parity"><img alt="DeepStream API 9.1 parity" src="https://img.shields.io/badge/DeepStream_API-9.1-a6e000"></a>
  <a href="docs/PACKAGING.md"><img alt="ROCm 7.2" src="https://img.shields.io/badge/ROCm-7.2-ff2e3a"></a>
  <img alt="Status: pre-1.0" src="https://img.shields.io/badge/status-pre--1.0-00d6c4">
</p>

---

**mainstream** runs the NVIDIA DeepStream API without NVIDIA's hardware. Use it to decode,
detect, track and analyse objects across many live camera streams at once on an AMD GPU.
The strategy is a **1:1 mapping of the DeepStream API**, so switching costs no code
rewrite: the same `nv*` GStreamer elements and properties, NvDs metadata,
`NvBufSurface`, nvinfer config files, NvMOT trackers and `pyds` Python bindings, with
the same names and behaviour. Only the NVIDIA-only parts underneath are replaced with
open ones:

| DeepStream on NVIDIA | mainstream on AMD |
|---|---|
| CUDA memory (`NvBufSurface`) | the same `NvBufSurface` API over **VA-API / DMABUF**, mapped zero-copy into **HIP** |
| CUDA kernels | **HIP** kernels (convert, scale, OSD, ROI crop) |
| TensorRT | **MIGraphX**, loading the ONNX model named in your nvinfer config |
| NVDEC / NVENC | **VA-API** decode and encode (VCN), with a software fallback |
| closed tracker libraries | open IOU, DeepSORT, NvDCF and MaskTracker behind the NvMOT ABI |

Your pipeline, your configs and your Python probes stay the same. You change the
plugin path, not your application.

> [!IMPORTANT]
> mainstream is **pre-1.0**. DeepStream and Savant examples pass on an AMD
> Radeon RX 7900 XT **eGPU** (OCuLink PCIe 4.0 ×4 on a Minisforum UM890 Pro),
> sustained 300-second YOLOv8s FP16 medians reach **686–1,036 FPS**
> ([docs/perf/](docs/perf/amd-provider-pipeline-parity.md)), **120/122 (98.4%)**
> DeepStream 9.1 features and **149/150 (99.3%)** examples/apps are mapped to
> tests, and full-suite line coverage is locked at **99.95%** GPU (**100%** of
> reachable lines across 68 modules). It has not yet been stress-tested at 100+
> streams or benchmarked against same-class NVIDIA hardware. See
> [What works today](#what-works-today).

## Contents

- [Why mainstream](#why-mainstream)
- [What works today](#what-works-today)
- [Parity](#parity)
- [Select your GPU](#select-your-gpu)
- [How it works](#how-it-works)
- [Quickstart](#quickstart)
- [Container image](#container-image-amd)
- [Run DeepStream apps (vanilla)](#run-deepstream-apps-vanilla)
- [Run Savant pipelines](#run-savant-pipelines)
- [Porting notes](#porting-notes)
- [Roadmap](#roadmap)
- [FAQ](#faq)
- [Repository map](#repository-map)
- [Contributing](#contributing)
- [License and trademarks](#license-and-trademarks)

## Why mainstream

**The problem.** DeepStream is the most complete toolkit for real-time video
analytics: batching, multi-stream muxing, inference, tracking, on-screen display,
message brokers and Python bindings in one GStreamer stack. It runs only on NVIDIA
GPUs. Teams that build on it cannot use AMD or Intel hardware, even when that hardware
is cheaper, already installed, or the only option available. Moving to another stack
means rewriting every pipeline, every config and every metadata probe.

**The opening.** In July 2026 NVIDIA published the DeepStream 9.1 sources under
Apache-2.0. The parts that are hard to copy (muxer batching rules, metadata lifetimes,
nvinfer config parsing, element properties) became readable source. Only the runtime
binaries stayed closed.

**The approach.** mainstream maps the DeepStream API 1:1 instead of inventing a new
one, because a new API would mean a rewrite for every existing app. It forks those
Apache-2.0 sources (tag `v9.1.0`) and keeps every public header, element name, property,
config key and Python binding exactly as published. It replaces only the layers that
need NVIDIA hardware. This
is not a clean-room clone that guesses at behaviour, and it is not a CUDA translation
layer. DeepStream's closed components sit below the CUDA API, so translation layers
cannot reach them.

**The goal.** A DeepStream application, written once, runs unmodified on the GPU you
have. "Unmodified" is checked by tests: an example counts as passing only when the
upstream source tree is untouched and its own output is verified. An EOS without that
output is a failure.

### Why it is worth your time

- **Keep your code.** The same element names, properties, metadata structs and nvinfer
  keys. Apps that pass today run from NVIDIA's own source trees.
- **Keep your skills.** DeepStream documentation, forum answers and samples still apply.
- **Open from top to bottom.** No EULA binaries are linked. Each backend is open source
  (ROCm, Mesa, libva, MIGraphX, GStreamer).
- **Zero-copy GPU video.** Decoded VA surfaces are imported into HIP once and reused,
  without a host round trip. The interop spike measured 1.5 ms per 1080p frame on the
  RX 7900 XT.
- **Built to add vendors.** Memory goes through VA-API, which AMD and Intel share.
  Compute and inference sit behind provider interfaces, so Intel is a new backend and
  not a rewrite.

## What works today

Measured on an AMD Radeon RX 7900 XT **eGPU** (OCuLink PCIe 4.0 ×4 on a Minisforum UM890 Pro, gfx1100) with ROCm 7.2. Feature-by-feature
results come from the test suite, not from this page: see [Parity](#parity).

| Area | State |
|---|---|
| **DeepStream feature parity** | **120/122 (98.4%)** DeepStream 9.1 documented features and **149/150 (99.3%)** upstream apps (33/33 SDK, Service Maker, reference, Python, TAO, `yolo_deepstream`, 42/43 Savant) mapped to CTests. `just parity` reports live pass/fail/not-proven/no-test verdicts ([Parity](#parity)) |
| **Savant** | 42/43 in-scope samples mapped to acceptance tests, including local KVS and fake-camera GigE ([how to run](tests/apps/savant_compat/README.md)); `nanosam` remains explicitly unsupported (`torch2trt`). One-command flagship demo: `just savant-setup && just savant-demo` ([Savant](#run-savant-pipelines)) |
| **Core elements** | `nvv4l2decoder`, `nvstreammux`/`nvstreamdemux`, `nvinfer` (primary, secondary, ROI, live on-the-fly `model-engine-file` reload + `"model-updated"` signal), `nvtracker`, `nvvideoconvert`, `nvdsosd`, `nvmultistreamtiler`, `nvdsanalytics`, `nvdspreprocess`, `nvmsgconv`/`nvmsgbroker`, `nvv4l2h264enc`/`h265enc` |
| **Python & Service Maker** | `pyds` bindings, Service Maker (C++, Python Flow/Pipeline API, and plugin modules), CuPy on HIP |
| **AMD companion tooling** | Clean-room portable tools for [AutoMagicCalib](tools/amc_amd/README.md) (`calibration.json` DLT+RQ), [Inference Builder & MCP server](tools/inference_builder_amd/README.md) (JSON-RPC 2.0 stdio), [Accuracy eval](tools/accuracy/README.md) (KITTI mAP & quantization drift), [PipeTuner](tools/pipetuner/README.md) (multi-objective search & Pareto frontier), and bundled coding-agent skills (`skills/`) |
| **Performance & diagnostics** | Sustained 300-second RX 7900 XT eGPU YOLOv8s FP16 medians: 686 FPS (N1/B1), 1,011 FPS (N4/B4), 1,036 FPS (N8/B8), 1,026 FPS (N16/infer4) ([perf report](docs/perf/amd-provider-pipeline-parity.md)), CPU interface regression harness ([interface-regression](docs/perf/interface-regression.md)), opt-in function span tracing ([tracing](docs/dev-function-tracing.md)), and `mainstream benchmark` ([CLI](docs/CLI.md)) |
| **Test coverage** | Per-area line coverage ratchets across all 68 areas: **99.95%** on RX 7900 XT eGPU (66/68 areas at 100.00%, remaining 2 at 100% reachable; [`baseline-gpu.json`](tests/coverage/baseline-gpu.json)) and **97.33%** in the CPU container (43/68 areas at 100.00%; [`baseline.json`](tests/coverage/baseline.json)). See [coverage guide](tools/coverage/README.md) |
| **Packaging** | AMD/ROCm runtime Dockerfile, standalone Linux CLI archive, local `pyds` wheel, container CI, and draft-first release-please automation ([packaging](docs/PACKAGING.md)) |

## Parity

Parity means behaving like NVIDIA DeepStream 9.1, and the test suite is the only
judge. Nothing in this repository records a pass or fail by hand.

- **What counts as a feature:** every page (and separately documented feature) of the
  [DeepStream 9.1 documentation](https://archive.docs.nvidia.com/metropolis/deepstream/9.1/text/DS_Overview.html),
  and every app directory in the pinned upstream DeepStream app trees: the SDK sample
  apps, Service Maker apps, reference apps, `deepstream_python_apps`, TAO apps,
  `yolo_deepstream`, and the [Savant](https://github.com/insight-platform/Savant) samples.
- **The map:** [`tests/parity/features.tsv`](tests/parity/features.tsv) maps each one to
  the CTest names that prove it. The `parity_map` test fails if a doc page or upstream app
  has no row, or if a pattern matches no test.
- **The report:** `just parity` runs the suite and writes `build/parity.md` (and
  `build/parity.json` for the website). Each feature is **pass** (every mapped test ran
  and passed), **fail**, **not proven** (a mapped test skipped or did not run) or
  **no test**. The header names the commit, GPU and ROCm version. A report is valid
  only for that commit and machine.

```bash
just parity
```

## Select your GPU

```text
╔════════════════════════════════════════════════════════════╗
║ VER PRE-1.0       BASE DEEPSTREAM 9.1       LIC APACHE-2.0 ║
║                                                            ║
║    █▄ ▄█ ▄▀▀▄ ▀█▀ █▄ █ ▄▀▀▀ ▀▀█▀▀ █▀▀▄ █▀▀▀ ▄▀▀▄ █▄ ▄█     ║
║    █ ▀ █ █▀▀█  █  █ ▀█  ▀▀▄   █   █▀█  █▀▀  █▀▀█ █ ▀ █     ║
║    ▀   ▀ ▀  ▀ ▀▀▀ ▀  ▀ ▀▀▀    ▀   ▀  ▀ ▀▀▀▀ ▀  ▀ ▀   ▀     ║
║    [██████████████████████████████████···············]     ║
║                                                            ║
║             DEEPSTREAM: CROSS-PLATFORM EDITION             ║
║                                                            ║
║                     SELECT  YOUR  GPU                      ║
║                                                            ║
║        ▶ AMD      REBEL   va-api · hip · migraphx          ║
║          NVIDIA   CLASSIC cuda · nvdec · tensorrt          ║
║          INTEL    SOON                                     ║
║                                                            ║
║                    ★  INSERT ANY GPU  ★                    ║
╚════════════════════════════════════════════════════════════╝
```

| Vendor | Stack | State |
|---|---|---|
| **AMD Radeon RDNA3** (RX 7900 XT/XTX, gfx1100) | VA-API · HIP · MIGraphX | **Supported.** The development and test GPU |
| AMD Radeon RDNA4 (RX 9070/9060, gfx1201/gfx1200) | VA-API · HIP · MIGraphX | Expected to work through the VA-API path. Not validated |
| AMD Instinct (MI210/MI250, MI300X, MI350) | VA-API · HIP · MIGraphX | Primary data-centre target. Not validated yet; VCN encode on CDNA is unconfirmed, so a software encoder is the fallback |
| AMD integrated (Radeon 780M, gfx1103) | VA-API · HIP · MIGraphX | **Pipeline passes** on the dev box's iGPU (Minisforum UM890 Pro): VA decode, HIP and MIGraphX inference all run on the 780M, with no ROCm override. Slower than the RX 7900 XT (8.8 ms vs 1.5 ms VA→HIP import per 1080p frame) and not in the regular test runs |
| **Intel** Arc / Xe / Data Center GPU | VA-API · Level Zero/SYCL · OpenVINO | **Planned**, see [Roadmap](#roadmap). The VA-API memory layer already applies |
| **NVIDIA** | CUDA · NVDEC · TensorRT | Use NVIDIA DeepStream itself. Your app runs there unchanged. mainstream has no NVIDIA backend |

## How it works

```text
            your DeepStream app (C / C++ / Python / Service Maker / Savant)
                                     │
   ┌─────────────────────────────────▼─────────────────────────────────┐
   │  DeepStream 9.1 API, unchanged                                     │
   │  nv* GStreamer elements · NvDs metadata · NvBufSurface · nvinfer   │
   │  configs · NvMOT · pyds                    (forked Apache-2.0 code) │
   └───────┬──────────────────┬──────────────────┬──────────────────┬──┘
           │ memory           │ compute          │ inference        │ codecs
   ┌───────▼───────┐  ┌───────▼───────┐  ┌───────▼───────┐  ┌───────▼───────┐
   │ VA-API/DMABUF │  │ HIP           │  │ MIGraphX      │  │ VA-API (VCN)  │
   │ zero-copy HIP │  │ (SYCL / Level │  │ (OpenVINO for │  │ + software    │
   │ import        │  │  Zero: Intel) │  │  Intel)       │  │   fallback    │
   └───────────────┘  └───────────────┘  └───────────────┘  └───────────────┘
              ROCm · Mesa · libva · GStreamer   (all open source)
```

Three rules keep it honest:

1. **The API is frozen.** NVIDIA's public headers in [`includes/`](includes) are never
   edited. The two new seams ([`nvbufsurface_va.h`, `provider.h`](docs/SPEC.md#2-architecture))
   were frozen before any backend was written.
2. **No closed code.** Nothing from NVIDIA's EULA binaries is linked, copied or derived.
   NVIDIA's own DeepStream is only run as a black-box performance reference on NVIDIA
   hardware ([AGENTS.md](AGENTS.md), rule 6).
   A boundary guard ([`tools/check-link-edges.py`](tools/check-link-edges.py), `just boundary`)
   rejects any link to the [closed set](docs/audit/CLOSED-SET.md), and the [linker oracle](abi) checks exported symbols against ABI goldens.
3. **Tests come from the contract.** Each test is written from the DeepStream header,
   docs or upstream app output, never copied from our own implementation.

## Quickstart

Two one-command demos show the whole stack on an AMD GPU. Each has a setup step and a run step.
They use [`just`](https://just.systems/). If you do not have it, `sh scripts/install-just.sh`
installs the pinned, checksum-verified release into `~/.local/bin` without sudo. If `just`
is still not found afterwards, run `export PATH="$HOME/.local/bin:$PATH"`.


| Demo | Setup (once) | Run | What you get |
|---|---|---|---|
| DeepStream | `just ds-setup` | `just ds-demo` | YOLO11n on MIGraphX on 12 frames of one street photo (detection only), H.264 output (about 3 s once the model is compiled) |
| Savant | `just savant-setup` | `just savant-demo` | An unmodified Savant module on a 5-minute road-traffic clip: YOLO11n detection, IOU tracking, Savant's own drawing, H.264 output ([tools/savant_demo](tools/savant_demo/README.md)) |

The two are not the same size. The DeepStream demo is detection only, on 12 frames of one
still street photo. The Savant demo tracks objects through a 306 s traffic clip. Measured on
the RX 7900 XT: a clean `ds-setup` takes about 2.5 minutes, and the Savant demo runs all
9,184 frames at about 35–43 FPS (Debug or Release build). `ds-setup` installs host packages only when
the dependency check fails. Without a GPU, the DeepStream demo falls back to a labelled
CPU video demo with no inference; that one needs no ROCm either.

The `just` recipes wrap the user CLI, which you can also call directly:

```bash
./mainstream setup --install-deps  # explicit host dependency installation
./mainstream quickstart            # guided create → build → assets → run
```

For a non-interactive first run, use `./mainstream quickstart --yes`. Or choose a project
explicitly:

```bash
./mainstream create detector --template detect
./mainstream run detector
./mainstream diagnose detector
./mainstream benchmark detector
```

For an existing DeepStream or Savant project, start with a read-only framework/version report
and opt into conservative changes only after reviewing it. Mainstream targets DeepStream 9.1;
older versions are blocked, while unknown or newer versions require an explicit override:

```bash
./mainstream migrate /path/to/project
./mainstream migrate /path/to/project --apply --sample-root /path/to/samples --ds-version 9.1
./mainstream run /path/to/project
```

Savant applications remain Savant applications. The CLI detects their schema and writes an
adoption manifest, but does not yet automate execution; it prints the unchanged Savant launch
command and compatibility findings instead of treating Savant YAML as deepstream-app input.

Releases provide a standalone Linux x86-64 CLI archive—no pip or Python installation
is needed. From a source checkout, run `./mainstream` directly. See
[docs/CLI.md](docs/CLI.md) for installation, templates, migration limits, support bundles,
JSON output, and quick-versus-release benchmarks. The manual developer workflow below remains available.

### 0. What you need

| | Requirement |
|---|---|
| OS | x86-64 Linux with `apt` or `pacman` (the dependency script supports both) |
| GPU | An AMD Radeon RX 7900 series card for the full stack. The CPU demo needs neither a GPU nor ROCm. The test suite builds against ROCm, but its CPU tests run without a GPU |
| Drivers | ROCm 7.2 in `/opt/rocm` (HIP, MIGraphX), Mesa with the `radeonsi` VA-API driver, libva ≥ 1.24 |
| Tools | `git`, `cmake`, a C/C++ compiler, Python 3, GStreamer with `gst-plugins-bad` (`va`) and `gst-libav` |

Check that the GPU is visible:

```bash
rocminfo | grep -m1 gfx
```

```bash
vainfo --display drm --device /dev/dri/renderD128
```

`rocminfo` should print your GPU's `gfx` name (for example `gfx1100`). `vainfo` should
list `VAProfileH264*` entries. If either fails, fix the driver first. The bring-up
problems we hit are in [docs/devshell-rocm.md](docs/devshell-rocm.md).

### 1. Clone

```bash
git clone --recurse-submodules https://github.com/grimen/mainstream.git
```

```bash
cd mainstream
```

The submodules under [`examples/`](examples) hold pinned upstream sample
repositories (`examples/nvidia/` and `examples/savant`). `just build` and `just test`
need them, because the test tree compiles against them. `just ds-setup` and
`just ds-demo` do not, and `just savant-setup` fetches the ones it uses.

### 2. Install the build dependencies

```bash
sudo sh scripts/install-cpu-deps.sh
```

`install-cpu-deps.sh` installs [`just`](https://github.com/casey/just), host GStreamer,
`gst-libav` and Python packages with your distribution's package manager. Prefer Nix?
`sh scripts/bootstrap-dev.sh` installs `just` and the Nix dev shell instead. ROCm itself always comes from the
host's `/opt/rocm`.

### 3. Build and test

```bash
just test
```

This configures CMake in `build/`, compiles every library and GStreamer plugin, and
runs the CTest suite. When `/dev/kfd` exists the tests run one at a time, because two
HIP processes on one consumer GPU can fault each other. The full local gate (lint, ABI
oracle, boundary guard, bindings) is `just gates`.

### 4. Point GStreamer at mainstream

```bash
export GST_PLUGIN_PATH="$PWD/build/gst-plugins"
```

```bash
gst-inspect-1.0 nvstreammux
```

`gst-inspect-1.0` should describe `nvstreammux` with its DeepStream properties
(`batch-size`, `batched-push-timeout`, `width`, `height` and so on). This plugin path
is the only switch between NVIDIA DeepStream and mainstream.

### 5. Run a first pipeline

Decode an H.264 clip on the GPU, batch it, draw the OSD, and encode it again:

```bash
gst-launch-1.0 filesrc location=tests/fixtures/triton_ensemble/sample_1080p_h264.mp4 ! qtdemux ! h264parse ! nvv4l2decoder ! m.sink_0 nvstreammux name=m batch-size=1 width=1280 height=720 ! nvvideoconvert ! nvdsosd ! nvvideoconvert ! nvv4l2h264enc ! h264parse ! mp4mux ! filesink location=out.mp4
```

The output `out.mp4` is the clip scaled to 720p. To add detection, insert
`nvinfer config-file-path=<your config>` after the muxer, exactly as on NVIDIA.

### 6. Run a stock DeepStream Python app

```bash
sh skills/deepstream-python-apps/scripts/setup-python.sh
```

```bash
cmake -B build -S src -DPython3_EXECUTABLE="$PWD/.venv/bin/python" && cmake --build build
```

```bash
ctest --test-dir build --output-on-failure -j1 -R '^python_app_launchers_'
```

This runs NVIDIA's `deepstream_python_apps` from the pinned submodule, without
changes, and checks each app's own printed output (frame, object, vehicle and person
counts). [tests/apps/python_app_launchers/README.md](tests/apps/python_app_launchers/README.md)
shows how to run one app at a time.

## Container image (AMD)

Build the ROCm 7.2 runtime image without NVIDIA SDK artifacts:

```bash
podman build -f packaging/container/Dockerfile -t mainstream:dev .
SMOKE_GPU=1 packaging/container/smoke.sh mainstream:dev
```

Use the CLI through the same image, with no host Python installation:

```bash
podman run --rm -v "$PWD:/work" mainstream:dev mainstream --help
```

The image sets `MAINSTREAM_ROOT=/opt/mainstream`, so the CLI discovers the installed
runtime automatically. The smoke test checks plugin discovery, CLI project creation,
`pyds` and Service Maker imports, and an eight-frame GPU conversion pipeline. See
[docs/PACKAGING.md](docs/PACKAGING.md) for
device access, image layout, and the draft-first release-please flow. No public
Mainstream image is published yet.

## Run DeepStream apps (vanilla)

"Vanilla" means your existing DeepStream app with no framework on top.

**GStreamer pipelines and `gst-launch-1.0`.** Set `GST_PLUGIN_PATH` to
`build/gst-plugins`. Element names and properties are DeepStream 9.1's.

**C and C++ apps.** Build against the headers in [`includes/`](includes) and link
mainstream's libraries instead of NVIDIA's. Apps that call the CUDA
runtime directly (`cudaMalloc`, `cudaGetDeviceProperties`, ...) link
[`ms_cudart`](src/libs/ms_cudart), which implements those calls with HIP.
CUDA *kernels* you wrote yourself must be ported to HIP; `hipify` does most of it.

**Python apps.** mainstream provides `pyds` in [`src/bindings`](src/bindings). Put it
on `PYTHONPATH`, set `GST_PLUGIN_PATH`, and run the script with `python3`. CuPy code
runs on HIP through the ROCm build of CuPy.

**`deepstream-app` configs.** The stock `deepstream-app` config format works.
`yolo_deepstream` runs from its own unmodified config file.

**Service Maker.** The C++ and Python Service Maker APIs are built from the forked
sources in [`src/service-maker`](src/service-maker).

**Models.** nvinfer reads your existing config file. Point `onnx-file` (or
`model-engine-file`) at an ONNX model and MIGraphX compiles it. Set
`MAINSTREAM_MXR_CACHE` to a directory to cache compiled models between runs. Custom
bounding-box parser libraries (`custom-lib-path`, `parse-bbox-func-name`) work when
they are plain C/C++, as with the YOLOv4 parser.

## Run Savant pipelines

[Savant](https://github.com/insight-platform/Savant) is a Python framework built on
DeepStream. It uses `nvstreammux`, `nvinfer`, `nvtracker`, `nvvideoconvert`, the
encoders and `pyds`, which mainstream provides. Acceptance uses the pinned
[`mainstream/amd` Savant fork](tests/apps/savant_compat/README.md); its framework compatibility
fixes are explicit, and the harness uses no per-test CUDA/TensorRT stand-ins or
process hooks.

The quickest way in is the flagship demo. `just savant-setup` prepares everything in one
command: the Savant checkout, a virtualenv with savant-rs and the ROCm CuPy/OpenCV wheels
(no PyTorch or CUDA wheels), the hash-pinned model and clip, and the build. `just savant-demo`
then detects, tracks and draws people and vehicles with an unmodified Savant module and
writes `build/savant_demo/road-traffic/road_traffic/video.mov`
([`tools/savant_demo`](tools/savant_demo/README.md)):

```bash
just savant-setup   # once
just savant-demo
```

To run your own module the same way, instead of using Savant's NVIDIA Docker images:

1. Run `just savant-setup`.
2. In your module YAML, set `model.format: onnx` for each `nvinfer@...` element.
3. Set the search paths and run the module with the virtualenv's Python (`.venv`, or
   `$SAVANT_VENV`); the system Python lacks Savant's packages. Mainstream's plugins come
   first on `GST_PLUGIN_PATH`. On `PYTHONPATH` the virtualenv comes first, then mainstream:
   otherwise the `src/bindings/cupy` shim replaces the real CuPy wheel.

   ```bash
   S=examples/savant
   export GST_PLUGIN_PATH="$PWD/build/gst-plugins:$S/gst_plugins:$S/adapters/gst/gst_plugins:$PWD/.venv/gst-python"
   export PYTHONPATH="$(.venv/bin/python -c 'import sysconfig; print(sysconfig.get_path("purelib"))'):$PWD/src/bindings:$PWD/build/savant:$S:$S/gst_plugins/python:$S/adapters/gst/gst_plugins/python"
   export LD_LIBRARY_PATH="$PWD/build/libs:$PWD/build/savant:$(.venv/bin/python -c 'import savant_rs, pathlib; print(pathlib.Path(savant_rs.__path__[0]).parent / "savant_rs.libs")'):/opt/rocm/lib"
   export GST_REGISTRY="$PWD/build/gst-registry-savant.bin"   # see below
   export MAINSTREAM_MXR_CACHE="$PWD/build/mxr-cache"         # compile each model once
   .venv/bin/python -m savant.entrypoint path/to/module.yml
   ```

   A separate registry file keeps a failed start from affecting the `just` recipes or
   `~/.cache`. GStreamer remembers plugins that failed to load. If a corrected command then
   reports `No such element: savant_rs_add_frames`, delete that registry file and run again.

   `.venv/gst-python` exists only where `setup.sh` had no root to install `gst-python`
   (Arch). `environment()` in [`tools/savant_demo/demo.py`](tools/savant_demo/demo.py)
   is the reference for these variables, plus the model cache and ZeroMQ endpoints; copy
   it for your own launcher.

[`tests/savant_parity/test_two_run.py`](tests/savant_parity/test_two_run.py) is a
complete working launcher. It writes a YOLO11n detector module, sets every
environment variable, runs it twice, and compares the object output. Run it with
`SAVANT_PARITY=1`. Its docstring lists the inputs. Set `SAVANT_TRACKER=1` to add
`nvtracker` with the open IOU tracker.

Each cataloged sample has its own acceptance test (`savant_compat_<sample>`).
NanoSAM is marked unsupported because its canonical mask decoder requires
TensorRT/Torch-TensorRT. See the [run commands](tests/apps/savant_compat/README.md).

## Porting notes

The step-by-step version is the [migration guide](docs/MIGRATION.md). In short, what
changes when you move a DeepStream app from NVIDIA to mainstream:

| Topic | What to do |
|---|---|
| Plugin path | Set `GST_PLUGIN_PATH` to mainstream's `build/gst-plugins` |
| TensorRT `.engine` files | Supply the ONNX model instead. Engines are NVIDIA-only binaries |
| TAO encrypted models (`tlt-encoded-model`) | Not supported. Export to ONNX |
| INT8 calibration files | Parsed, but MIGraphX quantises through its own path |
| DLA (`enable-dla`) | Ignored with a warning. Jetson DLA hardware does not exist here |
| Your own CUDA kernels | Port to HIP (`hipify-perl` / `hipify-clang`) |
| `memory:NVMM` caps | Unchanged. mainstream uses the same caps feature |
| GPU selection | `gpu-id` works. `HIP_VISIBLE_DEVICES` selects the device per process |

The full list of nvinfer keys and how each is handled is in
[CONFIG-KEY-AUDIT.md](src/libs/gstelements/nvinfer/CONFIG-KEY-AUDIT.md).

## Roadmap

```text
 [██████████████████████████████████████████········]  phase 5 of 6
```

| Phase | State | Outcome |
|---|---|---|
| **0 — De-risk and audit** | ✅ done | EULA boundary audit, specification, frozen seam headers, CI skeleton |
| **1 — Portable core** | ✅ done | NvDs metadata, `NvBufSurface` over VA-API, NvMOT trackers, `pyds`, MIGraphX provider, ABI goldens |
| **2 — First end-to-end** | ✅ done | Decode → mux → nvinfer → OSD → encode on the RX 7900 XT |
| **3 — Parity** | ✅ mapped | 120/122 (98.4%) DeepStream 9.1 features and 149/150 (99.3%) upstream apps mapped to CTests; `just parity` measures live verdicts |
| **4 — I/O and Savant** | ✅ supported inventory done | Encode and message brokers done; Savant samples are parity rows with acceptance tests, with NanoSAM explicitly unsupported |
| **5 — Hardening and 1.0** | 🟡 in progress | Container, standalone CLI, `pyds` wheel, release automation, sustained RX 7900 XT profiling, and CPU/GPU coverage ratchets built. 100+ stream stress tests, Instinct/RDNA4 validation, same-class NVIDIA benchmarks, and the first public release remain |
| **6 — Intel** | ⏳ after 1.0 | A second backend: OpenVINO inference, Level Zero/SYCL compute, Intel GPU validation |

### Done

- [x] Fork of DeepStream 9.1 (upstream tag `v9.1.0`), API unchanged
- [x] `NvBufSurface` on VA-API/DMABUF with zero-copy HIP import
- [x] HIP kernels for convert, scale, OSD and ROI crop
- [x] `nvinfer` on MIGraphX: primary, secondary, ROI, DBScan/NMS clustering, tensor metadata, and on-the-fly `model-engine-file` live reload (`"model-updated"` signal)
- [x] Clean-room AMD companion tooling: [AutoMagicCalib](tools/amc_amd/README.md), [Inference Builder & MCP](tools/inference_builder_amd/README.md), [KITTI accuracy eval](tools/accuracy/README.md), [PipeTuner](tools/pipetuner/README.md), and coding-agent skill tests
- [x] `nvtracker` with IOU, DeepSORT, NvDCF and MaskTracker
- [x] VA-API decode and H.264/H.265 encode
- [x] `nvmsgconv` / `nvmsgbroker` with JSON payloads, file and memory sinks, and optional Kafka and Redis
- [x] `pyds` bindings, Service Maker, CuPy on HIP, `ms_cudart` CUDA-runtime shim
- [x] Acceptance tests for every upstream DeepStream app tree (SDK, reference, Python, Service Maker, TAO, yolo_deepstream) and the Savant samples
- [x] User CLI (`./mainstream`) for quickstart, migration, diagnosis and benchmarks
- [x] AMD/ROCm container image, standalone Linux CLI archive, local `pyds` wheel and draft-first release automation
- [x] Sustained RX 7900 XT YOLOv8s throughput/latency harness ([docs/perf/](docs/perf/amd-provider-pipeline-parity.md)), CPU interface regression gate, and opt-in function span tracing ([docs/dev-function-tracing.md](docs/dev-function-tracing.md))
- [x] One-command Savant setup and flagship demo (`just savant-setup`, `just savant-demo`; 9,184 frames detected, tracked and drawn on RX 7900 XT, [tools/savant_demo](tools/savant_demo/README.md))
- [x] Per-area line coverage ratchets locked across all 68 areas: 99.95% on RX 7900 XT GPU and 97.33% on CPU ([tools/coverage/README.md](tools/coverage/README.md))
- [x] [Migration guide](docs/MIGRATION.md) from DeepStream on NVIDIA, built on `mainstream migrate`

### Now

- [ ] Savant HEVC encode stability on VCN ([#13](https://github.com/grimen/mainstream/issues/13))

Not planned for now: BEVFusion/V2XFusion and other DS3D lidar fusion, NanoSAM, nvOCDR, TAO's custom CUDA ROI kernel, multi-GPU NVLink and RealSense depth. They stay listed as explicit exceptions in the parity report.

### Next (phase 5, toward 1.0)

- [ ] Hardening: 100+ stream stress tests, leak hunting, ROCm version matrix
- [ ] **AMD Instinct validation** on MI210/MI300X: VCN encode matrix, AV1, multi-GPU
- [ ] RDNA4 (RX 9070/9060) validation
- [ ] Published benchmarks (streams per GPU, latency) against DeepStream on comparable NVIDIA cards
- [ ] Publish public packages and container image to GHCR (publishing a [release](https://github.com/grimen/mainstream/releases) builds and uploads the image and the CLI)
- [ ] 1.0 release

### Later (phase 6 and beyond)

- [ ] **Intel GPU support**: an OpenVINO inference provider, a Level Zero/SYCL
      compute path for the HIP kernels, and validation on Intel Arc and Data Center
      GPUs. This is a full second backend, not a port
- [ ] TensorRT pass-through on NVIDIA as an optional backend, so one build targets all three vendors

## FAQ

<details>
<summary><b>Is this affiliated with NVIDIA?</b></summary>

No. mainstream is an independent project. It forks the DeepStream sources that NVIDIA
published under Apache-2.0 and keeps NVIDIA's copyright notices. API compatibility is
an engineering goal, not a partnership.
</details>

<details>
<summary><b>Is it legal to reimplement DeepStream?</b></summary>

The forked code is Apache-2.0, which allows this. NVIDIA's closed runtime binaries are
never linked, copied or used as a reference; an automated boundary guard checks for
links to them. The audit is in [docs/audit/](docs/audit). We are not lawyers, and this is not
legal advice.
</details>

<details>
<summary><b>Do I have to change my code?</b></summary>

For apps that use the DeepStream API, usually not. You change the plugin path and
supply ONNX models instead of TensorRT engines. You port your own CUDA kernels to HIP,
if you have any. See [Porting notes](#porting-notes).
</details>

<details>
<summary><b>Why not ZLUDA, SCALE or another CUDA translation layer?</b></summary>

They translate the CUDA API. DeepStream's hard parts (TensorRT, NVDEC/NVENC, the closed
runtime libraries) are not CUDA API calls, so translation cannot run them. mainstream
replaces those layers with native open backends instead.
</details>

<details>
<summary><b>Why not Intel DL Streamer or another framework?</b></summary>

They are good frameworks with their own APIs. mainstream exists for teams that already
have DeepStream code and want to keep it. Moving to another framework means a rewrite.
</details>

<details>
<summary><b>Does it run on NVIDIA GPUs?</b></summary>

Use NVIDIA DeepStream on NVIDIA GPUs. Because mainstream keeps the same API, the same
app runs on both. A TensorRT pass-through backend is a later roadmap item.
</details>

<details>
<summary><b>How fast is it?</b></summary>

Sustained 300-second RX 7900 XT (gfx1100) YOLOv8s FP16 full-pipeline measurements
(decode → convert → mux → nvinfer → postprocess → msgconv, 100% decode-to-infer
zero-copy) are recorded in
[docs/perf/amd-provider-pipeline-parity.md](docs/perf/amd-provider-pipeline-parity.md):
medians of **686 FPS** (N1/B1), **1,011 FPS** (N4/B4), **1,036 FPS** (N8/B8), and
**1,026 FPS** (N16/infer4). Earlier micro-benchmarks measured VA→HIP zero-copy
import at ~1.5 ms per 1080p frame. Formal same-class NVIDIA GPU comparison
benchmarks and Instinct/RDNA4 numbers remain a "Next" roadmap item; a CPU
interface latency and memory regression harness against NVIDIA DeepStream 9.1
also lives in [docs/perf/interface-regression.md](docs/perf/interface-regression.md).
</details>

<details>
<summary><b>Which AMD GPUs work?</b></summary>

The RX 7900 XT (RDNA3, gfx1100) is the tested card. Other RDNA3 cards should work.
RDNA4 and Instinct are targets that have not been validated. See
[Select your GPU](#select-your-gpu).
</details>

<details>
<summary><b>When is Intel supported?</b></summary>

After 1.0, as phase 6. Intel is a full second backend and a large piece of work: an
OpenVINO inference provider, a Level Zero/SYCL compute path for every HIP kernel, and
hardware validation. Only the VA-API memory layer is shared with AMD today.
</details>

<details>
<summary><b>Does it support Jetson?</b></summary>

No. Jetson is NVIDIA hardware. Jetson-only blocks such as DLA and VIC have no
counterpart here; `enable-dla` is ignored with a warning.
</details>

<details>
<summary><b>What about TAO models?</b></summary>

The TAO sample apps run with native output on AMD. Models must be available as
ONNX; encrypted `.etlt` models (`tlt-encoded-model`) are rejected. Both nvOCDR apps
and the custom preprocessing app with its CUDA-only ROI kernel are known gaps. See
the [TAO app tests](tests/apps/tao_apps_catalog/README.md). TAO, the NVIDIA
training product, is out of scope.
</details>

<details>
<summary><b>Is it production-ready?</b></summary>

Not yet. It is pre-1.0 ([releases](https://github.com/grimen/mainstream/releases)). Phase 5 (stress tests, leak hunting,
same-class NVIDIA benchmarks) comes before 1.0.
</details>

<details>
<summary><b>Why does the project use the <code>nv*</code> element names?</b></summary>

They are functional identifiers. Pipelines and configs refer to elements by name, so
renaming them would break every existing app. The project itself is not called
DeepStream.
</details>

<details>
<summary><b>How is it developed?</b></summary>

Most code is written by AI coding agents working on small, bounded
[task packets](docs/taskpackets), each with a frozen contract and tests written before
the implementation. Review is by a different model family from the one that wrote the
code. Tests run on real AMD hardware. See [SPEC §15](docs/SPEC.md#15-ai-assisted-development-strategy).
</details>

## Repository map

| Path | Contents |
|---|---|
| [`src/`](src) | The forked DeepStream sources with portable backends: `libs/`, `gst-plugins/`, `bindings/`, `service-maker/`, `apps/` |
| [`includes/`](includes) | NVIDIA's public DeepStream headers, frozen |
| [`tests/`](tests) | Unit tests, app acceptance tests, Savant parity, ABI and config fixtures |
| [`packaging/`](packaging) | AMD container and Python compatibility packages |
| [`examples/`](examples) | Pinned upstream sample repositories (submodules: `nvidia/` and `savant`) |
| [`abi/`](abi) | Exported-symbol goldens for the linker oracle |
| [`docs/`](docs) | [Spec](docs/SPEC.md), [CLI](docs/CLI.md), [packaging](docs/PACKAGING.md), [perf](docs/perf/amd-provider-pipeline-parity.md), [function tracing](docs/dev-function-tracing.md), [ROCm devshell](docs/devshell-rocm.md), [audit](docs/audit), [research](docs/research) |
| [`patches/`](patches) | Changes made to upstream files, one entry per change |
| [`tools/`](tools) | Boundary guard, linker oracle, parity reporting, [coverage ratchet](tools/coverage/README.md), AMD companion tools ([`amc_amd`](tools/amc_amd/README.md), [`inference_builder_amd`](tools/inference_builder_amd/README.md), [`accuracy`](tools/accuracy/README.md), [`pipetuner`](tools/pipetuner/README.md)), goldens and fleet tooling |
| [`skills/`](skills) | Agent skills for DeepStream work |

## Contributing

Contributions are welcome. Before you start:

- Read [AGENTS.md](AGENTS.md). The rules apply to people and agents alike.
- Never edit `includes/` or the two seam headers.
- Changes to upstream NVIDIA files need an in-file change notice and a `patches/` entry.
- Write tests from the DeepStream contract (header, docs or upstream output), not from
  your implementation.
- Run `just gates` locally before opening a pull request against `main`.
- Never derive anything from NVIDIA's EULA binaries. They may only be run as a
  black-box performance reference on NVIDIA hardware (AGENTS.md, rule 6).

Quality commands are defined in the [Justfile](Justfile): `just fmt`, `just lint`,
`just test`, `just parity`, `just oracle`, `just boundary`, `just test-bindings`,
and `just package-cli`, or the combined `just gates`.
[CPU CI](https://github.com/grimen/mainstream/actions/workflows/cpu-ci.yml)
partitions the hardware-independent tests. **GPU tests exist but do not currently run in
GitHub CI**; AMD hardware acceptance remains local and explicit. Run `just coverage` for
containerized native CPU line coverage against [`tests/coverage/baseline.json`](tests/coverage/baseline.json)
(HTML, text, and XML reports under `build/coverage-report/`), or run `scripts/coverage.sh`
against [`tests/coverage/baseline-gpu.json`](tests/coverage/baseline-gpu.json) on an AMD GPU host.
See [tools/coverage/README.md](tools/coverage/README.md) for ratchet rules and baseline details.
CI uploads the CPU report as an artifact and to Codecov when `CODECOV_TOKEN` is configured.

Questions about the architecture go in an issue. See also
[CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) and [SECURITY.md](SECURITY.md).

## License and trademarks

Apache-2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Third-party notices are in
[THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).

mainstream contains NVIDIA DeepStream sources (Apache-2.0, © NVIDIA Corporation).
**mainstream is not affiliated with or endorsed by NVIDIA.** NVIDIA and DeepStream are
trademarks of NVIDIA Corporation. AMD, Radeon, Instinct and ROCm are trademarks of
Advanced Micro Devices, Inc. Intel and Arc are trademarks of Intel Corporation.

<p align="center">
  <img src="docs/brand/icon.svg" alt="" width="24">
</p>
