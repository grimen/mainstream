#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Drive the UNMODIFIED upstream deepstream-test4 app (deepstream_test4_app.c,
# Apache-2.0) to EOS against this runtime and check what it publishes (#377).
# Usage: run_deepstream_test4_host.sh BINARY PLUGIN_DIR PARSER_LIB [STUB_DIR]
#
# Contract (DS 9.1 deepstream-test4 README + app source, not this runtime):
#   filesrc → h264parse → nvv4l2decoder → nvstreammux → nvinfer → nvvideoconvert
#     → nvdsosd → tee → { queue → nvmsgconv → nvmsgbroker ; queue → sink }
#   The app attaches NVDS_EVENT_MSG_META for the first object of every
#   frame-interval'th frame; nvmsgconv turns it into a JSON payload
#   (payload-type 0 = DeepStream schema); nvmsgbroker publishes it on topic.
#
# No broker / no weights on cpu-ci:
#   - broker: the runtime's in-process file adapter (conn-str file:<dir>,
#     one payload per line in <dir>/<topic>); no network.
#   - detector: nvinfer with no onnx-file plus a DS custom bbox parser
#     (custom-lib-path + parse-bbox-func-name, nvdsinfer_custom_impl.h) that
#     reports one fixed class-0 (Vehicle) box per frame, so the app's probe has an
#     object to turn into event meta.
#
# The app runs in its YAML mode (argv[1] = *.yml) because that is the only
# upstream entry point whose broker settings reach this runtime's nvmsgbroker
# (the CLI path's g_object_set starts with "proto-lib", which this element
# does not install, so conn-str is dropped). Harness-side config only; the
# app source is compiled as-is.
set -eu

usage() {
    echo "usage: $0 BINARY PLUGIN_DIR PARSER_LIB [STUB_DIR]" >&2
    exit 2
}

