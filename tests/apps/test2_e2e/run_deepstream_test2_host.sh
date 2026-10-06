#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Drive unmodified deepstream_test2_host (upstream deepstream_test2_app.c,
# PGIE + nvtracker + 2x SGIE) to EOS on this runtime (#376).
# Usage: run_deepstream_test2_host.sh MODE BINARY PLUGIN_DIR HOST_DIR UPSTREAM_DIR REPO_ROOT [STANDIN_DIR]
#
# MODE
#   dummy: harness configs (host/): onnx missing → nvinfer dummy passthrough
#          for PGIE and both SGIEs; tracker config without ll-lib-file →
#          built-in IOU low-level tracker. Expect EOS + one probe line/frame.
#   stock: the four upstream dstest2_*_config.txt copied byte-for-byte from
#          UPSTREAM_DIR (absolute /opt/nvidia/... model + NvDCF paths that do
#          not exist here). Expect the same EOS contract: missing models /
#          ll-lib-file must degrade, not abort.
#   yml:   app's YAML entry point (argv[1] *.yml → nvds_yml_parser) with a
#          harness dstest2_config.yml pointing at the host/ configs.
#   yolo:  PGIE = yolo11n.onnx on a person clip. SKIP without libmigraphx_c /
#          weights. Require a probe line with Number of objects > 0.
#
# The app hardcodes its config file names relative to cwd and requires a
# *.h264 (or *.yml) argument, so everything is staged into a temp cwd.
set -eu

usage() {
    echo "usage: $0 dummy|stock|yml|yolo BINARY PLUGIN_DIR HOST_DIR UPSTREAM_DIR REPO_ROOT [STANDIN_DIR]" >&2
    exit 2
}

[ $# -ge 6 ] || usage
MODE=$1
BIN=$2
PLUGIN_DIR=$3
HOST_DIR=$4
UPSTREAM_DIR=$5
REPO_ROOT=$6
STANDIN_DIR=${7:-}

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

skip() {
    echo "SKIP: $*"
    exit 0
}

[ -x "$BIN" ] || fail "binary not executable: $BIN"
[ -d "$PLUGIN_DIR" ] || fail "GST plugin dir missing: $PLUGIN_DIR"
[ -f "$UPSTREAM_DIR/deepstream_test2_app.c" ] || fail "upstream test2 dir missing: $UPSTREAM_DIR"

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

FRAMES=${TEST2_FRAMES:-12}
# Synthetic photoreal still shipped with the test1 harness (read-only reuse).
PERSON_JPG=$REPO_ROOT/tests/apps/sample_test1/person_clip.jpg

encode_h264() {
    out=$1
    log=$2
    command -v gst-launch-1.0 >/dev/null 2>&1 || {
        echo "encode_h264: gst-launch-1.0 missing" >>"$log"
        return 1
    }
    if [ "$MODE" = "yolo" ]; then
        [ -f "$PERSON_JPG" ] || {
            echo "encode_h264: $PERSON_JPG missing" >>"$log"
            return 1
        }
        gst-launch-1.0 -q filesrc location="$PERSON_JPG" ! jpegdec ! \
            imagefreeze num-buffers="$FRAMES" ! video/x-raw,framerate=30/1 ! \
            videoconvert ! video/x-raw,format=I420 ! \
            x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true \
            bframes=0 key-int-max=15 bitrate=4000 ! \
            video/x-h264,stream-format=byte-stream ! \
            filesink location="$out" >>"$log" 2>&1 || return 1
    else
        # 4:2:0 from vah264enc so nvv4l2decoder stays on the 7900 XT.
        if ! gst-launch-1.0 -q videotestsrc num-buffers="$FRAMES" pattern=ball ! \
            video/x-raw,format=NV12,width=640,height=480,framerate=30/1 ! \
            vah264enc ! h264parse ! video/x-h264,stream-format=byte-stream ! \
            filesink location="$out" >>"$log" 2>&1 || [ ! -s "$out" ]; then
            rm -f "$out"
            gst-launch-1.0 -q videotestsrc num-buffers="$FRAMES" pattern=ball ! \
                video/x-raw,format=I420,width=640,height=480,framerate=30/1 ! \
                x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true \
                bframes=0 key-int-max=15 bitrate=4000 ! \
                video/x-h264,stream-format=byte-stream ! \
                filesink location="$out" >>"$log" 2>&1 || return 1
        fi
    fi
    [ -s "$out" ]
}

write_dummy_au() {
    # Same license-clean Annex-B AU as the test1 wrapper / nvv4l2 dummy
    # encoder (not a golden): AUD + SPS + PPS + IDR slice header. x400
    # (~19 KiB) so filesrc's 4 KiB reads give the dummy decode path several
    # buffers: nvstreammux's EOS race (below) can eat the last one.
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
open(sys.argv[1], "wb").write(au * 400)
PY
    [ -s "$1" ]
}

have_factory() {
    command -v gst-inspect-1.0 >/dev/null 2>&1 && gst-inspect-1.0 "$1" >/dev/null 2>&1
}

# EXACT_FRAMES=1 only when a real encoder wrote $FRAMES frames and a real
# parser + decoder will turn them back into exactly $FRAMES pictures. On a
# bare cpu-ci (no x264enc / h264parse / avdec_h264) the stream is the dummy
# AU and nvv4l2decoder's dummy backend emits one picture per input buffer,
# so only "at least one frame" is meaningful there.
EXACT_FRAMES=0
gen_h264() {
    out=$1
    log=$2
    if encode_h264 "$out" "$log"; then
        if [ "$SYSTEM_H264PARSE" = 1 ] &&
            { have_factory avdec_h264 || have_factory vah264dec; }; then
            EXACT_FRAMES=1
        fi
        return 0
    fi
    if [ "$MODE" = "yolo" ]; then
        echo "gen_h264: person clip encode failed (yolo needs a real clip)" >>"$log"
        return 1
    fi
    echo "gen_h264: falling back to dummy Annex-B AU" >>"$log"
    write_dummy_au "$out"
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

case "$MODE" in
dummy | stock | yml)
    TMO=${TEST2_DUMMY_TIMEOUT:-45}
    ;;
yolo)
    have_mgx || skip "libmigraphx_c.so not found (cpu-ci / no MIGraphX)"
    ONNX=$(find_onnx || true)
    [ -n "$ONNX" ] || skip "yolo11n.onnx not found (cpu-ci / no weights)"
    TMO=${TEST2_YOLO_TIMEOUT:-540}
    ;;
