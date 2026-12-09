#!/usr/bin/env bash
# shellcheck shell=bash
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0
# Both parallel-inference variants, serially, on the discrete GPU.

set -euo pipefail

if [[ "${PARALLEL_INFERENCE_ENABLE_AMD:-}" != "1" ]]; then
  echo "SKIP: AMD parallel-inference acceptance requires PARALLEL_INFERENCE_ENABLE_AMD=1"
  exit 0
fi
if [[ $# -ne 4 ]]; then
  echo "usage: $0 APP VERIFIER PARSER_SO PLUGIN_DIR" >&2
  exit 2
fi
if [[ -n "${HIP_VISIBLE_DEVICES:-}" ]]; then
  echo "refusing: HIP_VISIBLE_DEVICES is set on the acceptance parent" >&2
  exit 2
fi

app=$1
verifier=$2
parser_so=$3
plugin_dir=$4
for executable in "$app" "$verifier"; do
  [[ -x "$executable" ]] || { echo "required executable is absent: $executable" >&2; exit 2; }
done
[[ -r "$parser_so" ]] || { echo "required input is absent: $parser_so" >&2; exit 2; }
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
# rocminfo prints "Chip ID: 29772(0x744c)", and the first Name line is the
# CPU. The first Device Type GPU agent must be the discrete 7900 XT.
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
sample="$repo/tests/apps/parallel_inference/sample_1080p_h264.mp4"
[[ -r "$sample" ]] || { echo "pinned sample is absent: $sample" >&2; exit 2; }
parser_dest="$repo/src/apps/reference_apps/deepstream_parallel_inference_app/tritonclient/sample/gst-plugins/gst-nvinferserver/nvdsinfer_custom_impl_Yolo/libnvdsinfer_custom_impl_Yolo.so"
client_engines=(
  "$repo/src/apps/reference_apps/deepstream_parallel_inference_app/tritonserver/models/yolov4/1/yolov4_-1_3_416_416_dynamic.onnx.nms.onnx_b4_gpu0_fp16.engine"
  "$repo/src/apps/reference_apps/deepstream_parallel_inference_app/tritonserver/models/bodypose2d/1/model.onnx_b4_gpu0_fp16.engine"
)
rm -f "${client_engines[@]}"
mkdir -p "$(dirname "$parser_dest")"
cp -f "$parser_so" "$parser_dest"
trap 'rm -f "$parser_dest" "${client_engines[@]}"' EXIT

export GST_PLUGIN_PATH="$plugin_dir${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
export LD_LIBRARY_PATH="/opt/rocm/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export MAINSTREAM_PARALLEL_INFERENCE_HARDWARE_ACCEPTANCE=I_UNDERSTAND_THIS_RUN_USES_HARDWARE
export PARALLEL_INFERENCE_SAMPLE_MP4="$sample"
unset HIP_VISIBLE_DEVICES

here=$(dirname "$0")
client_config="$repo/src/apps/reference_apps/deepstream_parallel_inference_app/tritonclient/sample/configs/apps/bodypose_yolo/source4_1080p_dec_parallel_infer.yml"
server_config="$repo/src/apps/reference_apps/deepstream_parallel_inference_app/tritonclient/sample/configs/apps/vehicle_lpr_analytic/source4_1080p_dec_parallel_infer.yml"
"$here/run_hardware_acceptance.sh" tritonclient "$app" "$client_config" \
  "$here/client.hardware.contract.tsv" "$repo" "$verifier"
"$here/run_hardware_acceptance.sh" tritonserver "$app" "$server_config" \
  "$here/server.hardware.contract.tsv" "$repo" "$verifier"
echo "PASS: both parallel-inference variants reached EOS"
