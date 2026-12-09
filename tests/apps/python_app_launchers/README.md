# NVIDIA deepstream_python_apps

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
`redaction`, `segmask`, and `rtsp-in-rtsp-out` for `python_remainder`) when invoked as Python
scripts. OpenCV applications require the real `cv2` package, not the historical
`pyds_cv2_compat.py` import shadow. The USB application requires a real camera
at `MAINSTREAM_V4L2_DEVICE` (default `/dev/video0`); the former `LD_PRELOAD`
fixture is not used. RTSP tests use loopback only. Missing prerequisites print
an application-specific SKIP, and no SKIP is counted as a pass.