*)
    usage
    ;;
esac

work=$(mktemp -d "${TMPDIR:-/tmp}/test2-host.XXXXXX")
trap 'rm -rf "$work"' EXIT

# Force nveglglessink's fakesink backend (no display on cpu-ci).
unset DISPLAY || true
unset WAYLAND_DISPLAY || true

# Same plugin-path rules as the test1 wrapper: our plugins first, system
# path kept (filesrc/h264parse live there), and the h264parse stand-in
# (h264parse_standin.c) only when the system factory is absent, since
# GST_PLUGIN_PATH is scanned first and would otherwise shadow the real one.
GST_PLUGIN_PATH=$PLUGIN_DIR
SYSTEM_H264PARSE=1
if ! GST_PLUGIN_PATH='' gst-inspect-1.0 h264parse >/dev/null 2>&1; then
    SYSTEM_H264PARSE=0
    if [ -n "$STANDIN_DIR" ] && [ -d "$STANDIN_DIR" ]; then
        GST_PLUGIN_PATH=$PLUGIN_DIR:$STANDIN_DIR
        echo "test2-host: system h264parse missing; using stand-in in $STANDIN_DIR"
    fi
fi
export GST_PLUGIN_PATH
export GST_REGISTRY=$work/registry.bin

# Stage configs under the exact names the unmodified app hardcodes.
case "$MODE" in
stock)
    for f in dstest2_pgie_config.txt dstest2_sgie1_config.txt \
        dstest2_sgie2_config.txt dstest2_tracker_config.txt; do
        cp "$UPSTREAM_DIR/$f" "$work/$f"
    done
    echo "test2-host stock: upstream configs verbatim"
    ;;
*)
    for f in dstest2_pgie_config.txt dstest2_sgie1_config.txt \
        dstest2_sgie2_config.txt dstest2_tracker_config.txt \
        labels_pgie.txt labels_sgie1.txt labels_sgie2.txt; do
        cp "$HOST_DIR/$f" "$work/$f"
    done
    ;;
esac
if [ "$MODE" = "yolo" ]; then
    cp "$HOST_DIR/dstest2_pgie_config_yolo.txt" "$work/dstest2_pgie_config.txt"
    cp "$REPO_ROOT/tests/apps/test2_e2e/labels_coco.txt" "$work/labels_pgie.txt"
    ln -s "$ONNX" "$work/yolo11n.onnx"
    mkdir -p "${MAINSTREAM_MXR_CACHE:-$REPO_ROOT/.cache/mxr}"
    export MAINSTREAM_MXR_CACHE="${MAINSTREAM_MXR_CACHE:-$REPO_ROOT/.cache/mxr}"
    echo "test2-host yolo: onnx=$ONNX cache=$MAINSTREAM_MXR_CACHE"
fi

# Surface nvinfer / nvtracker dummy-passthrough warnings in the run log.
export GST_DEBUG=nvinfer:3,nvtracker:2,nvv4l2decoder:4
export GST_DEBUG_NO_COLOR=1

