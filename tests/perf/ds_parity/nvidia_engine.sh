#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Build one cell's FP16 TensorRT engine from the pinned ONNX and record which
# model bytes it came from. Measured NVIDIA runs refuse an engine without this
# record, because loading an engine never consults the ONNX again.
set -eu
if [ "$#" -ne 3 ]; then
  echo "usage: $0 RUN_ROOT CELL MODEL" >&2
  exit 2
fi
ROOT=$1
CELL=$2
MODEL=$3
BATCH=${CELL#*_b}
BATCH=${BATCH%%_*}
IMAGE=nvcr.io/nvidia/deepstream:9.1-triton-multiarch
HARNESS_DIR=$(CDPATH='' cd "$(dirname "$0")" && pwd)
CELL_DIR=$ROOT/nvidia/$CELL
if [ -e "$CELL_DIR/model.engine" ] || [ -e "$CELL_DIR/engine-build.json" ]; then
  echo "$CELL: an engine or build record already exists; choose an isolated root" >&2
  exit 1
fi
mkdir -p "$CELL_DIR"
BEFORE=$(sha256sum "$ROOT/assets/$MODEL" | cut -d' ' -f1)
docker run --rm --runtime=nvidia --gpus all -v "$ROOT:/benchmark" --entrypoint trtexec "$IMAGE" \
  "--onnx=/benchmark/assets/$MODEL" \
  "--saveEngine=/benchmark/nvidia/$CELL/model.engine" \
  --minShapes=images:1x3x640x640 "--optShapes=images:${BATCH}x3x640x640" \
  "--maxShapes=images:${BATCH}x3x640x640" --fp16 --skipInference \
  > "$CELL_DIR/engine-build.log" 2>&1
python3 "$HARNESS_DIR/engine_binding.py" --root "$ROOT" --cell "$CELL" --model "$MODEL" \
  --model-sha256-before "$BEFORE"
