#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
if [ "$#" -ne 6 ]; then
  echo "usage: $0 RUN_ROOT REPO APP CELL RUN_SECONDS RUN_INDEX" >&2
  exit 2
fi
ROOT=$1
HARNESS=$(CDPATH='' cd "$(dirname "$0")" && pwd)
APP=$3
CELL=$4
RUN_SECONDS=$5
TIMEOUT_SECONDS=$((RUN_SECONDS + 15))
INDEX=$6
CELL_DIR=$ROOT/amd/$CELL
BUILD_DIR=$(dirname "$(dirname "$(dirname "$APP")")")
export HIP_PATH=/opt/rocm
export ROCM_PATH=/opt/rocm
export PATH=/opt/rocm/bin:/usr/local/sbin:/usr/local/bin:/usr/bin
export GST_PLUGIN_PATH="$BUILD_DIR/gst-plugins"
export GST_REGISTRY="$ROOT/amd/gst-registry.bin"
export MAINSTREAM_VA_RENDER_DEVICE=128
export MAINSTREAM_545_HARDWARE=1
export HIP_VISIBLE_DEVICES=0
export MAINSTREAM_MXR_CACHE="$ROOT/amd/mxr-cache"
mkdir -p "$MAINSTREAM_MXR_CACHE"
printf 'GST_PLUGIN_PATH=%s HIP_VISIBLE_DEVICES=0 MAINSTREAM_VA_RENDER_DEVICE=128 MAINSTREAM_MXR_CACHE=%s timeout --preserve-status -s INT -k 10 %ss %s -c %s\n' \
  "$GST_PLUGIN_PATH" "$MAINSTREAM_MXR_CACHE" "$TIMEOUT_SECONDS" "$APP" "$CELL_DIR/app.txt" > "$CELL_DIR/run$INDEX.command.txt"
while true; do
  date -Is
  rocm-smi --showuse --showpower --showtemp --showclocks --showmemuse --csv 2>&1
  sleep 1
done > "$CELL_DIR/run$INDEX-telemetry.txt" 2>&1 &
sampler=$!
app_job=
trap 'kill "$sampler" 2>/dev/null || true; if [ -n "$app_job" ]; then kill -INT "$app_job" 2>/dev/null || true; fi' EXIT
set +e
cd "$CELL_DIR"
timeout --preserve-status -s INT -k 10 "${TIMEOUT_SECONDS}s" "$APP" -c app.txt > "run$INDEX.log" 2>&1 &
app_job=$!
: > "$CELL_DIR/run$INDEX-resources.jsonl"
while kill -0 "$app_job" 2>/dev/null; do
  state=$(ps -p "$app_job" -o stat= 2>/dev/null || true)
  if [ -z "$state" ]; then
    break
  fi
  case $state in
    Z*) break ;;
  esac
  date -Is
  pid=$(ps --ppid "$app_job" -o pid= | awk 'NR==1 {print $1}')
  if [ -n "$pid" ]; then
    ps -p "$pid" -o pid=,rss=,vsz=,etime=
    printf 'pid=%s fds=' "$pid"
    find "/proc/$pid/fd" -mindepth 1 -maxdepth 1 | wc -l
    python3 "$HARNESS/resources.py" "$pid" >> "$CELL_DIR/run$INDEX-resources.jsonl"
  fi
  sleep 5
done > "$CELL_DIR/run$INDEX-resources.txt" 2>&1
wait "$app_job"
rc=$?
app_job=
set -e
printf '%s\n' "$rc" > "run$INDEX.rc"
exit "$rc"
