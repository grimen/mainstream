#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
if [ "$#" -ne 4 ]; then
  echo "usage: $0 RUN_ROOT CELL RUN_SECONDS RUN_INDEX" >&2
  exit 2
fi
ROOT=$1
CELL=$2
RUN_SECONDS=$3
INDEX=$4
BATCH=${CELL#*_b}
BATCH=${BATCH%%_*}
IMAGE=nvcr.io/nvidia/deepstream:9.1-triton-multiarch
IMAGE_ID=$(docker image inspect --format '{{.Id}}' "$IMAGE")
HARNESS_DIR=$(CDPATH='' cd "$(dirname "$0")" && pwd)
TIMEOUT=$((RUN_SECONDS + 90))
printf 'image=%s\nharness=%s\nloadEngine=/benchmark/nvidia/%s/model.engine\nshape=images:%sx3x640x640\nduration=%s warmUp=1000 noDataTransfers=true\n' \
  "$IMAGE_ID" "$HARNESS_DIR" "$CELL" "$BATCH" "$RUN_SECONDS" > "$ROOT/nvidia/$CELL/direct$INDEX.command.txt"
docker run --rm --runtime=nvidia --gpus all -v "$ROOT:/benchmark" -v "$HARNESS_DIR:/harness:ro" \
  --entrypoint python3 "$IMAGE_ID" /harness/observed.py --runtime nvidia \
  --log "/benchmark/nvidia/$CELL/direct$INDEX.log" --timeout "$TIMEOUT" \
  --artifact "/benchmark/nvidia/$CELL/model.engine" -- \
  trtexec "--loadEngine=/benchmark/nvidia/$CELL/model.engine" \
  "--shapes=images:${BATCH}x3x640x640" "--duration=$RUN_SECONDS" --warmUp=1000 --noDataTransfers
