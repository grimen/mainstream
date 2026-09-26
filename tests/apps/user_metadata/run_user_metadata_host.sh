#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Run the unmodified DeepStream sample on a generated H.264 clip, then check
# every frame's upstream/downstream payload and link-observed release callback.
set -eu

if [ "$#" -ne 4 ]; then
    echo "usage: $0 BINARY PLUGIN_DIR PARSER_STUB_DIR CHECKER" >&2
    exit 2
fi
BIN=$1
PLUGIN_DIR=$2
STUB_DIR=$3
CHECKER=$4

fail() { echo "FAIL: $*" >&2; exit 1; }
skip() { echo "SKIP: $*"; exit 0; }

[ -x "$BIN" ] || fail "binary not executable: $BIN"
[ -d "$PLUGIN_DIR" ] || fail "GST plugin dir missing: $PLUGIN_DIR"
[ -f "$CHECKER" ] || fail "metadata checker missing: $CHECKER"
command -v python3 >/dev/null 2>&1 || skip "python3 unavailable"
command -v gst-inspect-1.0 >/dev/null 2>&1 || skip "GStreamer runtime unavailable"

work=$(mktemp -d "${TMPDIR:-/tmp}/user-metadata.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM

# Keep system filesrc and parser paths. Add the parser stand-in only if the
# system does not provide h264parse (as with sample_test1's host harness).
GST_PLUGIN_PATH=$PLUGIN_DIR
if ! GST_PLUGIN_PATH='' gst-inspect-1.0 h264parse >/dev/null 2>&1; then
    [ -d "$STUB_DIR" ] || skip "h264parse and parser stand-in unavailable"
    GST_PLUGIN_PATH=$PLUGIN_DIR:$STUB_DIR
fi
export GST_PLUGIN_PATH
export GST_REGISTRY=$work/registry.bin

for factory in filesrc h264parse nvv4l2decoder nvstreammux nvinfer nvvideoconvert nvdsosd nveglglessink; do
    if ! gst-inspect-1.0 "$factory" >/dev/null 2>&1; then
        skip "optional GStreamer factory $factory unavailable"
    fi
done

# The app uses a fixed relative config basename. A missing model selects this
# runtime's dummy nvinfer passthrough; metadata behavior is independent of boxes.
cat >"$work/dsmeta_pgie_config.txt" <<'EOF'
[property]
gpu-id=0
net-scale-factor=0.00392156862745098
onnx-file=missing.onnx
batch-size=1
network-mode=2
num-detected-classes=4
interval=0
gie-unique-id=1
cluster-mode=2

[class-attrs-all]
pre-cluster-threshold=0.2
topk=20
nms-iou-threshold=0.5
EOF

FRAMES=8
if command -v ffmpeg >/dev/null 2>&1 &&
    ffmpeg -y -hide_banner -loglevel error -f lavfi -i testsrc=size=320x240:rate=30 \
        -frames:v "$FRAMES" -an -c:v libx264 -preset ultrafast -tune zerolatency \
        -bf 0 -pix_fmt yuv420p -f h264 "$work/stream.h264" >"$work/gen.log" 2>&1 &&
    [ -s "$work/stream.h264" ]; then
    echo "user-metadata: generated $FRAMES H.264 frames with ffmpeg"
elif command -v gst-launch-1.0 >/dev/null 2>&1 &&
    gst-inspect-1.0 x264enc >/dev/null 2>&1 &&
    gst-launch-1.0 -q videotestsrc num-buffers=$FRAMES pattern=ball ! \
        "video/x-raw,format=I420,width=320,height=240,framerate=30/1" ! \
        x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true \
        bframes=0 key-int-max=$FRAMES ! \
        "video/x-h264,stream-format=byte-stream" ! \
        filesink location="$work/stream.h264" >"$work/gen.log" 2>&1 &&
    [ -s "$work/stream.h264" ]; then
    echo "user-metadata: generated $FRAMES H.264 frames with x264enc"
else
    skip "H.264 encoder unavailable (need ffmpeg/libx264 or GStreamer x264enc)"
fi

# This sample chooses nveglglessink on the CPU CUDA stand-in. Its headless
# backend is fakesink; a real display must not be required in cpu-ci.
unset DISPLAY || true
unset WAYLAND_DISPLAY || true
set +e
if command -v timeout >/dev/null 2>&1; then
    (cd "$work" && timeout -k 5 60 "$BIN" stream.h264) >"$work/run.log" 2>&1
    rc=$?
else
    (cd "$work" && "$BIN" stream.h264) >"$work/run.log" 2>&1
    rc=$?
fi
set -e
cat "$work/run.log"
[ "$rc" -eq 0 ] || fail "app exited with code $rc"
python3 "$CHECKER" "$work/run.log"
