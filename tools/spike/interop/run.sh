#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Build and run the four packet-S spikes. Optional arg: render node
# (default /dev/dri/renderD128 = 7900 XT on this box).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
NODE=${1:-/dev/dri/renderD128}
BUILD="$ROOT/build"

cmake -S "$ROOT" -B "$BUILD" -DCMAKE_PREFIX_PATH=/opt/rocm -G Ninja
cmake --build "$BUILD"

echo "===== spike_devmatch ====="
"$BUILD/spike_devmatch"
echo "===== spike_roundtrip $NODE ====="
"$BUILD/spike_roundtrip" "$NODE"
echo "===== spike_modifiers $NODE ====="
"$BUILD/spike_modifiers" "$NODE"
echo "===== spike_importcache $NODE ====="
"$BUILD/spike_importcache" "$NODE"