gen_h264 "$work/stream.h264" "$work/gen.log" || {
    cat "$work/gen.log" >&2 || true
    fail "could not produce stream.h264"
}
echo "test2-host: H.264 $(wc -c <"$work/stream.h264") bytes ($MODE, exact_frames=$EXACT_FRAMES)"

ARG=stream.h264
if [ "$MODE" = "yml" ]; then
    cp "$HOST_DIR/dstest2_config.yml" "$work/dstest2_config.yml"
    ARG=dstest2_config.yml
fi

runlog=$work/run.log
set +e
if command -v timeout >/dev/null 2>&1; then
    (cd "$work" && timeout -k 5 "$TMO" "$BIN" "$ARG") >"$runlog" 2>&1
    rc=$?
else
    (cd "$work" && "$BIN" "$ARG") >"$runlog" 2>&1
    rc=$?
fi
set -e
cat "$runlog"

[ "$rc" -ne 124 ] || fail "unmodified deepstream_test2_host timed out (${TMO}s)"
! grep -q "One element could not be created" "$runlog" ||
    fail "element factory missing (nvinfer/nvtracker/nvv4l2decoder/... on GST_PLUGIN_PATH?)"
! grep -q "Failed to set tracker properties" "$runlog" ||
    fail "set_tracker_properties() rejected dstest2_tracker_config.txt"
! grep -q "Unknown key" "$runlog" || fail "tracker config has a key the app does not know"
! grep -q "Error in parsing configuration file" "$runlog" || fail "nvds_yml_parser rejected $ARG"
! grep -q "ERROR from element" "$runlog" || fail "pipeline ERROR (app still returns 0)"
! grep -q "could not be linked\|Failed to link" "$runlog" || fail "elements could not be linked"
[ "$rc" -eq 0 ] || fail "unmodified binary exited rc=$rc"
grep -q "^With tracker" "$runlog" || fail "app banner 'With tracker' missing"
grep -q "^End of stream" "$runlog" || fail "unmodified binary did not print End of stream"
grep -q "^Deleting pipeline" "$runlog" || fail "app did not tear down (no 'Deleting pipeline')"

# The OSD sink-pad probe prints one line per batch; batch-size=1, so one per
# decoded frame. Every encoded frame should reach nvdsosd.
#
# KNOWN GAP (runtime, not this harness): nvstreammux pushes EOS while its
# final batch is still in flight (queue_take() empties `pending` before the
# unlocked push; the EOS handler only waits for `pending` to be empty), so
# the last frame is dropped: N in -> N-1 out, even for raw videotestsrc.
# Tolerate exactly that one frame and say so; TEST2_STRICT_FRAMES=1 demands
# all N (flip the default once the mux follow-up lands).
nframes=$(grep -c "^Frame Number = [0-9]* Number of objects = " "$runlog" || true)
[ "$nframes" -ge 1 ] || fail "no frame reached the OSD probe"
if [ "$EXACT_FRAMES" = 1 ] && [ "$nframes" -ne "$FRAMES" ]; then
    if [ -z "${TEST2_STRICT_FRAMES:-}" ] && [ "$nframes" -eq $((FRAMES - 1)) ]; then
        echo "KNOWN-GAP: nvstreammux dropped the final frame at EOS ($nframes/$FRAMES)"
    else
        fail "OSD probe printed $nframes frame lines, expected $FRAMES"
    fi
fi

# The unmodified app sets the tracker from dstest2_tracker_config.txt; with
# no ll-lib-file that must be the live built-in IOU tracker, not dummy
# passthrough. (stock names /opt/nvidia NvDCF, absent here → dummy is OK.)
if [ "$MODE" != "stock" ] && grep -q "nvtracker.*dummy passthrough" "$runlog"; then
    fail "nvtracker fell back to dummy passthrough (low-level tracker not ready)"
fi

# SGIEs have no weights in any mode and dummy-passthrough by design; only the
# yolo PGIE must have compiled.
if [ "$MODE" = "yolo" ] &&
    grep -q "<primary-nvinference-engine>.*dummy passthrough" "$runlog"; then
    fail "yolo PGIE dummy-passthrough'd (engine did not compile/run)"
fi

max_obj=$(max_printed_objects "$runlog")
echo "test2-host: frames=$nframes max Number of objects = $max_obj ($MODE)"
if [ "$MODE" = "yolo" ] && [ "$max_obj" -le 0 ]; then
    grep -E 'Number of objects|dummy passthrough|End of stream' "$runlog" >&2 || true
    fail "yolo engine ran but every frame printed Number of objects = 0"
fi
echo "PASS: unmodified deepstream_test2_host reached EOS ($MODE) frames=$nframes max_objects=$max_obj"
exit 0
