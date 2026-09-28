#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Generated-clip acceptance for the unchanged deepstream-image-meta-test source.
set -eu

[ "$#" -eq 3 ] || { echo "usage: $0 BINARY PLUGIN_DIR PARSER_LIB" >&2; exit 2; }
binary=$1
plugins=$2
parser=$3
work=$(mktemp -d "${TMPDIR:-/tmp}/obj-encode-sample.XXXXXX")
trap 'rm -rf "$work"' EXIT
fail() { echo "FAIL object JPEG sample: $*" >&2; exit 1; }

for element in videotestsrc x264enc h264parse mp4mux uridecodebin jpegdec; do
    GST_PLUGIN_PATH='' gst-inspect-1.0 "$element" >/dev/null 2>&1 ||
        fail "missing GStreamer element $element"
done
GST_PLUGIN_PATH='' gst-launch-1.0 -q videotestsrc num-buffers=12 pattern=ball ! \
    'video/x-raw,format=I420,width=320,height=240,framerate=30/1' ! \
    x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=12 ! \
    h264parse ! mp4mux ! filesink location="$work/clip.mp4" || fail 'clip generation'
[ -s "$work/clip.mp4" ] || fail 'clip empty'

cat >"$work/ds_image_meta_pgie_config.txt" <<EOF
[property]
gpu-id=0
net-scale-factor=0.00392156862745098
infer-dims=3;240;320
batch-size=1
process-mode=1
model-color-format=0
network-mode=2
num-detected-classes=4
interval=0
gie-unique-id=1
cluster-mode=2
custom-lib-path=$parser
parse-bbox-func-name=NvDsInferParseTest3FixedBoxes
[class-attrs-all]
pre-cluster-threshold=0.2
topk=20
nms-iou-threshold=0.5
EOF

unset DISPLAY WAYLAND_DISPLAY
export MAINSTREAM_CPU_NVMM_ALIAS=1
export GST_PLUGIN_PATH="$plugins${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"
export GST_REGISTRY="$work/registry.bin"
(cd "$work" && timeout -k 5 90 "$binary" 0 "file://$work/clip.mp4") \
    >"$work/run.log" 2>&1 || { cat "$work/run.log" >&2; fail 'sample execution'; }
grep -q 'End of stream' "$work/run.log" || fail 'no EOS'
! grep -q 'Decodebin did not pick nvidia decoder plugin' "$work/run.log" ||
    fail 'decoder pad lacks NVMM'
! grep -q 'ERROR from element' "$work/run.log" || fail 'GStreamer error'
grep -q 'Frame Number = 0 Number of objects = 2' "$work/run.log" ||
    fail 'encoder probe did not receive object metadata'

python3 - "$work" <<'PY'
from pathlib import Path
import sys

work = Path(sys.argv[1])
frames = sorted(work.glob('OSD_frame_*.jpg'))
objects = sorted(work.glob('OSD_*_*.jpg'))
objects = [p for p in objects if not p.name.startswith('OSD_frame_')]
if len(frames) < 10 or len(objects) < 10:
    raise SystemExit(f'FAIL object JPEG sample: only {len(frames)} frames and {len(objects)} objects')
for path in frames + objects:
    data = path.read_bytes()
    if len(data) < 4 or not data.startswith(b'\xff\xd8') or not data.endswith(b'\xff\xd9'):
        raise SystemExit(f'FAIL object JPEG sample: invalid JPEG markers in {path.name}')
print(f'object JPEG sample: {len(frames)} frame and {len(objects)} object metadata JPEGs')
PY
for file in "$work"/OSD_frame_0_0.jpg "$work"/OSD_0_0_1_*.jpg; do
    GST_PLUGIN_PATH='' gst-launch-1.0 -q filesrc location="$file" ! jpegdec ! fakesink ||
        fail "JPEG decode: $file"
done
echo 'object JPEG generated-clip sample PASS'
