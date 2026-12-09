#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
if [ "$#" -ne 6 ] && [ "$#" -ne 7 ]; then
  echo "usage: $0 RUN_ROOT REPO BUILD_DIR ITERATIONS RUN_INDEX MODEL [SECONDS]" >&2
  exit 2
fi
ROOT=$1
REPO=$2
BUILD_DIR=$3
ITERATIONS=$4
INDEX=$5
MODEL=$6
DURATION=${7-}
TIMEOUT=600
if [ -n "$DURATION" ]; then TIMEOUT=$((DURATION + 90)); fi
HARNESS_DIR=$(CDPATH='' cd "$(dirname "$0")" && pwd)
export HIP_PATH=/opt/rocm
export ROCM_PATH=/opt/rocm
export PATH=/opt/rocm/bin:/usr/local/sbin:/usr/local/bin:/usr/bin
export HIP_VISIBLE_DEVICES=0
export LD_LIBRARY_PATH=/opt/rocm/lib
mkdir -p "$ROOT/bin"
cc -std=c11 -O2 -D__HIP_PLATFORM_AMD__=1 -I/opt/rocm/include \
  -I"$REPO/src/libs/infer/providers" "$HARNESS_DIR/provider_bench.c" \
  "$BUILD_DIR/libs/infer/providers/migraphx/libprovider_migraphx.a" \
  -L/opt/rocm/lib -lamdhip64 -ldl -lpthread -lm -o "$ROOT/bin/provider_bench"
for cell in n1_b1_tracker0 n4_b4_tracker0 n8_b8_tracker0 n4_b4_tracker1; do
  batch=${cell#*_b}
  batch=${batch%%_*}
  set -- "$ROOT/assets/$MODEL" "$ROOT/amd/mxr-cache" "$batch" "$ITERATIONS"
  if [ -n "$DURATION" ]; then set -- "$@" "$DURATION"; fi
  python3 "$HARNESS_DIR/observed.py" --runtime amd \
    --log "$ROOT/amd/$cell/provider$INDEX.log" --timeout "$TIMEOUT" \
    --artifact "$ROOT/bin/provider_bench" --artifact "$ROOT/assets/$MODEL" \
    -- "$ROOT/bin/provider_bench" "$@"
done
