#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
if [ "$#" -ne 4 ]; then
  echo "usage: $0 RUN_ROOT CELL ITERATIONS RUN_INDEX" >&2
  exit 2
fi
ROOT=$1
CELL=$2
ITERATIONS=$3
INDEX=$4
CELL_DIR=$ROOT/amd/$CELL
BATCH=${CELL#*_b}
BATCH=${BATCH%%_*}
if [ "$BATCH" -gt 8 ]; then BATCH=4; fi
HARNESS_DIR=$(CDPATH='' cd "$(dirname "$0")" && pwd)
ENGINE=$(python3 "$HARNESS_DIR/environment.py" --runtime amd --root "$ROOT" --find-engine "$BATCH")
export HIP_PATH=/opt/rocm
export ROCM_PATH=/opt/rocm
export PATH=/opt/rocm/bin:/usr/local/sbin:/usr/local/bin:/usr/bin
export HIP_VISIBLE_DEVICES=0
printf '/opt/rocm/bin/migraphx-driver perf %s --migraphx --gpu --batch %s --iterations %s\n' \
  "$ENGINE" "$BATCH" "$ITERATIONS" > "$CELL_DIR/direct$INDEX.command.txt"
/opt/rocm/bin/migraphx-driver perf "$ENGINE" --migraphx --gpu --batch "$BATCH" --iterations "$ITERATIONS" \
  > "$CELL_DIR/direct$INDEX.log" 2>&1
