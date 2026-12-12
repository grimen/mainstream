#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Drive unmodified deepstream_test1_host (deepstream_test1_app.c) to EOS.
# Usage: run_deepstream_test1_host.sh dummy|yolo BINARY PLUGIN_DIR SRC_DIR REPO_ROOT [STUB_DIR]
#
# dummy: missing onnx → nvinfer dummy passthrough; expect EOS, objects=0 OK.
# yolo:  yolo11n.onnx + infer-dims=3;640;640; SKIP without libmigraphx_c / weights.
#        Require a printed frame with Number of objects > 0 (never parse-and-lie).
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

# Unmodified test1 only increments Number of objects for class_id 0 and 2
# (COCO person/car). Geometric NV12 paint is classified as frisbee/airplane;
# person_clip.jpg is a synthetic photoreal still that yolo11n labels person.
PERSON_W=1920
PERSON_H=1080
PERSON_FRAMES=12
PERSON_JPG=$SRC_DIR/person_clip.jpg

gst_x264() {
    # $1=raw $2=format $3=w $4=h $5=out $6=log
    gst-launch-1.0 -q filesrc location="$1" ! \
        rawvideoparse width=$3 height=$4 format=$2 framerate=30/1 ! \
        videoconvert ! \
        x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true bframes=0 \
        key-int-max=15 bitrate=4000 ! \
        "video/x-h264,stream-format=byte-stream" ! \
        filesink location="$5" >>"$6" 2>&1
}

repeat_raw() {
    python3 - "$1" "$2" "$3" <<'PY'
import sys
src, dst, n = sys.argv[1], sys.argv[2], int(sys.argv[3])
data = open(src, "rb").read()
open(dst, "wb").write(data * n)
PY
}

jpeg_to_h264() {
    jpg=$1
    out=$2
    log=$3
    workdir=$(dirname "$out")
    if command -v ffmpeg >/dev/null 2>&1; then
        if ffmpeg -y -hide_banner -loglevel error -loop 1 -i "$jpg" \
            -frames:v "$PERSON_FRAMES" -an -c:v libx264 -preset ultrafast \
            -tune zerolatency -bf 0 -x264-params keyint=15:min-keyint=15 \
            -pix_fmt yuv420p -bsf:v h264_mp4toannexb -f h264 "$out" >>"$log" 2>&1; then
            [ -s "$out" ] && return 0
        fi
    fi
    rgb=$workdir/person.rgb
    rgb_n=$workdir/person.n.rgb
    w='' h=''
    if command -v magick >/dev/null 2>&1; then
        w=$(magick identify -format '%w' "$jpg" 2>>"$log") || return 1
        h=$(magick identify -format '%h' "$jpg" 2>>"$log") || return 1
        magick "$jpg" -depth 8 "rgb:$rgb" >>"$log" 2>&1 || return 1
    elif command -v convert >/dev/null 2>&1; then
        w=$(identify -format '%w' "$jpg" 2>>"$log") || return 1
        h=$(identify -format '%h' "$jpg" 2>>"$log") || return 1
        convert "$jpg" -depth 8 "rgb:$rgb" >>"$log" 2>&1 || return 1
    else
        echo "jpeg_to_h264: need ffmpeg or ImageMagick" >>"$log"
        return 1
    fi
    repeat_raw "$rgb" "$rgb_n" "$PERSON_FRAMES" || return 1
    gst_x264 "$rgb_n" rgb "$w" "$h" "$out" "$log" && [ -s "$out" ]
}

paint_to_h264() {
    out=$1
    log=$2
    raw=$(dirname "$out")/person.nv12
    python3 "$SRC_DIR/gen_person_nv12.py" "$raw" "$PERSON_W" "$PERSON_H" \
        "$PERSON_FRAMES" >>"$log" 2>&1 || return 1
    if gst_x264 "$raw" nv12 "$PERSON_W" "$PERSON_H" "$out" "$log" && [ -s "$out" ]; then
        return 0
    fi
    if GST_PLUGIN_PATH=$PLUGIN_DIR GST_PLUGIN_DIR=$PLUGIN_DIR gst-launch-1.0 -q \
        filesrc location="$raw" ! \
        rawvideoparse width=$PERSON_W height=$PERSON_H format=nv12 framerate=30/1 ! \
        nvv4l2h264enc hw-encode=false ! \
        filesink location="$out" >>"$log" 2>&1; then
        [ -s "$out" ] && return 0
    fi
    return 1
}

gen_person_h264() {
    out=$1
    log=$2
    if ! command -v gst-launch-1.0 >/dev/null 2>&1 && ! command -v ffmpeg >/dev/null 2>&1; then
        echo "gen_person_h264: gst-launch-1.0/ffmpeg missing" >>"$log"
        return 1
    fi
    if [ -f "$PERSON_JPG" ]; then
        if jpeg_to_h264 "$PERSON_JPG" "$out" "$log"; then
            echo "gen_h264: person_clip.jpg x${PERSON_FRAMES}" >>"$log"
            return 0
        fi
        echo "gen_person_h264: jpeg encode failed, trying NV12 paint" >>"$log"
    fi
    paint_to_h264 "$out" "$log"
}

max_printed_objects() {
    awk '
        /Number of objects = / {
            for (i = 1; i <= NF; i++)
                if ($i == "objects" && $(i + 1) == "=") {
                    v = $(i + 2) + 0
                    if (v > m) m = v
                }
        }
        END { print m + 0 }
    ' "$1"
}

gen_h264() {
    out=$1
    log=$2
    if gen_person_h264 "$out" "$log"; then
        return 0
    fi
    if [ "$MODE" = "yolo" ]; then
        echo "gen_h264: person-like encode failed (yolo needs a real clip)" >>"$log"
        return 1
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
if ! GST_PLUGIN_PATH='' gst-inspect-1.0 h264parse >/dev/null 2>&1; then
    if [ -n "$STUB_DIR" ] && [ -d "$STUB_DIR" ]; then
        GST_PLUGIN_PATH=$PLUGIN_DIR:$STUB_DIR
        # The stub registers h264parse only on request, with the private
        # registry below.
        export MAINSTREAM_GST_TEST_STUBS=1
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

max_obj=$(max_printed_objects "$runlog")
echo "test1-host: max Number of objects = $max_obj ($MODE)"

if [ "$MODE" = "yolo" ]; then
    # Unmodified test1 only increments N for class_id 0 and 2 (COCO person/car).
    # Do not parse-and-lie: 0 after a real engine run is FAIL, not SKIP.
    if [ "$max_obj" -le 0 ]; then
        echo "FAIL: yolo engine ran but every frame printed Number of objects = 0" >&2
        echo "quoted:" >&2
        grep -E 'Number of objects|dummy passthrough|End of stream' "$runlog" >&2 || true
        exit 1
    fi
fi
echo "PASS: unmodified deepstream_test1_host reached EOS ($MODE) max_objects=$max_obj"
exit 0
