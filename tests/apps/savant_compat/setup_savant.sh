#!/bin/sh
set -eu

repo=$(CDPATH='' cd -- "$(dirname "$0")/../../.." && pwd)
cd "$repo"
mkdir -p "$HOME/.local/bin" "$HOME/.local/gst-python"
export PATH="$HOME/.local/bin:$PATH"

fetch_arch_package() {
    package=$1
    directory=$2
    mkdir -p "$directory"
    curl -fL --retry 3 "$(pacman -Sp "$package")" -o "$directory/package.pkg.tar.zst"
    tar -xf "$directory/package.pkg.tar.zst" -C "$directory"
}

if ! command -v podman >/dev/null 2>&1 || ! podman info >/dev/null 2>&1; then
    for package in podman conmon catatonit crun passt fuse-overlayfs containers-common netavark aardvark-dns; do
        directory="$HOME/.local/podman-root/$package"
        fetch_arch_package "$package" "$directory"
        if [ -d "$directory/usr/bin" ]; then
            cp -a "$directory/usr/bin/." "$HOME/.local/bin/"
        fi
        if [ -d "$directory/usr/lib/podman" ]; then
            cp -a "$directory/usr/lib/podman/." "$HOME/.local/bin/"
        fi
    done
    mkdir -p "$HOME/.local/lib/crun"
    cp -a "$HOME/.local/podman-root/crun/usr/lib/." "$HOME/.local/lib/crun/"
    mkdir -p "$HOME/.config/containers"
    if [ -d "$HOME/.local/podman-root/containers-common/usr/share/containers" ]; then
        cp -a "$HOME/.local/podman-root/containers-common/usr/share/containers/." \
            "$HOME/.config/containers/"
    fi
    printf '[engine]\nhelper_binaries_dir = ["%s"]\n' "$HOME/.local/bin" \
        > "$HOME/.config/containers/containers.conf"
fi

if [ -f "$HOME/.local/bin/crun" ] && ! "$HOME/.local/bin/crun" --version >/dev/null 2>&1; then
    patchelf_root="$HOME/.local/patchelf-root"
    if [ ! -x "$patchelf_root/usr/bin/patchelf" ]; then
        fetch_arch_package patchelf "$patchelf_root"
    fi
    "$patchelf_root/usr/bin/patchelf" --set-rpath "$HOME/.local/lib/crun" \
        "$HOME/.local/bin/crun"
fi

if ! command -v proot >/dev/null 2>&1; then
    curl -fL --retry 3 https://proot.gitlab.io/proot/bin/proot -o "$HOME/.local/bin/proot"
    chmod 755 "$HOME/.local/bin/proot"
fi

if ! command -v git-lfs >/dev/null 2>&1; then
    temporary=$(mktemp -d)
    fetch_arch_package git-lfs "$temporary"
    install -m 755 "$temporary/usr/bin/git-lfs" "$HOME/.local/bin/git-lfs"
fi
gst_temporary=$(mktemp -d)
fetch_arch_package gst-python "$gst_temporary"
cp -a "$gst_temporary/usr/lib/gstreamer-1.0/." "$HOME/.local/gst-python/"

python3 -m venv --system-site-packages .venv
cp -a "$gst_temporary/usr/lib/python3.14/site-packages/gi" .venv/lib/python3.14/site-packages/
# A uv-created .venv has no pip.
.venv/bin/python -m pip --version >/dev/null 2>&1 || .venv/bin/python -m ensurepip
# No pip cache: the GPU host has one root volume, and torch alone is ~15 GB.
export PIP_NO_CACHE_DIR=1
if ! .venv/bin/python -c 'import cv2, cupy' >/dev/null 2>&1; then
    .venv/bin/python -m pip install --ignore-installed opencv-python-headless cupy-rocm-7-0
fi
# Reuse a torch already in .venv (scripts/gpu-host-test-env.sh --with-torch)
# instead of downloading a second ROCm torch.
if ! .venv/bin/python -c 'import torch, torchvision' >/dev/null 2>&1; then
    .venv/bin/python -m pip install torch torchvision --index-url https://download.pytorch.org/whl/rocm7.0
fi
mkdir -p build/rocm-runtime
.venv/bin/python - <<'PY'
from pathlib import Path
import torch

source = Path(torch.__file__).parent / 'lib'
target = Path('build/rocm-runtime')
for alias, library in (
    ('libamdhip64.so.7', 'libamdhip64.so'),
    ('libhsa-runtime64.so.1', 'libhsa-runtime64.so'),
):
    link = target / alias
    link.unlink(missing_ok=True)
    link.symlink_to(source / library)
PY
PYO3_USE_ABI3_FORWARD_COMPATIBILITY=1 .venv/bin/python -m pip install -r tests/apps/savant_compat/requirements.txt
.venv/bin/python -m pip install maturin==1.4.0
CXXFLAGS="${CXXFLAGS:+$CXXFLAGS }-include cstdint" \
    PYO3_USE_ABI3_FORWARD_COMPATIBILITY=1 .venv/bin/python -m pip install \
    'git+https://github.com/insight-platform/RocksQ.git@0.3.0#subdirectory=queue_py'