[ $# -ge 3 ] || usage
BIN=$1
PLUGIN_DIR=$2
PARSER_LIB=$3
STUB_DIR=${4:-}

# Box the fixed parser reports, in network pixels. nvinfer maps parser boxes
# network -> frame (DS: parser output is network-input pixels); infer-dims below
# pins the network to the muxer size so that mapping is 1:1.
BOX_LEFT=64
BOX_TOP=48
BOX_W=128
BOX_H=96
MUX_W=640
MUX_H=360
FRAMES=64
FRAME_INTERVAL=30
TOPIC=test4
TMO=${TEST4_HOST_TIMEOUT:-90}

if [ ! -x "$BIN" ]; then
    echo "FAIL: binary not executable: $BIN" >&2
    exit 1
fi
if [ ! -d "$PLUGIN_DIR" ]; then
    echo "FAIL: GST plugin dir missing: $PLUGIN_DIR" >&2
    exit 1
fi
if [ ! -f "$PARSER_LIB" ]; then
    echo "FAIL: custom bbox parser library missing: $PARSER_LIB" >&2
    exit 1
fi

skip() {
    echo "SKIP: $*"
    exit 0
}

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

command -v python3 >/dev/null 2>&1 || skip "python3 missing (payload JSON check)"

work=$(mktemp -d "${TMPDIR:-/tmp}/test4-host.XXXXXX")
trap 'rm -rf "$work"' EXIT

write_dummy_au() {
    # Same license-clean Annex-B AU as the nvv4l2 dummy encoder and
    # run_deepstream_test1_host.sh (not a golden). Needs nothing installed.
    python3 - "$1" "$FRAMES" <<'PY'
import sys
au = bytes(
    [
        0x00, 0x00, 0x00, 0x01, 0x09, 0xF0, 0x00, 0x00, 0x00, 0x01, 0x67, 0x42,
        0xC0, 0x0A, 0xDA, 0x05, 0x82, 0x17, 0x84, 0x42, 0x00, 0x00, 0x03, 0x00,
        0x02, 0x00, 0x00, 0x03, 0x00, 0x79, 0x08, 0x00, 0x00, 0x00, 0x01, 0x68,
        0xCE, 0x31, 0x12, 0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x80, 0x20, 0x00,
    ]
)
open(sys.argv[1], "wb").write(au * int(sys.argv[2]))
PY
}

gen_h264() {
    # Real H.264 when an encoder is installed; cpu-ci (no plugins-ugly/ffmpeg)
    # falls back to the runtime's nvv4l2h264enc, then to the dummy AU. The
    # detector is the fixed parser, so picture content does not matter.
    out=$1
    log=$2
    if command -v gst-launch-1.0 >/dev/null 2>&1; then
        if gst-launch-1.0 -q videotestsrc num-buffers=$FRAMES pattern=ball ! \
            "video/x-raw,format=NV12,width=$MUX_W,height=$MUX_H,framerate=30/1" ! \
            vah264enc ! h264parse ! "video/x-h264,stream-format=byte-stream" ! \
            filesink location="$out" >>"$log" 2>&1 && [ -s "$out" ]; then
            echo "vah264enc"
            return 0
        fi
        rm -f "$out"
        if gst-inspect-1.0 x264enc >/dev/null 2>&1 &&
            gst-launch-1.0 -q videotestsrc num-buffers=$FRAMES pattern=ball ! \
            "video/x-raw,format=I420,width=$MUX_W,height=$MUX_H,framerate=30/1" ! \
            x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true bframes=0 \
            key-int-max=15 ! "video/x-h264,stream-format=byte-stream" ! \
            filesink location="$out" >>"$log" 2>&1 && [ -s "$out" ]; then
            echo "x264enc"
            return 0
        fi
    fi
    if command -v ffmpeg >/dev/null 2>&1 &&
        ffmpeg -y -hide_banner -loglevel error -f lavfi \
            -i "testsrc=size=${MUX_W}x${MUX_H}:rate=30" -frames:v $FRAMES -an \
            -c:v libx264 -preset ultrafast -tune zerolatency -bf 0 -pix_fmt yuv420p \
            -f h264 "$out" >>"$log" 2>&1 && [ -s "$out" ]; then
        echo "ffmpeg"
        return 0
    fi
    if command -v gst-launch-1.0 >/dev/null 2>&1 &&
        GST_PLUGIN_PATH=$PLUGIN_DIR GST_REGISTRY=$work/gen-registry.bin gst-launch-1.0 -q \
            videotestsrc num-buffers=$FRAMES pattern=ball ! \
            "video/x-raw,format=NV12,width=$MUX_W,height=$MUX_H,framerate=30/1" ! \
            nvv4l2h264enc hw-encode=false ! filesink location="$out" >>"$log" 2>&1 &&
        [ -s "$out" ]; then
        echo "nvv4l2h264enc"
        return 0
    fi
    write_dummy_au "$out" && [ -s "$out" ] && echo "dummy-au"
}

if ! enc=$(gen_h264 "$work/stream.h264" "$work/gen.log"); then
    cat "$work/gen.log" >&2 2>/dev/null || true
    fail "could not produce stream.h264"
fi
echo "test4-host: H.264 $(wc -c <"$work/stream.h264") bytes via $enc"

# DS trafficcamnet label order (class 0 Car = app's PGIE_CLASS_ID_VEHICLE).
printf 'Car\nBicycle\nPerson\nRoadsign\n' >"$work/labels.txt"

# Upstream dstest4_pgie_config.txt shape, model swapped for the fixed parser.
cat >"$work/dstest4_pgie_config.txt" <<EOF
[property]
gpu-id=0
net-scale-factor=0.00392156862745098
infer-dims=3;$MUX_H;$MUX_W
labelfile-path=labels.txt
batch-size=1
network-mode=2
num-detected-classes=4
interval=0
process-mode=1
model-color-format=0
gie-unique-id=1
cluster-mode=2
custom-lib-path=$PARSER_LIB
parse-bbox-func-name=NvDsInferParseTest4FixedBox

[class-attrs-all]
pre-cluster-threshold=0.2
topk=20
nms-iou-threshold=0.5
EOF

# The app sets msgconv "config" to this basename (cwd-relative) in YAML mode.
cp "$(dirname "$0")/../../../src/apps/sample_apps/deepstream-test4/dstest4_msgconv_config.yml" \
    "$work/" 2>/dev/null || true

# Upstream dstest4_config.yml keys, with three documented departures (#377
# follow-ups; drop each once the runtime is fixed):
#   - proto-lib omitted: no dlopen-able adapter .so exists and nvmsgbroker
#     installs no proto-lib property (the parser skips unknown keys anyway).
#   - sync: false/true instead of upstream 0/1: nvds_yml_parser rejects 0/1
#     for boolean properties ("Error in parsing configuration file.").
#   - dummy: false is a key only this runtime has: its nvmsgbroker defaults to
#     publishing a 6-byte "dummy" stub instead of the payload meta.
mkdir -p "$work/broker"
cat >"$work/dstest4_config.yml" <<EOF
source:
  location: stream.h264

streammux:
  batch-size: 1
  batched-push-timeout: 40000
  width: $MUX_W
  height: $MUX_H

msgconv:
  payload-type: 0
  msg2p-newapi: 0
  frame-interval: $FRAME_INTERVAL

msgbroker:
  conn-str: file:$work/broker
  topic: $TOPIC
  sync: false
  dummy: false

sink:
  sync: true

primary-gie:
  plugin-type: 0
  config-file-path: dstest4_pgie_config.txt
EOF

# Force nveglglessink's fakesink backend (no display on cpu-ci).
unset DISPLAY || true
unset WAYLAND_DISPLAY || true

# Same plugin-path rules as run_deepstream_test1_host.sh: keep the system
# path (filesrc/tee/queue), prepend ours, add the h264parse stub only when
# the system factory is absent.
GST_PLUGIN_PATH=$PLUGIN_DIR
if ! GST_PLUGIN_PATH='' gst-inspect-1.0 h264parse >/dev/null 2>&1; then
    if [ -n "$STUB_DIR" ] && [ -d "$STUB_DIR" ]; then
        GST_PLUGIN_PATH=$PLUGIN_DIR:$STUB_DIR
        echo "test4-host: system h264parse missing; using stub in $STUB_DIR"
    fi
fi
export GST_PLUGIN_PATH
export GST_REGISTRY=$work/registry.bin

runlog=$work/run.log
set +e
if command -v timeout >/dev/null 2>&1; then
    (cd "$work" && timeout -k 5 "$TMO" "$BIN" dstest4_config.yml) >"$runlog" 2>&1
    rc=$?
else
    (cd "$work" && "$BIN" dstest4_config.yml) >"$runlog" 2>&1
    rc=$?
fi
set -e
cat "$runlog"

[ "$rc" -ne 124 ] || fail "unmodified deepstream-test4 timed out (${TMO}s)"
! grep -q "One element could not be created" "$runlog" || fail "element factory missing"
! grep -q "Error in parsing configuration file" "$runlog" || fail "YAML config parse error"
! grep -q "Elements could not be linked" "$runlog" || fail "elements could not be linked"
! grep -q "Unable to create context" "$runlog" || fail "nvds_obj_enc_create_context returned NULL"
! grep -q "ERROR from element" "$runlog" || fail "pipeline ERROR (app still returns 0)"
grep -q "End of stream" "$runlog" || fail "app did not print End of stream (rc=$rc)"
[ "$rc" -eq 0 ] || fail "app exited rc=$rc after EOS"

# The app's own per-frame print: the detector object reached the OSD probe
# (which is where the event meta is attached).
max_vehicles=$(awk '/Vehicle Count = / {
        for (i = 1; i <= NF; i++)
            if ($i == "Vehicle" && $(i + 1) == "Count" && $(i + 3) + 0 > m) m = $(i + 3) + 0
    } END { print m + 0 }' "$runlog")
frames_seen=$(grep -c "^Frame Number = " "$runlog" || true)
echo "test4-host: frames through OSD probe = $frames_seen, max Vehicle Count = $max_vehicles"
[ "$frames_seen" -gt 0 ] || fail "no frame reached the app's OSD probe"
[ "$max_vehicles" -ge 1 ] || fail "no Vehicle object reached the app's OSD probe"

payload_file=$work/broker/$TOPIC
[ -s "$payload_file" ] || fail "nothing published to $payload_file (topic $TOPIC)"

# Each published message must be a JSON object (not the broker's "dummy" stub).
# The schema serializer may pretty-print an object across several lines,
# and at least one must carry the detector box the app copied into
# NvDsEventMsgMeta.bbox. DS schema: object.bbox.{topleftx,toplefty,
# bottomrightx,bottomrighty}; minimal/flat: bbox.{left,top,width,height}.
python3 - "$payload_file" "$BOX_LEFT" "$BOX_TOP" "$BOX_W" "$BOX_H" <<'PY'
import json
import sys

path, left, top, w, h = sys.argv[1], *map(float, sys.argv[2:6])
want = (left, top, left + w, top + h)
tol = 2.0


def boxes(node):
    if isinstance(node, dict):
        if all(k in node for k in ("topleftx", "toplefty", "bottomrightx", "bottomrighty")):
            yield tuple(float(node[k]) for k in
                        ("topleftx", "toplefty", "bottomrightx", "bottomrighty"))
        if all(k in node for k in ("left", "top", "width", "height")):
            yield (float(node["left"]), float(node["top"]),
                   float(node["left"]) + float(node["width"]),
                   float(node["top"]) + float(node["height"]))
        for v in node.values():
            yield from boxes(v)
    elif isinstance(node, list):
        for v in node:
            yield from boxes(v)


raw = open(path, "rb").read().decode("utf-8").replace("\0", "")
decoder = json.JSONDecoder()
objects = []
bad = 0
hit = 0
pos = 0
while pos < len(raw):
    while pos < len(raw) and raw[pos].isspace():
        pos += 1
    if pos == len(raw):
        break
    try:
        obj, pos = decoder.raw_decode(raw, pos)
    except ValueError as e:
        print(f"payload[{len(objects)}] not JSON ({e}): {raw[pos:pos + 80]!r}", file=sys.stderr)
        bad += 1
        break
    if not isinstance(obj, dict):
        print(f"payload[{len(objects)}] JSON but not an object", file=sys.stderr)
        bad += 1
        continue
    objects.append(obj)
    if any(all(abs(a - b) <= tol for a, b in zip(bx, want)) for bx in boxes(obj)):
        hit += 1
print(f"test4-host: {len(objects)} payload(s) on topic, {hit} carry the detector box")
if objects:
    print("test4-host: first payload: " + json.dumps(objects[0])[:400])
if not objects:
    sys.exit("FAIL: no payload objects")
if bad:
    sys.exit(f"FAIL: {bad} published message(s) are not JSON objects")
if not hit:
    sys.exit(f"FAIL: no payload carries bbox {want} (±{tol})")
PY

echo "PASS: unmodified deepstream-test4 reached EOS and published JSON payloads"
exit 0
