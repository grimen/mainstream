#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Exercise the unmodified dynamic demuxer using generated clips and REST.
set -eu

PROBE=$1
PLUGIN_DIR=$2
PARSER=$3
UPSTREAM_DIR=$4
REPO_ROOT=$5
BUILD_DIR=$6
SCRIPT_DIR=$(dirname -- "$0")

fail() { echo "FAIL: $*" >&2; exit 1; }
skip() { echo "SKIP: $*"; exit 0; }

command -v gst-launch-1.0 >/dev/null 2>&1 || skip "gst-launch-1.0 missing"
command -v gst-inspect-1.0 >/dev/null 2>&1 || skip "gst-inspect-1.0 missing"
command -v timeout >/dev/null 2>&1 || skip "timeout missing"
command -v python3 >/dev/null 2>&1 || fail "python3 missing"
command -v make >/dev/null 2>&1 || fail "make missing"
[ -f "$PROBE" ] || fail "pad probe missing"
[ -f "$PARSER" ] || fail "fixed parser missing"

work=$(mktemp -d "${TMPDIR:-/tmp}/demux-dynamic.XXXXXX")
app_pid=
cleanup() {
    if [ -n "$app_pid" ]; then
        kill "$app_pid" 2>/dev/null || true
        wait "$app_pid" 2>/dev/null || true
    fi
    rm -rf "$work"
}
trap cleanup EXIT
mkdir "$work/app"
cp "$UPSTREAM_DIR/Makefile" "$UPSTREAM_DIR/deepstream_demuxer_dynamic.c" "$work/app/"
cc -I"$REPO_ROOT/tests/libs/gstelements/eglsink/stubs" -c \
    "$REPO_ROOT/tests/libs/gstelements/eglsink/stubs/cuda_runtime_stub.c" \
    -o "$work/cuda_stub.o" || fail "CUDA stand-in build failed"
GST_CFLAGS=$(pkg-config --cflags gstreamer-1.0)
GST_LIBS=$(pkg-config --libs gstreamer-1.0)
MAKE_LIBS="$work/cuda_stub.o $BUILD_DIR/libs/yml_parser/libnvds_yml_parser.a \
$BUILD_DIR/libs/nvdsgst_meta/libnvdsgst_meta.a $BUILD_DIR/libs/nvds_meta/libnvds_meta.a \
$BUILD_DIR/libs/gst_helper/libgst_helper.a -lyaml-cpp \
$BUILD_DIR/libs/nvdsgst_meta/libnvdsgst_meta.a $BUILD_DIR/libs/nvds_meta/libnvds_meta.a \
-lgmodule-2.0 $GST_LIBS $BUILD_DIR/libs/surface/libnvbufsurface.a -lstdc++"
if ! make -s -C "$work/app" CUDA_VER=stub CC=cc \
    CFLAGS="-I$REPO_ROOT/includes -I$REPO_ROOT/tests/libs/gstelements/eglsink/stubs $GST_CFLAGS -w" \
    LIBS="$MAKE_LIBS" >"$work/make.log" 2>&1; then
    cat "$work/make.log"
    fail "upstream Makefile build failed"
fi
BIN=$work/app/deepstream-demuxer-dynamic
echo "UPSTREAM_MAKEFILE: built unmodified source"
unset DISPLAY || true
unset WAYLAND_DISPLAY || true
export GST_REGISTRY="$work/registry.bin"

for element in videotestsrc x264enc h264parse mp4mux qtdemux uridecodebin; do
    GST_PLUGIN_PATH='' gst-inspect-1.0 "$element" >/dev/null 2>&1 ||
        skip "system GStreamer element $element missing"
done
for element in nvmultiurisrcbin nvinfer nvstreamdemux nvdsosd nveglglessink nvmultistreamtiler; do
    GST_PLUGIN_PATH=$PLUGIN_DIR gst-inspect-1.0 "$element" >/dev/null 2>&1 ||
        skip "mainstream GStreamer element $element missing"
done

generate() {
    GST_PLUGIN_PATH='' gst-launch-1.0 -q videotestsrc num-buffers=600 pattern="$2" ! \
        "video/x-raw,format=I420,width=320,height=240,framerate=30/1" ! \
        x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=15 ! \
        h264parse ! mp4mux ! filesink location="$1" >"$work/generate.log" 2>&1 ||
        fail "clip generation failed"
    [ -s "$1" ] || fail "generated clip empty"
}
generate "$work/stream0.mp4" 18
generate "$work/stream1.mp4" 1
generate "$work/stream2.mp4" 0

cat >"$work/infer.txt" <<EOF_INFER
[property]
gpu-id=0
net-scale-factor=0.00392156862745098
infer-dims=3;240;320
batch-size=3
process-mode=1
model-color-format=0
network-mode=2
num-detected-classes=4
interval=0
gie-unique-id=1
cluster-mode=2
custom-lib-path=$PARSER
parse-bbox-func-name=NvDsInferParseTest3FixedBoxes

[class-attrs-all]
pre-cluster-threshold=0.2
EOF_INFER
port=$((20000 + $$ % 10000))
cat >"$work/demux.yml" <<EOF_CONFIG
source:
  ip-address: 127.0.0.1
  port: "$port"
  drop-pipeline-eos: true
  file-loop: false
  live-source: false
  max-batch-size: 3
  batched-push-timeout: 40000
  width: 320
  height: 240

tiler:
  width: 640
  height: 480
  rows: 1
  columns: 3

primary-gie:
  plugin-type: 0
  config-file-path: infer.txt
EOF_CONFIG

export GST_PLUGIN_PATH="$PLUGIN_DIR"
(cd "$work" && LD_PRELOAD="$PROBE" exec "$BIN" demux.yml) >"$work/run.log" 2>&1 &
app_pid=$!
if ! python3 "$SCRIPT_DIR/controller.py" "$port" "$work/run.log" "$app_pid" >"$work/rest.log" 2>&1; then
    cat "$work/rest.log"
    cat "$work/run.log"
    fail "REST add/remove controller failed"
fi
# app/quit should complete EOS without external termination.
for _ in $(seq 1 100); do
    if ! kill -0 "$app_pid" 2>/dev/null; then break; fi
    sleep 0.1
done
if kill -0 "$app_pid" 2>/dev/null; then
    cat "$work/rest.log"
    cat "$work/run.log"
    fail "sample did not exit after app/quit"
fi
set +e
wait "$app_pid"
rc=$?
set -e
app_pid=
cat "$work/rest.log"
cat "$work/run.log"
[ "$rc" -eq 0 ] || fail "sample exit=$rc"
! grep -q "ERROR from element\|Error in parsing configuration\|could not be linked" "$work/run.log" ||
    fail "sample reported a pipeline error"
grep -q "^End of stream" "$work/run.log" || fail "pipeline EOS missing"
for id in 0 1 2; do
    grep -q "^Pad added: src_$id$" "$work/run.log" || fail "pad $id not added"
    grep -q "^create_branch: source_id: ${id}[[:space:]]" "$work/run.log" || fail "branch $id not created"
done
for id in 1 2; do
    grep -q "^Pad deleted: src_$id$" "$work/run.log" || fail "pad $id not deleted"
done
grep -q '^DEMUX_PADS requested=3 released=2 destroyed=1$' "$work/run.log" || fail "removed demux request pads leaked"
echo "PASS: unmodified dynamic demuxer: three REST branches added, two removed, and clean EOS"