if ! (cd examples/savant && "$repo/.venv/bin/python" utils/install_savant_rs.py 1.15.1 /tmp/mainstream-savant-rs); then
    .venv/bin/python -c 'import savant_rs'
fi
.venv/bin/python -m pip install --no-deps -e examples/savant
if ! .venv/bin/python -c 'import ffmpeg_input' 2>/dev/null; then
    if [ ! -d /tmp/mainstream-ffmpeg-input/.git ]; then
        git clone --depth 1 --branch 0.2.2 \
            https://github.com/insight-platform/FFmpeg-Input.git /tmp/mainstream-ffmpeg-input
    fi
    if git -C /tmp/mainstream-ffmpeg-input apply --check "$repo/tests/apps/savant_compat/ffmpeg-input-0.2.2.patch"; then
        git -C /tmp/mainstream-ffmpeg-input apply "$repo/tests/apps/savant_compat/ffmpeg-input-0.2.2.patch"
    fi
    .venv/bin/python -m pip install /tmp/mainstream-ffmpeg-input
fi
git -C examples/savant lfs install --local
git -C examples/savant lfs pull
mkdir -p data
curl -fL --retry 3 \
    https://eu-central-1.linodeobjects.com/savant-data/demo/road_traffic.mp4 \
    -o data/road_traffic.mp4
echo 'b1978467358a4d9148188d3fadc61a6b3b2fee0b66ca79f7fe41f27c77e01616  data/road_traffic.mp4' | sha256sum -c -
curl -fL --retry 3 \
    https://eu-central-1.linodeobjects.com/savant-data/demo/ny_city_center.mov \
    -o data/ny_city_center.mov
echo 'f00dd9f069269e43eeb85c347d7c88cebee6aeb82bbfe6f2cd64cd61179675fa  data/ny_city_center.mov' | sha256sum -c -
(
    temporary=$(mktemp -d)
    trap 'rm -rf "$temporary"' EXIT
    cd "$temporary"
    curl -fL --retry 3 https://eu-central-1.linodeobjects.com/savant-data/demo/clouds.mp4 -o clouds.mp4
    echo '5d3c8e4e683e58cb3c607a009f93f774e156e0208b9179752a634602d8cf7ac4  clouds.mp4' | sha256sum -c -
    curl -fL --retry 3 https://eu-central-1.linodeobjects.com/savant-data/demo/lpr_test_1080p.mp4 -o lpr_test_1080p.mp4
    echo 'd68c1bc64e1b212fb1c67ea3f34bd3dbde026eccc3a9156c55e4e81bde559292  lpr_test_1080p.mp4' | sha256sum -c -
    curl -fL --retry 3 https://eu-central-1.linodeobjects.com/savant-data/demo/source_adapter_with_json_metadata.zip -o json_metadata.zip
    "$repo/.venv/bin/python" - "$repo/tests/fixtures/savant_compat/json_metadata.json" <<'PY'
import hashlib
import json
import sys
from pathlib import Path

manifest = json.loads(Path(sys.argv[1]).read_text())
if hashlib.sha256(Path("json_metadata.zip").read_bytes()).hexdigest() != manifest["archive_sha256"]:
    raise SystemExit("Savant JSON metadata archive hash mismatch")
PY
    "$repo/.venv/bin/python" -m zipfile -e json_metadata.zip "$repo/data"
    mv clouds.mp4 "$repo/data/clouds.mp4"
    mv lpr_test_1080p.mp4 "$repo/data/lpr_test_1080p.mp4"
)
# The test clips are not in the repository: cut them from Savant's demo footage.
.venv/bin/python tests/apps/savant_compat/fetch_media.py
if [ ! -f tests/fixtures/savant_compat/media/ny_city_center_60.mp4 ]; then
    ffmpeg -i data/ny_city_center.mov -frames:v 60 -c:v libx264 -preset medium \
        -crf 18 -pix_fmt yuv420p -an tests/fixtures/savant_compat/media/ny_city_center_60.mp4
fi
# x264 output differs between ffmpeg builds, and no registered test reads this
# clip (run_acceptance.py media keys). A clip that does not match the pin is
# removed, not used.
if ! echo '7df8c4327dfd345a5e06db507a2f926dce09c3a0ced027a74ec72202379b33a6  tests/fixtures/savant_compat/media/ny_city_center_60.mp4' | sha256sum -c -; then
    echo 'WARNING: this ffmpeg encodes ny_city_center_60.mp4 differently from the pin; removed' >&2
    rm -f tests/fixtures/savant_compat/media/ny_city_center_60.mp4
fi
.venv/bin/python -c 'import cv2, cupy, savant, savant_rs; print("Savant native AMD environment ready")'
if [ -f "${KVS_SDK_BASE_DIR:-"$HOME/Dev/mainstream-kvs-sdk"}/dist/lib/libcproducer.so" ] &&
    [ -d "${KVS_DEPS_DIR:-"$HOME/Dev/mainstream-kvs-deps"}/usr/include/log4cplus" ]; then
    sh "$repo/tests/apps/savant_compat/setup_kvs.sh"
fi
