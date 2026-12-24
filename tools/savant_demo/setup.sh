#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# One-command Savant setup for mainstream:  just savant-setup
#
# Prepares everything tools/savant_demo/demo.py needs, and nothing else:
#   1. the pinned Savant checkout (examples/savant submodule) and the open
#      NVIDIA sample apps the CMake test tree compiles
#   2. a virtualenv ($SAVANT_VENV, default .venv) with Savant, savant-rs
#      and the ROCm CuPy/OpenCV wheels; no PyTorch, no CUDA wheels
#   3. the GStreamer Python plugin loader from the distro
#   4. the YOLO11n ONNX model and the road-traffic clip, both hash-pinned
#   5. the mainstream build with Savant's frame-meta libraries
#
# Every step is skipped when its result is already in place, so re-running
# is cheap. The full Savant acceptance suite has its own, heavier setup in
# tests/apps/savant_compat/setup_savant.sh; this script reuses its venv when
# SAVANT_VENV points there.
#
# Environment:
#   SAVANT_VENV   virtualenv path (default: <repo>/.venv)
#   PYTHON        interpreter for a new venv (default: python3)
#   BUILD_DIR     CMake build directory (default: <repo>/build)
#   JOBS          parallel build jobs (default: nproc)
#   SKIP_BUILD=1  stop after the Python environment and assets
set -eu

repo=$(cd "$(dirname "$0")/../.." && pwd)
cd "$repo"
venv=${SAVANT_VENV:-$repo/.venv}
python=${PYTHON:-python3}
build=${BUILD_DIR:-$repo/build}
jobs=${JOBS:-$(nproc 2>/dev/null || echo 4)}
savant_rs_version=1.15.1
media="$repo/tests/fixtures/savant_demo/road_traffic.mp4"
media_url=https://eu-central-1.linodeobjects.com/savant-data/demo/road_traffic.mp4
media_sha=b1978467358a4d9148188d3fadc61a6b3b2fee0b66ca79f7fe41f27c77e01616

# Ignore ~/.local packages, here and in demo.py: pip would count them as
# installed, and a CuPy outside the venv loses to the src/bindings/cupy shim.
export PYTHONNOUSERSITE=1

step() { printf '\n==> %s\n' "$*"; }
as_root() { if [ "$(id -u)" = 0 ]; then "$@"; else sudo "$@"; fi; }

# Scan plugins into a fresh registry: a stale or partial ~/.cache/gstreamer-1.0
# hides installed elements such as h264parse and fails the configure step.
mkdir -p "$build"
export GST_REGISTRY="$build/savant_setup-registry.bin"
rm -f "$GST_REGISTRY"

step "Savant checkout (examples/savant) and the sample sources CMake reads"
# The Savant meta libraries live in the test tree, whose configure step needs
# the open NVIDIA sample apps.
git submodule update --init examples/savant \
    examples/nvidia/deepstream_reference_apps examples/nvidia/deepstream_python_apps

step "Python environment ($venv)"
if [ ! -x "$venv/bin/python" ]; then
    "$python" -m venv --system-site-packages "$venv"
fi
vpy="$venv/bin/python"
"$vpy" -m pip --version >/dev/null 2>&1 || "$vpy" -m ensurepip

step "GStreamer Python plugin loader"
gst_python="$venv/gst-python"
if gst-inspect-1.0 python >/dev/null 2>&1 || [ -f "$gst_python/libgstpython.so" ]; then
    echo "already installed"
elif command -v apt-get >/dev/null 2>&1; then
    as_root apt-get install -y python3-gst-1.0 gstreamer1.0-python3-plugin-loader
elif command -v pacman >/dev/null 2>&1; then
    if [ "$(id -u)" = 0 ] || sudo -n true 2>/dev/null || [ -t 0 ]; then
        as_root pacman -S --needed --noconfirm gst-python
    else
        # No root and nobody to type a password: unpack the distro package
        # into the venv. demo.py adds $venv/gst-python to GST_PLUGIN_PATH.
        echo "no sudo; unpacking gst-python into $venv"
        tmp=$(mktemp -d)
        curl -fL --retry 3 -o "$tmp/gst-python.pkg.tar.zst" "$(pacman -Sp gst-python)"
        tar -xf "$tmp/gst-python.pkg.tar.zst" -C "$tmp"
        site=$("$vpy" -c 'import sysconfig; print(sysconfig.get_path("purelib"))')
        cp -a "$tmp"/usr/lib/python3.*/site-packages/gi "$site/"
        mkdir -p "$gst_python"
        cp -a "$tmp/usr/lib/gstreamer-1.0/libgstpython.so" "$gst_python/"
        rm -rf "$tmp"
    fi
