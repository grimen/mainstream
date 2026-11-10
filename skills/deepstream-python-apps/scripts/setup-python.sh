#!/bin/sh
set -eu

repo=$(CDPATH='' cd -- "$(dirname "$0")/../../.." && pwd)
cd "$repo"

if command -v nvidia-smi >/dev/null 2>&1 && nvidia-smi >/dev/null 2>&1; then
    cupy_package=cupy-cuda12x
    host_path=/usr/local/cuda/bin:/usr/local/bin:/usr/bin:/bin
elif [ -x /opt/rocm/bin/rocminfo ]; then
    cupy_package=cupy-rocm-7-0
    host_path=/opt/rocm/bin:/usr/local/bin:/usr/bin:/bin
else
    echo "no working NVIDIA or ROCm GPU host found" >&2
    exit 1
fi

uv venv --python /usr/bin/python3 --system-site-packages .venv
uv pip install --python .venv/bin/python opencv-python-headless "$cupy_package"
env -i HOME="$HOME" PATH="$host_path" .venv/bin/python -c \
    'import gi, cv2, cupy as cp; gi.require_version("Gst", "1.0"); from gi.repository import Gst; Gst.init(None); print("GStreamer", Gst.version_string()); print("OpenCV", cv2.__version__); print("CuPy", cp.__version__, "devices", cp.cuda.runtime.getDeviceCount()); print("GPU sum", float(cp.arange(8).sum().get()))'
