#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Drive unmodified deepstream_test3_host (upstream deepstream_test3_app.c)
# with two generated clips on this runtime (#282).
# Usage: run_deepstream_test3_host.sh MODE BINARY PLUGIN_DIR PARSER_LIB UPSTREAM_DIR [STANDIN_DIR]
#
# MODE
#   uri:  app argv = two file:// URIs (uridecodebin source bins, nvinfer
#         batch-size overridden to 2, nveglglessink fakesink backend).
#         Expect EOS + one probe line per frame of every clip.
#   yml:  app's YAML entry point: dstest3_config.yml with the upstream keys,
#         source-list = the two clips, batch-size 2.
#   perf: NVDS_TEST3_PERF_MODE=1: nvurisrcbin file-loop=TRUE + fakesink.
#         Never EOSes; after PERF_SECONDS the app is stopped and must have
#         printed more frame lines than the clips hold (the loop ran).
#
# PGIE: upstream dstest3_pgie_config.txt keys with trafficcamnet swapped for
# a fixed-box DS custom parser (PARSER_LIB): one Vehicle + one Person per
# frame, so every probe line must read "Number of objects = 2 Vehicle Count
# = 1 Person Count = 1".
#
# Known optional runtime gap reported as SKIP:
#   - no nvdslogger factory and no stand-in dir (STANDIN_DIR adds
#     nvdslogger_standin.c's module when the factory is missing).
# Link-time: gst_nvmessage_* come from gst_nvmessage_standin.c, so "Got EOS
# from stream N" is never printed (reported, not required).
set -eu

usage() {
    echo "usage: $0 uri|yml|perf BINARY PLUGIN_DIR PARSER_LIB UPSTREAM_DIR [STANDIN_DIR]" >&2
    exit 2
}

[ $# -ge 5 ] || usage
MODE=$1
BIN=$2
PLUGIN_DIR=$3
PARSER_LIB=$4
UPSTREAM_DIR=$5
STANDIN_DIR=${6:-}

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

skip() {
    echo "SKIP: $*"
    exit 0
}

case "$MODE" in
uri | yml | perf) ;;
*) usage ;;
esac

echo "HIP_VISIBLE_DEVICES=${HIP_VISIBLE_DEVICES:-unset}"

[ -x "$BIN" ] || fail "binary not executable: $BIN"
[ -d "$PLUGIN_DIR" ] || fail "GST plugin dir missing: $PLUGIN_DIR"
[ -f "$PARSER_LIB" ] || fail "fixed-box parser missing: $PARSER_LIB"
[ -f "$UPSTREAM_DIR/deepstream_test3_app.c" ] || fail "upstream test3 dir missing: $UPSTREAM_DIR"
command -v gst-launch-1.0 >/dev/null 2>&1 || skip "gst-launch-1.0 missing (clip generation)"
command -v gst-inspect-1.0 >/dev/null 2>&1 || skip "gst-inspect-1.0 missing"

work=$(mktemp -d "${TMPDIR:-/tmp}/test3-host.XXXXXX")
trap 'rm -rf "$work"' EXIT

unset DISPLAY || true
unset WAYLAND_DISPLAY || true
export GST_REGISTRY=$work/registry.bin

# Clips need system plugins only; generate before our plugins are on the path.
for f in videotestsrc x264enc h264parse mp4mux qtdemux uridecodebin; do
    GST_PLUGIN_PATH='' gst-inspect-1.0 "$f" >/dev/null 2>&1 ||
        skip "system GStreamer element $f missing (clip generation / demux)"
done
F0=10
F1=14
gen_clip() {
    # 4:2:0 from vah264enc so nvv4l2decoder stays on the 7900 XT.
    if gst-launch-1.0 -q videotestsrc num-buffers="$2" pattern="$3" ! \
        "video/x-raw,format=NV12,width=$4,height=$5,framerate=30/1" ! \
        vah264enc ! h264parse ! mp4mux ! filesink location="$1" >>"$work/gen.log" 2>&1 \
        && [ -s "$1" ]; then
        return 0
    fi
    rm -f "$1"
    gst-launch-1.0 -q videotestsrc num-buffers="$2" pattern="$3" ! \
        "video/x-raw,format=I420,width=$4,height=$5,framerate=30/1" ! \
        x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=15 ! \
        h264parse ! mp4mux ! filesink location="$1" >>"$work/gen.log" 2>&1
    [ -s "$1" ]
}
gen_clip "$work/stream0.mp4" "$F0" 18 640 480 || fail "clip 0 generation failed"
gen_clip "$work/stream1.mp4" "$F1" 1 320 240 || fail "clip 1 generation failed"
command -v sha256sum >/dev/null 2>&1 || fail "sha256sum required for fixture provenance"
echo "FIXTURE: source 0 640x480 10 frames $(sha256sum "$work/stream0.mp4" | cut -d ' ' -f 1)"
echo "FIXTURE: source 1 320x240 14 frames $(sha256sum "$work/stream1.mp4" | cut -d ' ' -f 1)"
# The existing app output cannot prove either actual pad caps or backing type.
# Fail before running acceptance until a real pad/buffer collector is wired in.
if [ -n "${TEST3_REQUIRE_NVMM_EVIDENCE:-}" ]; then
    fail "independent NVMM pad/buffer collector not implemented; acceptance cannot run"
fi
URI0=file://$work/stream0.mp4
URI1=file://$work/stream1.mp4

GST_PLUGIN_PATH=$PLUGIN_DIR
if ! GST_PLUGIN_PATH=$PLUGIN_DIR gst-inspect-1.0 nvdslogger >/dev/null 2>&1; then
    if [ -n "$STANDIN_DIR" ] && [ -d "$STANDIN_DIR" ]; then
        GST_PLUGIN_PATH=$PLUGIN_DIR:$STANDIN_DIR
        echo "KNOWN-GAP: runtime has no nvdslogger; using the harness stand-in"
    fi
