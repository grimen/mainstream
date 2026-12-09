---
name: deepstream-python-apps
description: >
  Set up and run NVIDIA deepstream_python_apps conformance on Mainstream's
  NVIDIA RTX host or the AMD RX 7900 XT um890pro over Tailscale. Use for #907,
  its child issues, Python example dependencies, OpenCV, CuPy, or GPU host access.
---

# NVIDIA Python application conformance

Do not park this work merely because the current shell lacks OpenCV, CuPy, or
ROCm. Install Python dependencies in the checkout's `.venv`. Use the available
GPU hosts:

- NVIDIA: local RTX host (`nvidia-smi` must succeed).
- AMD RX 7900 XT: the project's AMD test host, reached over SSH. If the SSH
  layer prints an additional-authentication URL, complete that URL; it is an
  authentication check, not missing GPU hardware.

## Set up Python

From the Mainstream checkout, run:

```sh
sh skills/deepstream-python-apps/scripts/setup-python.sh
```

The script selects `cupy-cuda12x` on NVIDIA or `cupy-rocm-7-0` on ROCm, installs
OpenCV, and verifies GStreamer, OpenCV, CuPy, and a GPU operation. It uses the
host Python with system site packages so the same interpreter can import `gi`.

## Keep host and Nix environments separate

The login shell may contain Nix Python 3.14 packages. Do not let that
`PYTHONPATH` leak into another Python version. Run application tests through a
clean host environment:

```sh
env -i HOME="$HOME" PATH=/usr/local/cuda/bin:/usr/local/bin:/usr/bin:/bin \
  .venv/bin/python -c 'import gi, cv2, cupy; print(cv2.__version__, cupy.__version__)'
```

Use this same clean environment for the hardware launchers. Do not configure a
host build inside `nix develop`, point `GST_PLUGIN_PATH` at a Nix store, or
prepend `/usr/lib` to `LD_LIBRARY_PATH`. See `docs/devshell-rocm.md`.

## Source and tests

```sh
git submodule update --init examples/nvidia/deepstream_python_apps \
  examples/nvidia/deepstream_reference_apps
cmake -B build -S src -DPython3_EXECUTABLE="$PWD/.venv/bin/python"
cmake --build build
ctest --test-dir build --output-on-failure -j1 -R '^python_app_launchers_'
ctest --test-dir build --output-on-failure -j1 -R '^python_samples_python_samples$'
ctest --test-dir build --output-on-failure -j1 -R '^python_remainder_python_remainder$'
ctest --test-dir build --output-on-failure -j1 -R '^cupy_multistream_cupy$'
```

Build and run serially on the RX 7900 XT. Record AMD and NVIDIA results
separately. SKIP, historical runs, EOS-only output, process fixtures, and
caps/bootstrap hooks are not PASS. The oracles and commands are in
`tests/apps/python_app_launchers/README.md`; results come from `just parity`.
