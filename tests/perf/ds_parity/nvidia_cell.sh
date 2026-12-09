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
TIMEOUT_SECONDS=$((RUN_SECONDS + 15))
INDEX=$4
IMAGE=nvcr.io/nvidia/deepstream:9.1-triton-multiarch
LOG=/benchmark/nvidia/$CELL/run$INDEX.log
TELEMETRY=/benchmark/nvidia/$CELL/run$INDEX-telemetry.csv
RC=/benchmark/nvidia/$CELL/run$INDEX.rc
printf 'docker run --rm --runtime=nvidia --gpus all -v %s:/benchmark %s timeout --preserve-status -s INT -k 10 %ss deepstream-app -c /benchmark/nvidia/%s/app.txt\n' \
  "$ROOT" "$IMAGE" "$TIMEOUT_SECONDS" "$CELL" > "$ROOT/nvidia/$CELL/run$INDEX.command.txt"
docker run --rm --runtime=nvidia --gpus all -v "$ROOT:/benchmark" --entrypoint /bin/bash "$IMAGE" -lc '
  set -uo pipefail
  nvidia-smi --query-gpu=timestamp,pstate,temperature.gpu,utilization.gpu,utilization.memory,utilization.decoder,memory.used,clocks.sm,clocks.mem,power.draw --format=csv,noheader,nounits --loop-ms=1000 > "'"$TELEMETRY"'" 2>/benchmark/nvidia/'"$CELL"'/run'"$INDEX"'-telemetry.err &
  sampler=$!
  trap "kill $sampler 2>/dev/null || true" EXIT
  cd /benchmark/nvidia/'"$CELL"'
  timeout --preserve-status -s INT -k 10 '"$TIMEOUT_SECONDS"'s deepstream-app -c app.txt > "'"$LOG"'" 2>&1
  rc=$?
  printf "%s\n" "$rc" > "'"$RC"'"
  exit "$rc"
'