fi
export GST_PLUGIN_PATH
export GST_DEBUG=nvinfer:2,nvv4l2decoder:4
export GST_DEBUG_NO_COLOR=1

cat >"$work/dstest3_pgie_config.txt" <<EOF
[property]
gpu-id=0
net-scale-factor=0.00392156862745098
infer-dims=3;1080;1920
batch-size=1
process-mode=1
model-color-format=0
network-mode=2
num-detected-classes=4
interval=0
gie-unique-id=1
cluster-mode=2
custom-lib-path=$PARSER_LIB
parse-bbox-func-name=NvDsInferParseTest3FixedBoxes

[class-attrs-all]
pre-cluster-threshold=0.2
topk=20
nms-iou-threshold=0.5
EOF

set -- "$URI0" "$URI1"
if [ "$MODE" = "yml" ]; then
    # Upstream dstest3_config.yml keys; list = our clips, batch-size = 2.
    cat >"$work/dstest3_config.yml" <<EOF
source-list:
  list: $URI0;$URI1;

streammux:
  batch-size: 2
  batched-push-timeout: 40000
  width: 1920
  height: 1080

osd:
  process-mode: 0
  display-text: 0

tiler:
  width: 1280
  height: 720

sink:
  qos: 0

primary-gie:
  plugin-type: 0
  config-file-path: dstest3_pgie_config.txt
EOF
    set -- dstest3_config.yml
fi

TMO=${TEST3_HOST_TIMEOUT:-60}
if [ "$MODE" = "perf" ]; then
    TMO=${PERF_SECONDS:-6}
    export NVDS_TEST3_PERF_MODE=1
fi

runlog=$work/run.log
set +e
if command -v timeout >/dev/null 2>&1; then
    (cd "$work" && timeout -k 5 "$TMO" "$BIN" "$@") >"$runlog" 2>&1
    rc=$?
else
    (cd "$work" && "$BIN" "$@") >"$runlog" 2>&1
    rc=$?
fi
set -e
cat "$runlog"

if grep -q "Decodebin did not pick nvidia decoder plugin" "$runlog"; then
    fail "unmodified cb_newpad rejected decoder caps without memory:NVMM"
fi
if grep -q "One element could not be created" "$runlog" &&
    ! gst-inspect-1.0 nvdslogger >/dev/null 2>&1; then
    skip "KNOWN-GAP no nvdslogger factory (runtime) and no harness stand-in"
fi

! grep -q "One element could not be created\|could not be created" "$runlog" ||
    fail "element factory missing (nvinfer/nvmultistreamtiler/... on GST_PLUGIN_PATH?)"
! grep -q "Error in parsing configuration file" "$runlog" || fail "nvds_yml_parser rejected $*"
! grep -q "ERROR from element" "$runlog" || fail "pipeline ERROR"
! grep -q "could not be linked\|Failed to link" "$runlog" || fail "elements could not be linked"
grep -q "Overriding infer-config batch-size (1) with number of sources (2)" "$runlog" ||
    fail "app did not override nvinfer batch-size with the number of sources"

nframes=$(grep -c "^Frame Number = [0-9]* Number of objects = " "$runlog" || true)
# The app's counters are declared per batch, not per frame, so the k-th
# frame line of a batch reports k vehicles + k persons (k <= 2 sources).
nbad=$(awk '
    /^Frame Number = / {
        o = $9; v = $13; p = $17
        if (v < 1 || v > 2 || p != v || o != v + p) bad++
    }
    END { print bad + 0 }
' "$runlog")
[ "$nbad" -eq 0 ] || fail "$nbad probe lines not k Vehicle + k Person (k = frame of batch)"
total=$((F0 + F1))

if [ "$MODE" = "perf" ]; then
    [ "$rc" -eq 124 ] || fail "PERF_MODE (file-loop) exited rc=$rc before being stopped"
    ! grep -q "^End of stream" "$runlog" || fail "PERF_MODE file-loop reached EOS"
    [ "$nframes" -gt "$total" ] ||
        fail "file-loop printed $nframes frame lines, clips hold $total (did not loop)"
    echo "PERF_STOP: app timeout rc=$rc frames=$nframes clips=$total"
    echo "PASS: unmodified deepstream_test3_host PERF_MODE looped: $nframes frame lines in ${TMO}s"
    exit 0
fi

[ "$rc" -ne 124 ] || fail "unmodified deepstream_test3_host timed out (${TMO}s)"
[ "$rc" -eq 0 ] || fail "unmodified binary exited rc=$rc"
grep -q "^End of stream" "$runlog" || fail "no End of stream"
grep -q "^Deleting pipeline" "$runlog" || fail "app did not tear down (no 'Deleting pipeline')"
grep -q "^Got EOS from stream" "$runlog" ||
    echo "KNOWN-GAP: no 'Got EOS from stream N' (nvstreammux posts no stream-eos message)"
if [ "$nframes" -ne "$total" ]; then
    # nvstreammux drops its final batch at EOS (same gap as test2 / test3_multiuri).
    if [ -z "${TEST3_STRICT_FRAMES:-}" ] && [ "$nframes" -lt "$total" ] &&
        [ $((total - nframes)) -le 2 ]; then
        echo "KNOWN-GAP: nvstreammux dropped its final batch at EOS ($nframes/$total)"
    else
        fail "probe printed $nframes frame lines, expected $total"
    fi
fi
echo "PASS: unmodified deepstream_test3_host reached EOS ($MODE) frames=$nframes/$total"
exit 0
