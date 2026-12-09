# NVIDIA deepstream_python_apps conformance

Issue: #907 (children #856–#873), under the example-conformance epic #803.

## Canonical source

- Repository: https://github.com/NVIDIA-AI-IOT/deepstream_python_apps
- Revision: `8ad0349ed7a496fae35ebb21c350641727070b89`
- Submodule: `examples/nvidia/deepstream_python_apps`
- Application root: `apps/` in that submodule

The application sources are unmodified. `python_app_launchers_python_apps_source` checks the
revision, all 18 scripts, and a clean submodule worktree. Initialize it with:

```sh
git submodule update --init examples/nvidia/deepstream_python_apps
```

## Functional oracles

The launchers invoke the stock scripts directly with `python3`. They reject
caps/bootstrap hooks and per-test CUDA/TensorRT stand-ins. EOS without the
listed application output is a failure; `python_app_launchers_python_apps_no_eos_only`
covers this rule for all 18 applications. The complementary
`python_app_launchers_python_apps_probe_representatives` test checks each oracle against
the exact output shape printed by its upstream callback.

| Application | Required application-specific evidence |
|---|---|
| deepstream-custom-binding-test | Custom struct id, message, and integer metadata |
| deepstream-demux-multi-in-multi-out | Frame/object counts and both demuxed streams |
| deepstream-imagedata-multistream-cupy | Frame callback after the in-place CuPy GPU write |
| deepstream-imagedata-multistream-redaction | Frame/object, face, and person counts |
| deepstream-imagedata-multistream | Frame/object, vehicle, and person counts |
| deepstream-nvdsanalytics | Per-frame analytics metadata and object counts |
| deepstream-opticalflow | Frame callback and saved optical-flow JPEG |
| deepstream-preprocess-test | Frame/object counts and ROI metadata |
| deepstream-rtsp-in-rtsp-out | RTSP server launch and every input frame received |
| deepstream-segmask | Per-frame object-mask metadata |
| deepstream-segmentation | Segmentation mask shape |
| deepstream-test1-rtsp-out | Frame/object counts and RTSP server launch |
| deepstream-test1-usbcam | V4L2 source and camera-frame metadata |
| deepstream-test1 | Frame/object, vehicle, and person counts |
| deepstream-test2 | Frame/object, vehicle, and person counts |
| deepstream-test3 | Frame/object, vehicle, and person counts |
| deepstream-test4 | Frame, vehicle, and person counts |
| runtime_source_add_delete | Initial source 0, dynamic starts 1–3, and stops for all sources 0–3 |

## Commands

```sh
git submodule update --init examples/nvidia/deepstream_reference_apps
sh skills/deepstream-python-apps/scripts/setup-python.sh
cmake -B build -S src -DPython3_EXECUTABLE="$PWD/.venv/bin/python"
cmake --build build
ctest --test-dir build --output-on-failure -j1 -R '^python_app_launchers_'
ctest --test-dir build --output-on-failure -j1 -R '^python_samples_python_samples$'
ctest --test-dir build --output-on-failure -j1 -R '^python_remainder_python_remainder$'
ctest --test-dir build --output-on-failure -j1 -R '^cupy_multistream_cupy$'
```

The three hardware launchers also accept `--only <app>` (or the names
`redaction`, `segmask`, and `rtsp-in-rtsp-out` for #766) when invoked as Python
scripts. OpenCV applications require the real `cv2` package, not the historical
`pyds_cv2_compat.py` import shadow. The USB application requires a real camera
at `MAINSTREAM_V4L2_DEVICE` (default `/dev/video0`); the former `LD_PRELOAD`
fixture is not used. RTSP tests use loopback only. Missing prerequisites print
an application-specific SKIP, and no SKIP is counted as a pass.

## Results

Historical AMD results are evidence inputs, not a substitute for rerunning the
strengthened oracles: #764 launched 14 applications on an AMD Radeon RX 7900 XT
(PR #779), #766 launched the remaining three non-CuPy applications on that host
(PR #782), and #767 passed the unmodified CuPy application on that host (PR
#784). The historical OpenCV import shadow and USB process fixture do not meet
#907's stricter launch bar and are not counted as current passes. NVIDIA
results were not recorded by those tests.

On 2026-11-10, the full Mainstream build passed on the um890pro with ROCm 7.2
and an AMD Radeon RX 7900 XT. `python_app_launchers_python_apps_source`,
`python_app_launchers_python_apps_no_eos_only`, and
`python_app_launchers_python_apps_probe_representatives` passed through CTest. All 18
applications then passed their strengthened oracles individually, including the
real `/dev/video0` camera and the open ONNX segmentation model. The final
aggregate CTest run also passed: #764 in 398.24 seconds, #766 in 29.93 seconds,
and #767 in 3.92 seconds.

A local RTX 4060 also passed the OpenCV/CuPy setup and a real CUDA operation.
That is dependency evidence only: Mainstream's current CUDA-runtime shim links
ROCm/HIP and there is no NVIDIA backend for these applications. NVIDIA is
therefore explicitly unsupported for this collection, not PASS and not merely
untested hardware.

| Applications | AMD RX 7900 XT | NVIDIA |
|---|---|---|
| deepstream-test1, test2, test3, test4, test1-rtsp-out, nvdsanalytics, demux-multi-in-multi-out, preprocess-test, custom-binding-test, runtime_source_add_delete | PASS (individual and aggregate) | Unsupported: no Mainstream NVIDIA backend |
| rtsp-in-rtsp-out | PASS (individual and aggregate) | Unsupported: no Mainstream NVIDIA backend |
| imagedata-multistream, segmentation, opticalflow, imagedata-multistream-redaction, segmask | Individual PASS with real OpenCV | Unsupported: no Mainstream NVIDIA backend |
| deepstream-test1-usbcam | Individual PASS with real `/dev/video0` | Unsupported: no Mainstream NVIDIA backend |
| imagedata-multistream-cupy | PASS (individual and aggregate) | Unsupported: no Mainstream NVIDIA backend |
