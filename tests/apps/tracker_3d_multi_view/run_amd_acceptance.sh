#!/usr/bin/env bash
# shellcheck shell=bash
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0
# Unmodified four-camera MV3DT through deepstream-test5-app and local Kafka.

set -euo pipefail

if [[ "${TRACKER_3D_MULTI_VIEW_ENABLE_AMD:-}" != "1" ]]; then
  echo "SKIP: AMD four-camera MV3DT acceptance requires TRACKER_3D_MULTI_VIEW_ENABLE_AMD=1"
  exit 0
fi
if [[ $# -ne 8 ]]; then
  echo "usage: $0 APP TRACKER_SO PLUGIN_DIR MEGA_SO PARSER_SO CV2_SO CONSUMER PB_SELFTEST" >&2
  exit 2
fi
if [[ -n "${HIP_VISIBLE_DEVICES:-}" ]]; then
  echo "refusing: HIP_VISIBLE_DEVICES is set on the acceptance parent" >&2
  exit 2
fi

app=$1
tracker_so=$2
plugin_dir=$3
mega_so=$4
parser_so=$5
cv2_so=$6
consumer=$7
pb_selftest=$8
for readable in "$app" "$tracker_so" "$mega_so" "$parser_so" "$cv2_so" "$consumer" "$pb_selftest"; do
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
sample="$repo/src/apps/reference_apps/deepstream-tracker-3d-multi-view"
dataset="$repo/tests/fixtures/tracker_3d_multi_view/open"
detector="$dataset/models/peoplenet_transformer_model_op17.onnx"
pose="$dataset/models/bodypose3dnet_accuracy.onnx"
pose_engine="$dataset/models/bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine"
labels="$sample/models/PeopleNetTransformer/detector_labels.txt"
manifest="$repo/tests/fixtures/tracker_3d_multi_view/manifest.json"
kafka_home=/tmp/tracker_3d_multi_view-kafka/kafka_2.13-3.9.1
java_home=/home/jonas/.local/share/jdk-17.0.20.1+1-jre
scratch=${TRACKER_3D_MULTI_VIEW_SCRATCH:-${TMPDIR:-/tmp}}
mkdir -p "$scratch"
run=$(mktemp -d "$scratch/tracker_3d_multi_view-run-XXXXXX")

port_open() {
  timeout 1 bash -c 'echo >/dev/tcp/127.0.0.1/9092' >/dev/null 2>&1
}

cleanup() {
  if [[ -f "$run/consumer.pid" ]]; then
    kill "$(cat "$run/consumer.pid")" >/dev/null 2>&1 || true
  fi
  if [[ -f "$run/kafka.pid" ]]; then
    kill -- "-$(cat "$run/kafka.pid")" >/dev/null 2>&1 || true
    wait "$(cat "$run/kafka.pid")" >/dev/null 2>&1 || true
  fi
}
trap cleanup EXIT

[[ -r "$detector" && -r "$pose" && -r "$pose_engine" && -r "$labels" ]] || {
  echo "open dataset or model is absent" >&2
  exit 2
}
if port_open; then
  echo "refusing: localhost:9092 is already open" >&2
  exit 2
fi

export JAVA_HOME="$java_home"
export PATH="$JAVA_HOME/bin:$PATH"
sed "s|^log.dirs=.*|log.dirs=$run/kraft-logs|" \
  "$kafka_home/config/kraft/server.properties" > "$run/server.properties"
cluster=$("$kafka_home/bin/kafka-storage.sh" random-uuid)
"$kafka_home/bin/kafka-storage.sh" format -t "$cluster" -c "$run/server.properties" >/dev/null
setsid "$kafka_home/bin/kafka-server-start.sh" "$run/server.properties" \
  >"$run/kafka.log" 2>&1 &
echo $! > "$run/kafka.pid"
ready=0
for _ in $(seq 1 60); do
  if port_open; then
    ready=1
    break
  fi
  sleep 1
done
[[ "$ready" == 1 ]] || { echo "kafka did not listen on localhost:9092" >&2; tail -40 "$run/kafka.log" >&2; exit 1; }
"$kafka_home/bin/kafka-topics.sh" --create --topic mv3dt --bootstrap-server localhost:9092 \
  --partitions 1 --replication-factor 1 >/dev/null

"$pb_selftest" > "$run/pb.bin"
PYTHONPATH="$sample/utils" python3 - "$run/pb.bin" <<'PY'
import sys
from pathlib import Path
from google.protobuf.json_format import MessageToDict
from schema_pb2 import Frame
frame = Frame()
frame.ParseFromString(Path(sys.argv[1]).read_bytes())
decoded = MessageToDict(frame)
coords = decoded["objects"][0]["bbox3d"]["coordinates"]
ok = (decoded["id"] == "7" and decoded["sensorId"] == "Camera1"
      and decoded["objects"][0]["id"] == "3" and decoded["objects"][0]["type"] == "Person"
      and abs(coords[0] - 1.25) < 1e-5 and abs(coords[1] + 2.5) < 1e-5 and coords[2] == 0)
if not ok:
    raise SystemExit(f"protobuf self-test mismatch: {decoded}")
print("PB_SELFTEST_OK")
PY

ws=$run/workspace
sample_root=$run/sample-root
mkdir -p "$ws/inputs" "$ws/models/PeopleNetTransformer/custom_parser" \
  "$ws/models/BodyPose3DNet" "$sample_root/lib" "$run/out" "$run/payloads"
ln -s "$dataset/videos" "$ws/inputs/videos"
ln -s "$dataset/camInfo" "$ws/inputs/camInfo"
ln -s "$detector" "$ws/models/PeopleNetTransformer/peoplenet_transformer_model_op17.onnx"
ln -s "$labels" "$ws/models/PeopleNetTransformer/detector_labels.txt"
ln -s "$parser_so" "$ws/models/PeopleNetTransformer/custom_parser/libnvds_infercustomparser_tao.so"
ln -s "$pose" "$ws/models/BodyPose3DNet/bodypose3dnet_accuracy.onnx"
ln -s "$pose_engine" "$ws/models/BodyPose3DNet/bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine"
ln -s "$tracker_so" "$sample_root/lib/libnvds_nvmultiobjecttracker.so"
ln -s "$mega_so" "$sample_root/lib/libnvds_msgconv_mega.so"

(
  cd "$sample"
  PYTHONPATH="$(dirname "$cv2_so")" python3 utils/deepstream_auto_configurator.py \
    --dataset-dir "$dataset" \
    --output-dir "$run/out" \
    --enable-osd \
    --enable-msg-broker \
    --detector-config=config_pgie.txt \
    --tracker-config=config_tracker.yml \
    --config-overrides=override_tracker_4cam.yml
)

rm -f "$run/consumer.done"
"$consumer" localhost:9092 mv3dt "$run/payloads" 3000 "$run/consumer.done" \
  >"$run/consumer.log" 2>&1 &
echo $! > "$run/consumer.pid"
sleep 1

export GST_PLUGIN_PATH="$plugin_dir${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
export LD_LIBRARY_PATH="/opt/rocm/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export MAINSTREAM_SAMPLE_ROOT="$sample_root"
export MAINSTREAM_WORKSPACE="$ws"
export MAINSTREAM_MV3DT_EOS=1
unset DISPLAY WAYLAND_DISPLAY
set +e
HIP_VISIBLE_DEVICES=0 "$app" -c "$run/out/config_deepstream.txt" >"$run/app.log" 2>&1
app_rc=$?
set -e
touch "$run/consumer.done"
wait "$(cat "$run/consumer.pid")" || true

PYTHONPATH="$sample/utils:$here" python3 "$here/collect_evidence.py" \
  "$manifest" "$dataset" "$detector" "$pose" "$run/app.log" "$run/payloads" "$app_rc" \
  "$run/evidence.json"
python3 "$here/verify.py" "$manifest" "$run/evidence.json"
echo "APP_EXIT:$app_rc"
