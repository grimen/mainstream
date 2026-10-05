#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0
# Unmodified deepstream-tracker-3d on the discrete GPU.

set -euo pipefail

if [[ "${ISSUE_467_ENABLE_AMD:-}" != "1" ]]; then
  echo "SKIP: #467 AMD tracker-3d acceptance requires ISSUE_467_ENABLE_AMD=1"
  exit 0
fi
if [[ $# -ne 4 ]]; then
  echo "usage: $0 APP METADATA_TAP TRACKER_SO PLUGIN_DIR" >&2
  exit 2
fi
if [[ -n "${HIP_VISIBLE_DEVICES:-}" ]]; then
  echo "refusing: HIP_VISIBLE_DEVICES is set on the acceptance parent" >&2
  exit 2
fi

app=$1
metadata_tap=$2
tracker_so=$3
plugin_dir=$4
for readable in "$app" "$metadata_tap" "$tracker_so"; do
  [[ -r "$readable" ]] || { echo "required input is absent: $readable" >&2; exit 2; }
done
[[ -d "$plugin_dir" ]] || { echo "plugin directory is absent: $plugin_dir" >&2; exit 2; }

kfd_text=$(fuser /dev/kfd 2>&1 || true)
if [[ "$kfd_text" =~ [0-9] ]]; then
  echo "refusing GPU run while /dev/kfd is busy: $kfd_text" >&2
  exit 2
fi

sysfs=/sys/class/drm/renderD128/device
vendor=$(cat "$sysfs/vendor")
device=$(cat "$sysfs/device")
pci=$(basename "$(realpath "$sysfs")")
display_device=$(cat /sys/class/drm/renderD129/device/device)
if [[ "${vendor,,}" != "0x1002" || "${device,,}" != "0x744c" ]]; then
  echo "renderD128 is not the 7900 XT (vendor=$vendor device=$device pci=$pci)" >&2
  exit 2
fi
if [[ "${display_device,,}" == "0x744c" || -z "$display_device" ]]; then
  echo "renderD129 is not a separate display GPU (device=$display_device)" >&2
  exit 2
fi
rocminfo_env=$(env -u HIP_VISIBLE_DEVICES /opt/rocm/bin/rocminfo) || {
  echo "rocminfo failed" >&2
  exit 2
}
first_gpu=
block=
flush_gpu_block() {
  if [[ "$block" == *"Device Type:"*"GPU"* && -z "$first_gpu" ]]; then
    first_gpu=$block
  fi
  block=
}
while IFS= read -r line || [[ -n "$line" ]]; do
  if [[ "$line" == *"*******"* ]]; then
    flush_gpu_block
  else
    block+="$line"$'\n'
  fi
done <<< "$rocminfo_env"
flush_gpu_block
if [[ -z "$first_gpu" || "$first_gpu" != *"gfx1100"* || "${first_gpu,,}" != *"0x744c"* ]]; then
  echo "rocminfo first GPU is not the 7900 XT gfx1100 Chip ID 0x744c" >&2
  exit 2
fi
if [[ "$first_gpu" == *"gfx1103"* || "$first_gpu" == *"780M"* ]]; then
  echo "rocminfo first GPU looks like the display device" >&2
  exit 2
fi
printf '%s\n' \
  "HIP_VISIBLE_DEVICES=0" \
  "renderD128" \
  "vendor $vendor" \
  "device $device" \
  "pci $pci" \
  "1002:744C" \
  "Device Type: GPU" \
  "gfx1100" \
  "Chip ID: 0x744c" \
  "display_device $display_device"

repo=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
here=$(dirname "$0")
sample="$repo/src/apps/reference_apps/deepstream-tracker-3d"
config="$sample/configs/deepstream_app_source1_3d_tracking.txt"
root=$(mktemp -d "${TMPDIR:-/tmp}/issue467-sample-XXXXXX")
prov=$(mktemp "${TMPDIR:-/tmp}/issue467-provenance-XXXXXX.json")
status=$(mktemp "${TMPDIR:-/tmp}/issue467-sv3dt-XXXXXX.json")
rm -f "$prov" "$status"
cleanup() {
  mkdir -p "${ISSUE467_KEEP:-/tmp}"
  cp -a "$sample/configs"/track_dump_*.txt "${ISSUE467_KEEP:-/tmp}/" 2>/dev/null || true
  rm -f "$sample/configs"/track_dump_*.txt "$sample/configs/out.mp4"
  rm -rf "$sample/configs/track_results"
  rm -rf "$root"
  rm -f "$prov" "$status"
}
trap cleanup EXIT

mkdir -p "$root/lib" \
  "$root/sources/apps/sample_apps/deepstream-tracker-3d/configs" \
  "$root/samples/models/Tracker"
ln -s "$tracker_so" "$root/lib/libnvds_nvmultiobjecttracker.so"
ln -s "$sample/configs/camInfo.yml" \
  "$root/sources/apps/sample_apps/deepstream-tracker-3d/configs/camInfo.yml"
ln -s "$repo/tests/fixtures/issue_467/models/resnet50_market1501.etlt" \
  "$root/samples/models/Tracker/resnet50_market1501.etlt"
ln -s "$repo/tests/fixtures/issue_467/models/resnet50_market1501.etlt_b100_gpu0_fp16.engine" \
  "$root/samples/models/Tracker/resnet50_market1501.etlt_b100_gpu0_fp16.engine"
ln -s "$repo/tests/fixtures/issue_467/models/bodypose3dnet_accuracy.onnx" \
  "$root/samples/models/Tracker/bodypose3dnet_accuracy.onnx"
ln -s "$repo/tests/fixtures/issue_467/models/bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine" \
  "$root/samples/models/Tracker/bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine"

export GST_PLUGIN_PATH="$plugin_dir${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
export LD_LIBRARY_PATH="/opt/rocm/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export MAINSTREAM_SAMPLE_ROOT="$root"
export ISSUE_467_ENABLE_HARDWARE=1
export ISSUE467_PROVENANCE="$prov"
export ISSUE467_SV3DT_STATUS="$status"
unset HIP_VISIBLE_DEVICES DISPLAY WAYLAND_DISPLAY

python3 "$here/trace_observer.py" "$app" "$config" "$sample" "$metadata_tap"
