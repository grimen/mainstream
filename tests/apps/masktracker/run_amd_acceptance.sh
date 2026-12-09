#!/usr/bin/env bash
# shellcheck shell=bash
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0
# Unmodified deepstream-masktracker on the discrete GPU.

set -euo pipefail

if [[ "${MASKTRACKER_ENABLE_AMD:-}" != "1" ]]; then
  echo "SKIP: AMD MaskTracker acceptance requires MASKTRACKER_ENABLE_AMD=1"
  exit 0
fi
if [[ $# -ne 3 ]]; then
  echo "usage: $0 APP TRACKER_SO PLUGIN_DIR" >&2
  exit 2
fi
if [[ -n "${HIP_VISIBLE_DEVICES:-}" ]]; then
  echo "refusing: HIP_VISIBLE_DEVICES is set on the acceptance parent" >&2
  exit 2
fi

app=$1
tracker_so=$2
plugin_dir=$3
for readable in "$app" "$tracker_so"; do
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
clip="$repo/src/apps/reference_apps/deepstream-masktracker/streams/bodypose.mp4"
peoplenet="$repo/src/apps/reference_apps/deepstream-masktracker/models/PeopleNet/resnet34_peoplenet.onnx"
image="$repo/tests/fixtures/masktracker/sam2_image_encoder.onnx"
memory="$repo/tests/fixtures/masktracker/sam2_memory.onnx"
decoder="$repo/tests/fixtures/masktracker/sam2_mask_decoder.onnx"
redirect="$here/open_redirect.py"
observer="$here/trace_observer.py"
trace=$(mktemp "${TMPDIR:-/tmp}/masktracker-trace-XXXXXX.json")
rm -f "$trace"

export GST_PLUGIN_PATH="$plugin_dir${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
export LD_LIBRARY_PATH="/opt/rocm/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export MASKTRACKER_ENABLE_GPU=1
export MASKTRACKER_CLIP="$clip"
export MASKTRACKER_PEOPLENET_ONNX="$peoplenet"
export MASKTRACKER_SAM2_IMAGE_ONNX="$image"
export MASKTRACKER_SAM2_MEMORY_ONNX="$memory"
export MASKTRACKER_SAM2_DECODER_ONNX="$decoder"
export MASKTRACKER_TRACKER_SO="$tracker_so"
export MASKTRACKER_TRACE_OBSERVER="$observer"
export MASKTRACKER_OPEN_REDIRECT="$redirect"
export MASKTRACKER_DEEPSTREAM_APP="$app"
export MASKTRACKER_TRACE_JSON="$trace"
unset HIP_VISIBLE_DEVICES

python3 "$here/run_acceptance.py"
echo "trace $trace"
