#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# End-to-end contract from #438 and the shipped config_nvdsanalytics.txt.
# Source is NVIDIA's sample with tracked CPU-only host patch 0005.
set -eu
[ "$#" -eq 4 ] || { echo "usage: $0 BINARY PLUGIN_DIR PARSER_LIB APP_DIR" >&2; exit 2; }
BIN=$1
PLUGIN_DIR=$2
PARSER_LIB=$3
APP_DIR=$4

fail() { echo "FAIL: $*" >&2; exit 1; }
skip() { echo "SKIP: $*"; exit 0; }
[ -x "$BIN" ] || fail "app executable missing"
[ -f "$PARSER_LIB" ] || fail "fixed detector missing"
[ -f "$APP_DIR/config_nvdsanalytics.txt" ] || fail "shipped analytics config missing"
command -v gst-inspect-1.0 >/dev/null 2>&1 || skip "gst-inspect-1.0 missing"
command -v gst-launch-1.0 >/dev/null 2>&1 || skip "gst-launch-1.0 missing"
command -v python3 >/dev/null 2>&1 || skip "python3 missing"
for f in videotestsrc x264enc h264parse mp4mux qtdemux uridecodebin; do
    GST_PLUGIN_PATH='' gst-inspect-1.0 "$f" >/dev/null 2>&1 ||
        skip "optional system GStreamer factory $f missing"
done
for f in nvstreammux nvinfer nvtracker nvdsanalytics nvmultistreamtiler nvvideoconvert nvdsosd nveglglessink; do
    GST_PLUGIN_PATH=$PLUGIN_DIR gst-inspect-1.0 "$f" >/dev/null 2>&1 ||
        fail "mainstream factory $f missing"
done

work=$(mktemp -d "${TMPDIR:-/tmp}/nvdsanalytics-host.XXXXXX")
trap 'rm -rf "$work"' EXIT
unset DISPLAY || true
unset WAYLAND_DISPLAY || true
export GST_REGISTRY=$work/registry.bin

# Independent generated H.264 clips; picture content does not determine boxes.
for i in 0 1; do
    GST_PLUGIN_PATH='' gst-launch-1.0 -q videotestsrc num-buffers=24 pattern=ball ! \
        'video/x-raw,format=I420,width=640,height=360,framerate=30/1' ! \
        x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=12 ! \
        h264parse ! mp4mux ! filesink location="$work/stream$i.mp4" \
        >"$work/gen$i.log" 2>&1 || {
            cat "$work/gen$i.log" >&2
            fail "clip $i generation failed"
        }
    [ -s "$work/stream$i.mp4" ] || fail "clip $i empty"
done

cp "$APP_DIR/config_nvdsanalytics.txt" "$work/config_nvdsanalytics.txt"
printf 'Car\nBicycle\nPerson\nRoadsign\n' >"$work/labels.txt"
cat >"$work/nvdsanalytics_pgie_config.txt" <<EOF_CONFIG
[property]
gpu-id=0
net-scale-factor=0.00392156862745098
infer-dims=3;1080;1920
labelfile-path=labels.txt
batch-size=2
process-mode=1
model-color-format=0
network-mode=2
num-detected-classes=4
interval=0
gie-unique-id=1
cluster-mode=2
custom-lib-path=$PARSER_LIB
parse-bbox-func-name=NvDsInferParseAnalyticsHostBoxes

[class-attrs-all]
pre-cluster-threshold=0.2
topk=20
nms-iou-threshold=0.5
EOF_CONFIG

export GST_PLUGIN_PATH=$PLUGIN_DIR
export GST_DEBUG_NO_COLOR=1
set +e
(
    cd "$work"
    timeout -k 5 120 "$BIN" "file://$work/stream0.mp4" "file://$work/stream1.mp4"
) >"$work/run.log" 2>&1
rc=$?
set -e
cat "$work/run.log"
[ "$rc" -eq 0 ] || fail "sample exit status $rc"
! grep -q 'ERROR from element' "$work/run.log" || fail "pipeline ERROR (sample exits 0 on errors)"
! grep -q 'Decodebin did not pick nvidia decoder plugin' "$work/run.log" || fail "decoder did not negotiate NVMM"
grep -q 'End of stream' "$work/run.log" || fail "sample did not reach EOS"

# The app reports its analytics user metadata from the nvdsanalytics src pad.
# Stream 0 must see ROI objects and a vehicle crossing the Exit line;
# stream 1's overcrowding status must transition from true to false.
python3 - "$work/run.log" <<'PY'
import re
import sys
text = open(sys.argv[1], encoding="utf-8", errors="replace").read()
lines = [line for line in text.splitlines() if line.startswith("Frame Number = ")]
if len(lines) < 20:
    raise SystemExit(f"FAIL: only {len(lines)} frame metadata lines")
stream0 = [line for line in lines if "of Stream = 0," in line]
stream1 = [line for line in lines if "of Stream = 1," in line]
if len(stream0) < 8 or len(stream1) < 8:
    raise SystemExit(f"FAIL: frame metadata by stream: {len(stream0)}, {len(stream1)}")
roi = [int(v) for line in stream0 for v in re.findall(r"Objs in ROI RF = (\d+)", line)]
lc = [int(v) for line in stream0 for v in re.findall(r"LineCrossing Cumulative Exit = (\d+)", line)]
oc = [int(v) for line in stream1 for v in re.findall(r"Overcrowding status OC = (\d+)", line)]
if not roi or max(roi) < 4:
    raise SystemExit(f"FAIL: stream-0 ROI count never reached 4: {roi}")
if not lc or max(lc) < 1:
    raise SystemExit(f"FAIL: stream-0 Exit line never crossed: {lc}")
if 1 not in oc or 0 not in oc or oc.index(1) >= oc.index(0):
    raise SystemExit(f"FAIL: stream-1 overcrowding did not toggle true→false: {oc}")
print(f"analytics-host: stream frames={len(stream0)}/{len(stream1)}, "
      f"ROI max={max(roi)}, Exit cumulative={max(lc)}, OC={oc}")
PY
