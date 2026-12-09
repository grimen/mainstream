#!/bin/sh
# Run the unmodified action-recognition sample on the discrete GPU.
# The sample configs keep absolute NVIDIA paths, so this mounts the built
# custom library and the four clips there inside a user namespace. It does
# not edit the sample. Pass TRACE to collect the preload probe JSONL.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../../.." && pwd)
APPDIR="$ROOT/src/apps/sample_apps/deepstream-3d-action-recognition"
SO="$ROOT/build/libnvds_custom_sequence_preprocess.so"
BIN="$ROOT/build/deepstream-3d-action-recognition"
PROBE="${PROBE:-$ROOT/build/action_tensor_evidence/libaction_tensor_evidence_probe.so}"
CLIPS="${CLIPS:-$HOME/.cache/mainstream-action-clips}"
CACHE="${MAINSTREAM_MXR_CACHE:-$HOME/.cache/mainstream-mxr}"
UPPER="${UPPER:-$(mktemp -d)}"
WORK="${WORK:-$(mktemp -d)}"
export HIP_VISIBLE_DEVICES="${HIP_VISIBLE_DEVICES:-0}"
export GST_PLUGIN_PATH="$ROOT/build/gst-plugins${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
export MAINSTREAM_MXR_CACHE="$CACHE"
mkdir -p "$CACHE"
exec unshare --user --map-root-user --mount /bin/sh -c '
set -eu
mount -t overlay overlay -o lowerdir=/opt,upperdir="$1",workdir="$2" /opt
lib=/opt/nvidia/deepstream/deepstream/lib/libnvds_custom_sequence_preprocess.so
streams=/opt/nvidia/deepstream/deepstream/samples/streams
mkdir -p "$(dirname "$lib")" "$streams"
: > "$lib"
mount --bind "$3" "$lib"
i=0
for name in sample_walk.mov sample_ride_bike.mov sample_run.mov sample_push.mov; do
  : > "$streams/$name"
  mount --bind "$4/$name" "$streams/$name"
  i=$((i + 1))
done
cd "$5"
if [ -n "${TRACE:-}" ]; then
  export LD_PRELOAD="$6"
  export ACTION_TENSOR_EVIDENCE_TRACE="$TRACE"
  export ACTION_TENSOR_EVIDENCE_NONCE="${NONCE:-amd651}"
fi
exec "$7" -c deepstream_action_recognition_config.txt
' _ "$UPPER" "$WORK" "$SO" "$CLIPS" "$APPDIR" "$PROBE" "$BIN"
