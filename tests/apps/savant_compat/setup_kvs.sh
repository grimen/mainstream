#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
python=${SAVANT_PYTHON:-"$repo/.venv/bin/python"}
sdk=${KVS_SDK_BASE_DIR:-"$HOME/Dev/mainstream-kvs-sdk"}
deps=${KVS_DEPS_DIR:-"$HOME/Dev/mainstream-kvs-deps"}/usr
package_root=${SAVANT_KVS_PYTHONPATH:-"$repo/build/savant-kvs"}
source="$repo/examples/savant/libs/pykvssdk"
build="$repo/build/savant-kvs-native"

export CPATH="$deps/include${CPATH:+:$CPATH}"
export LIBRARY_PATH="$sdk/dist/lib:$deps/lib${LIBRARY_PATH:+:$LIBRARY_PATH}"
export LD_LIBRARY_PATH="$sdk/dist/lib:$deps/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

cmake -G Ninja -S "$source" -B "$build" \
    "-DKVS_SDK_BASE_DIR=$sdk" "-DPython3_EXECUTABLE=$python" \
    "-Dpybind11_DIR=$("$python" -m pybind11 --cmakedir)"
cmake --build "$build" --parallel 2
cmake --install "$build" --prefix "$package_root/pykvssdk"
cp "$source/pykvssdk/__init__.py" "$package_root/pykvssdk/"
PYTHONPATH="$package_root${PYTHONPATH:+:$PYTHONPATH}" \
    "$python" -c 'import av, imageio, pymongo, pykvssdk'