elif command -v dnf >/dev/null 2>&1; then
    as_root dnf install -y python3-gstreamer1
else
    echo "install the GStreamer Python plugin loader (gst-python) for your distro" >&2
    exit 1
fi

"$vpy" -c 'import gi; gi.require_version("Gst", "1.0")' || {
    echo "the venv cannot import the distro's PyGObject; create it with the" >&2
    echo "distro python (PYTHON=/usr/bin/python3 $0)" >&2
    exit 1
}
"$vpy" -m pip install --quiet -r tools/savant_demo/requirements.txt
if ! "$vpy" -c 'import savant_rs' >/dev/null 2>&1; then
    tmp=$(mktemp -d)
    # Release assets come from the GitHub API; set GITHUB_TOKEN if rate-limited.
    # On Python 3.13+ the installer also tries the free-threaded wheel and fails
    # after installing the right one, so the import below decides.
    (cd examples/savant && "$vpy" utils/install_savant_rs.py "$savant_rs_version" "$tmp") || true
    rm -rf "$tmp"
    "$vpy" -c 'import savant_rs' || {
        echo "savant-rs $savant_rs_version did not install (GitHub release download)" >&2
        exit 1
    }
fi
"$vpy" -m pip install --quiet --no-deps -e examples/savant

step "Model and media"
sh scripts/fetch-models.sh --only yolo11n
if ! echo "$media_sha  $media" | sha256sum -c --status - 2>/dev/null; then
    mkdir -p "$(dirname "$media")"
    curl -fL --retry 3 -o "$media.part" "$media_url"
    echo "$media_sha  $media.part" | sha256sum -c -
    mv "$media.part" "$media"
fi
echo "road_traffic.mp4 ok"

if [ "${SKIP_BUILD:-0}" = 1 ]; then
    step "Skipping the build (SKIP_BUILD=1)"
else
    step "mainstream build with Savant meta ($build)"
    rocm=""
    [ -d /opt/rocm ] && rocm="-DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm"
    # Release for a new tree; an existing one (just build, just ds-setup)
    # keeps its build type so the recipes do not rebuild each other.
    build_type=""
    [ -f "$build/CMakeCache.txt" ] || build_type="-DCMAKE_BUILD_TYPE=Release"
    # A tree configured for another Python (just ds-setup, just build) keeps
    # that interpreter's cached Python/pybind11 lookups, which skips the Savant
    # bindings. Reconfigure it from scratch for the venv (CMake >= 3.24).
    if [ -f "$build/CMakeCache.txt" ] &&
        ! grep -q "^Python3_EXECUTABLE:.*=$vpy\$" "$build/CMakeCache.txt"; then
        old_type=$(sed -n 's/^CMAKE_BUILD_TYPE:[^=]*=//p' "$build/CMakeCache.txt")
        build_type="--fresh -DCMAKE_BUILD_TYPE=${old_type:-Release}"
    fi
    # savant_compat_apps lives in the test tree.
    # shellcheck disable=SC2086
    cmake -B "$build" -S src $build_type $rocm -DMAINSTREAM_BUILD_TESTS=ON \
        -DPython3_EXECUTABLE="$vpy" -DSAVANT_COMPAT_ENABLE_AMD=ON
    # Only what the demo loads: savant_compat_apps is the Savant runtime, and
    # nvtracker dlopens the IOU tracker. The unit tests need a Debug build
    # (just build); Release drops their asserts and trips -Werror.
    cmake --build "$build" -j"$jobs" --target savant_compat_apps nvds_nvmot_iou
fi

step "Check"
"$vpy" -c 'import cv2, savant, savant_rs; print("savant", savant.__version__, "/ savant-rs", savant_rs.version())'
echo
echo "Ready. Run the demo with:  just savant-demo"
