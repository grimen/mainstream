#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Two finite generated clips drive the unmodified static demuxer sample.
set -eu

PROBE=$1
PLUGIN_DIR=$2
PARSER=$3
UPSTREAM_DIR=$4
REPO_ROOT=$5
BUILD_DIR=$6

fail() { echo "FAIL: $*" >&2; exit 1; }
skip() { echo "SKIP: $*"; exit 0; }

command -v gst-launch-1.0 >/dev/null 2>&1 || skip "gst-launch-1.0 missing"
command -v gst-inspect-1.0 >/dev/null 2>&1 || skip "gst-inspect-1.0 missing"
command -v timeout >/dev/null 2>&1 || skip "timeout missing"
[ -f "$PROBE" ] || fail "branch probe missing"
[ -f "$PARSER" ] || fail "fixed parser missing"
command -v make >/dev/null 2>&1 || fail "make missing"
command -v pkg-config >/dev/null 2>&1 || fail "pkg-config missing"

work=$(mktemp -d "${TMPDIR:-/tmp}/demux-static.XXXXXX")
trap 'rm -rf "$work"' EXIT
mkdir "$work/app"
cp "$UPSTREAM_DIR/Makefile" "$UPSTREAM_DIR/deepstream_demuxer_static.c" "$work/app/"
GST_CFLAGS=$(pkg-config --cflags gstreamer-1.0)
GST_LIBS=$(pkg-config --libs gstreamer-1.0)
MAKE_LIBS="$BUILD_DIR/libs/ms_cudart/libms_cudart.a /opt/rocm/lib/libamdhip64.so $BUILD_DIR/libs/yml_parser/libnvds_yml_parser.a \
$BUILD_DIR/libs/nvdsgst_meta/libnvdsgst_meta.a $BUILD_DIR/libs/nvds_meta/libnvds_meta.a \
$BUILD_DIR/libs/gst_helper/libgst_helper.a -lyaml-cpp \
$BUILD_DIR/libs/nvdsgst_meta/libnvdsgst_meta.a $BUILD_DIR/libs/nvds_meta/libnvds_meta.a \
-lgmodule-2.0 $GST_LIBS $BUILD_DIR/libs/surface/libnvbufsurface.a -lstdc++ ${MAINSTREAM_ARCHIVE_LDFLAGS:-}"
if ! make -s -C "$work/app" CUDA_VER=stub CC=cc \
    CFLAGS="-I$REPO_ROOT/includes -I$REPO_ROOT/src/libs/ms_cudart/include $GST_CFLAGS -w" \
    LIBS="$MAKE_LIBS" >"$work/make.log" 2>&1; then
    cat "$work/make.log"
    fail "upstream Makefile build failed"
fi
BIN=$work/app/deepstream-demuxer-static
echo "UPSTREAM_MAKEFILE: built unmodified source"
unset DISPLAY || true
unset WAYLAND_DISPLAY || true
export GST_REGISTRY=$work/registry.bin

for element in videotestsrc x264enc h264parse mp4mux qtdemux uridecodebin; do
    GST_PLUGIN_PATH='' gst-inspect-1.0 "$element" >/dev/null 2>&1 ||
        skip "system GStreamer element $element missing"
done
for element in nvmultiurisrcbin nvinfer nvstreamdemux nvdsosd nveglglessink; do
    GST_PLUGIN_PATH=$PLUGIN_DIR gst-inspect-1.0 "$element" >/dev/null 2>&1 ||
        skip "mainstream GStreamer element $element missing"
done

generate() {
    GST_PLUGIN_PATH='' gst-launch-1.0 -q videotestsrc num-buffers="$2" pattern="$3" ! \
        "video/x-raw,format=I420,width=320,height=240,framerate=30/1" ! \
        x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=15 ! \
        h264parse ! mp4mux ! filesink location="$1" >"$work/generate.log" 2>&1 ||
        fail "clip generation failed"
    [ -s "$1" ] || fail "generated clip empty"
}
# The second stream joins once its file is opened. The first must still be playing
# then, or the sample sees every branch end and exits, so neither clip is very short.
generate "$work/stream0.mp4" 200 18
generate "$work/stream1.mp4" 240 1

cat >"$work/infer.txt" <<EOF
[property]
gpu-id=0
net-scale-factor=0.00392156862745098
infer-dims=3;240;320
batch-size=2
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
EOF
cat >"$work/demux.yml" <<EOF
source:
  uri-list: file://$work/stream0.mp4,file://$work/stream1.mp4
  ip-address: localhost
  port: "0"
  drop-pipeline-eos: false
  live-source: false
  max-batch-size: 2
  batched-push-timeout: 40000
  width: 320
  height: 240

primary-gie:
  plugin-type: 0
  config-file-path: infer.txt
EOF

export GST_PLUGIN_PATH=$PLUGIN_DIR
set +e
(cd "$work" && timeout -k 5 60 /bin/sh -c 'LD_PRELOAD="$1" exec "$2" "$3"' sh "$PROBE" "$BIN" demux.yml) >"$work/run.log" 2>&1
rc=$?
set -e
cat "$work/run.log"
[ "$rc" -eq 0 ] || fail "sample exit=$rc"
! grep -q "ERROR from element\|Error in parsing configuration\|could not be linked" "$work/run.log" ||
    fail "sample reported a pipeline error"
grep -q "^End of stream" "$work/run.log" || fail "pipeline EOS missing"
for id in 0 1; do
    grep -q "^Pad added: src_$id$" "$work/run.log" || fail "branch $id not created"
    line=$(grep "^BRANCH $id " "$work/run.log" | tail -n 1 || true)
    [ -n "$line" ] || fail "branch $id not probed"
    links=$(printf '%s\n' "$line" | sed -n 's/.*links=\([0-9]*\).*/\1/p')
    buffers=$(printf '%s\n' "$line" | sed -n 's/.*buffers=\([0-9]*\).*/\1/p')
    eos=$(printf '%s\n' "$line" | sed -n 's/.*eos=\([0-9]*\).*/\1/p')
    [ "$links" -eq 1 ] || fail "branch $id link count=$links"
    [ "$buffers" -gt 0 ] || fail "branch $id received no buffers"
    [ "$eos" -eq 1 ] || fail "branch $id EOS count=$eos"
done
echo "PASS: unmodified static demuxer: two branches received buffers and EOS"
