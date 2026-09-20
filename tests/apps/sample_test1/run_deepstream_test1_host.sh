#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Drive unmodified deepstream_test1_host (deepstream_test1_app.c) to EOS.
# Usage: run_deepstream_test1_host.sh dummy|yolo BINARY PLUGIN_DIR SRC_DIR REPO_ROOT [STUB_DIR]
#
# dummy: missing onnx → nvinfer dummy passthrough; expect "End of stream".
# yolo:  yolo11n.onnx + infer-dims=3;640;640; SKIP without libmigraphx_c / weights.
set -eu

usage() {
    echo "usage: $0 dummy|yolo BINARY PLUGIN_DIR SRC_DIR REPO_ROOT [STUB_DIR]" >&2
    exit 2
}

[ $# -ge 5 ] || usage
MODE=$1
BIN=$2
PLUGIN_DIR=$3
SRC_DIR=$4
REPO_ROOT=$5
STUB_DIR=${6:-}

if [ ! -x "$BIN" ]; then
    echo "FAIL: binary not executable: $BIN" >&2
    exit 1
fi
if [ ! -d "$PLUGIN_DIR" ]; then
    echo "FAIL: GST plugin dir missing: $PLUGIN_DIR" >&2
    exit 1
fi

skip() {
    echo "SKIP: $*"
    exit 0
}

have_mgx() {
    [ -z "${NVINFER_FORCE_SKIP:-}" ] || return 1
    if [ -n "${MIGRAPHX_LIB:-}" ] && [ -f "$MIGRAPHX_LIB" ]; then
        return 0
    fi
    for p in /opt/rocm/lib/libmigraphx_c.so /opt/rocm/lib/libmigraphx_c.so.3 \
        /usr/lib/libmigraphx_c.so; do
        [ -e "$p" ] && return 0
    done
    ldconfig -p 2>/dev/null | grep -q 'libmigraphx_c\.so' && return 0
    return 1
}

find_onnx() {
    for root in "${MAINSTREAM_MODELS_DIR:-}" "$REPO_ROOT/tests/models" \
        "$REPO_ROOT/docs/research/inference/models" \
        "$REPO_ROOT/../mainstream-models/docs/research/inference/models"; do
        [ -n "$root" ] || continue
        for name in yolo11n.onnx yolov8n.onnx yolov8s.onnx; do
            if [ -f "$root/$name" ]; then
                printf '%s\n' "$root/$name"
                return 0
            fi
        done
    done
    return 1
}

write_dummy_au() {
    # Same license-clean Annex-B AU as nvv4l2 dummy encoder (not a golden).
    python3 - "$1" <<'PY'
import sys
au = bytes(
    [
        0x00, 0x00, 0x00, 0x01, 0x09, 0xF0, 0x00, 0x00, 0x00, 0x01, 0x67, 0x42,
        0xC0, 0x0A, 0xDA, 0x05, 0x82, 0x17, 0x84, 0x42, 0x00, 0x00, 0x03, 0x00,
        0x02, 0x00, 0x00, 0x03, 0x00, 0x79, 0x08, 0x00, 0x00, 0x00, 0x01, 0x68,
        0xCE, 0x31, 0x12, 0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x80, 0x20, 0x00,
    ]
)
open(sys.argv[1], "wb").write(au * 8)
PY
}

gen_h264() {
    out=$1
    log=$2
    if command -v gst-launch-1.0 >/dev/null 2>&1; then
        # Prefer a real encoder. Unmodified h264parse rejects nvv4l2 dummy AU
        # ("Internal data stream error"). x264enc needs gst-plugins-ugly.
        if gst-launch-1.0 -q videotestsrc num-buffers=8 pattern=ball ! \
            "video/x-raw,format=I420,width=160,height=120,framerate=30/1" ! \
            x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true bframes=0 \
            key-int-max=15 ! \
            "video/x-h264,stream-format=byte-stream" ! \
            filesink location="$out" >"$log" 2>&1; then
            [ -s "$out" ] && return 0
        fi
        if GST_PLUGIN_PATH=$PLUGIN_DIR GST_PLUGIN_DIR=$PLUGIN_DIR gst-launch-1.0 -q \
            videotestsrc num-buffers=8 pattern=ball ! \
            "video/x-raw,format=NV12,width=160,height=120,framerate=30/1" ! \
            nvv4l2h264enc hw-encode=false ! \
            filesink location="$out" >>"$log" 2>&1; then
            [ -s "$out" ] && return 0
        fi
    fi
    echo "gen_h264: falling back to dummy Annex-B AU" >>"$log"
    write_dummy_au "$out"
    [ -s "$out" ]
}

if [ "$MODE" = "yolo" ]; then
    if ! have_mgx; then
        skip "libmigraphx_c.so not found (cpu-ci / no MIGraphX)"
    fi
    ONNX=$(find_onnx || true)
    if [ -z "$ONNX" ]; then
        skip "yolo11n.onnx not found (cpu-ci / no weights)"
    fi
    TMO=${TEST1_YOLO_TIMEOUT:-540}
elif [ "$MODE" = "dummy" ]; then
    ONNX=
    TMO=${TEST1_DUMMY_TIMEOUT:-45}
else
    usage
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/test1-host.XXXXXX")
trap 'rm -rf "$work"' EXIT

# Force nveglglessink's fakesink backend (no display on cpu-ci; no hang here).
unset DISPLAY || true
unset WAYLAND_DISPLAY || true

# Keep the default system plugin path (filesrc lives there). Put our
# plugins on GST_PLUGIN_PATH. Do not set GST_PLUGIN_SYSTEM_PATH: that
# hid system filesrc/h264parse on cpu-ci.
#
# gsth264parse_stub registers as "h264parse" only when the factory is
# missing, but GST_PLUGIN_PATH is scanned *before* the system path, so
# a stub sitting in PLUGIN_DIR would steal the name from real
# h264parse. Keep the stub in STUB_DIR and append it only when the
# system factory is absent.
GST_PLUGIN_PATH=$PLUGIN_DIR
if ! GST_PLUGIN_PATH= gst-inspect-1.0 h264parse >/dev/null 2>&1; then
    if [ -n "$STUB_DIR" ] && [ -d "$STUB_DIR" ]; then
        GST_PLUGIN_PATH=$PLUGIN_DIR:$STUB_DIR
        echo "test1-host: system h264parse missing; using stub in $STUB_DIR"
    fi
fi
export GST_PLUGIN_PATH
export GST_REGISTRY=$work/registry.bin

if [ "$MODE" = "yolo" ]; then
    cp "$SRC_DIR/dstest1_pgie_config_yolo.txt" "$work/dstest1_pgie_config.txt"
    cp "$REPO_ROOT/tests/apps/nvinfer_e2e/labels_coco.txt" "$work/labels.txt"
    ln -s "$ONNX" "$work/yolo11n.onnx"
    mkdir -p "${MAINSTREAM_MXR_CACHE:-$REPO_ROOT/.cache/mxr}"
    export MAINSTREAM_MXR_CACHE="${MAINSTREAM_MXR_CACHE:-$REPO_ROOT/.cache/mxr}"
    echo "test1-host yolo: onnx=$ONNX cache=$MAINSTREAM_MXR_CACHE"
else
    cp "$SRC_DIR/dstest1_pgie_config.txt" "$work/dstest1_pgie_config.txt"
    cp "$SRC_DIR/labels.txt" "$work/labels.txt"
    echo "test1-host dummy: missing onnx → nvinfer passthrough"
fi

if ! gen_h264 "$work/stream.h264" "$work/gen.log"; then
    echo "FAIL: could not produce stream.h264" >&2
    cat "$work/gen.log" >&2 || true
    exit 1
fi
echo "test1-host: H.264 $(wc -c <"$work/stream.h264") bytes"

# App hardcodes dstest1_pgie_config.txt relative to cwd and requires *.h264.
runlog=$work/run.log
if [ "$MODE" = "yolo" ]; then
    # Surface nvinfer dummy-passthrough warnings; yolo must actually compile.
    export GST_DEBUG=nvinfer:3
    export GST_DEBUG_NO_COLOR=1
fi
set +e
# cwd must be $work: config-file-path is the basename dstest1_pgie_config.txt.
if command -v timeout >/dev/null 2>&1; then
    (cd "$work" && timeout -k 5 "$TMO" "$BIN" stream.h264) >"$runlog" 2>&1
    rc=$?
else
    (cd "$work" && "$BIN" stream.h264) >"$runlog" 2>&1
    rc=$?
fi
set -e
cat "$runlog"

if [ "$rc" -eq 124 ]; then
    echo "FAIL: unmodified deepstream_test1_host timed out (${TMO}s)" >&2
    exit 1
fi
if grep -q "One element could not be created" "$runlog"; then
    echo "FAIL: element factory missing (need GST_PLUGIN_PATH + h264parse)" >&2
    exit 1
fi
if grep -q "ERROR from element" "$runlog"; then
    echo "FAIL: pipeline ERROR (app still returns 0)" >&2
    exit 1
fi
if grep -q "Elements could not be linked" "$runlog"; then
    echo "FAIL: elements could not be linked" >&2
    exit 1
fi
if ! grep -q "End of stream" "$runlog"; then
    echo "FAIL: unmodified binary did not print End of stream (rc=$rc)" >&2
    exit 1
fi
if [ "$MODE" = "yolo" ] && grep -q "dummy passthrough" "$runlog"; then
    echo "FAIL: yolo path dummy-passthrough'd (engine did not compile/run)" >&2
    exit 1
fi
echo "PASS: unmodified deepstream_test1_host reached EOS ($MODE)"
exit 0
