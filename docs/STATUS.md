# Project Status — 2026-11-16

**Current state of the project.** Read this first if you're landing on the repo cold.
The detailed, row-by-row matrix is [`docs/PARITY.md`](PARITY.md); dated task packets,
reviews, and changelog entries are historical records, not current status.

## Where we are

Mainstream is a **pre-1.0**, hardware-neutral DeepStream 9.1-compatible runtime.
The AMD/ROCm backend is the active implementation; Intel is planned after 1.0.
There is no Mainstream NVIDIA backend: use NVIDIA DeepStream on NVIDIA hardware.

`main` is the only long-lived branch and the merge bar. Local `cmake`/`ctest` on the
AMD host is the pre-1.0 referee; GitHub `cpu-ci` is not. There is no git tag or GitHub
Release yet.

Development host: Minisforum UM890 Pro (Ryzen 9 8945HS, Radeon 780M gfx1103) with an
**XFX RX 7900 XT** eGPU (gfx1100), ROCm 7.2, Mesa, libva, and MIGraphX.

## Application conformance

All results below are functional-output results on the RX 7900 XT, not EOS-only
launches. Canonical sources and revisions are checked; unsupported entries are not
counted as passes.

| Suite | Current result | Evidence |
|---|---|---|
| DeepStream SDK bundled apps | **32/33 pass**. DS3D lidar sensor-fusion lacks seven required libraries | [SDK matrix](parity/DEEPSTREAM-SDK-APPS.md) |
| DeepStream reference apps | Supported inventory passes, including anomaly, dynamic sources, custom tiling, 3D trackers, Service Maker, and vLLM | [PARITY §9](PARITY.md#9-apps-and-bindings) |
| `deepstream_python_apps` | **18/18 pass**, unmodified, including OpenCV, CuPy, USB, and RTSP paths | [Python matrix](parity/DEEPSTREAM-PYTHON-APPS.md) |
| `deepstream_tao_apps` | **11/14 pass**. Both nvOCDR apps require an external service/model repository; custom ROI conversion remains CUDA-only | [TAO matrix](parity/DEEPSTREAM-TAO-APPS.md) |
| `yolo_deepstream` | Stock app/config and upstream YOLOv4 parser pass on MIGraphX | [YOLO evidence](parity/YOLO-DEEPSTREAM.md) |
| Service Maker C++/Python | Stock C++, flow, pipeline, analytics, audio, and 3D-action samples pass | [PARITY §9](PARITY.md#9-apps-and-bindings) |
| Savant samples | **41/42 pass**, including local Kinesis Video Streams and raw/HEVC Aravis fake-camera GigE. NanoSAM's TensorRT mask decoder is unsupported | [Savant matrix](parity/SAVANT-APPS.md) |

The example-conformance epics #427 and #803 are closed. Special-hardware and deferred
special-software issues are intentionally kept off the active board.

## Runtime feature parity

The current matrix has **143 runtime feature leaves**:

- **128 `done · full`** (90%).
- **10 `done · partial`**.
- **0 in progress and 0 planned**.
- **5 out of scope** (NVIDIA products/tools, not runtime features).

The former T4 golden-harness row was removed from this count because a comparison
harness is not a DeepStream runtime surface. Stock test1–test5 and `deepstream-app`
now have functional AMD acceptance; the old CUDA/TensorRT stand-in limitations are
no longer current. `square-seq-grid` is implemented and verified.

See [PARITY.md](PARITY.md) for the ten remaining partial surfaces and exact evidence.

## Packaging and releases

The AMD/ROCm runtime container, container CI, local `pyds` wheel, and draft-first
release-please flow are prepared in [`docs/PACKAGING.md`](PACKAGING.md). No Mainstream
release or public container image has been published.

## What remains before 1.0

- Close or explicitly accept the ten documented partial runtime surfaces.
- Hardening: stress tests, leak hunting, ROCm version matrix, release validation, and benchmarks.
- Validate RDNA4 and Instinct; Intel remains a separate post-1.0 backend.
- Keep RealSense, multi-GPU NVLink, and DS3D sensor-fusion exceptions visible as
  special-hardware work rather than claiming them as passes.
- NanoSAM needs a TensorRT/Torch-TensorRT-compatible AMD path (#954); nvOCDR and
  TAO custom ROI conversion retain their documented software prerequisites.
- The deep-review gate #55 remains open. Do not close it as a side effect of other work.

## Project invariants

- Do not edit `includes/`, `nvbufsurface_va.h`, or `provider.h`.
- Do not link or derive from EULA-closed binaries; `just boundary` checks link edges.
- Upstream-file changes need an in-file notice and a `patches/` entry.
- Application acceptance requires canonical source and functional output. EOS alone,
  stale artifacts, and skipped tests are not passes.
- Run `just gates` locally before opening a pull request against `main`.
