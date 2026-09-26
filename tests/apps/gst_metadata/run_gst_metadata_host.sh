#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Drive the unmodified sample to EOS and check both GstMeta -> NvDsUserMeta paths.
set -eu

BIN=$1
PLUGIN_DIR=$2
TEST_DIR=$3

fail() { echo "FAIL: $*" >&2; exit 1; }
skip() { echo "SKIP: $*"; exit 77; }
[ -x "$BIN" ] || fail "sample binary missing: $BIN"
[ -d "$PLUGIN_DIR" ] || fail "runtime plugins missing: $PLUGIN_DIR"
command -v gst-launch-1.0 >/dev/null 2>&1 || skip "gst-launch-1.0 unavailable"
command -v gst-inspect-1.0 >/dev/null 2>&1 || skip "gst-inspect-1.0 unavailable"
command -v python3 >/dev/null 2>&1 || skip "python3 unavailable"

export GST_PLUGIN_PATH="$PLUGIN_DIR"
for factory in filesrc videotestsrc x264enc h264parse nvv4l2decoder \
    nvstreammux nvinfer nvvideoconvert nvdsosd nveglglessink; do
    gst-inspect-1.0 "$factory" >/dev/null 2>&1 || skip "$factory unavailable"
done

work=$(mktemp -d "${TMPDIR:-/tmp}/gst-metadata-host.XXXXXX")
trap 'rm -rf "$work"' EXIT
export GST_REGISTRY="$work/registry.bin"
unset DISPLAY || true
unset WAYLAND_DISPLAY || true
cp "$TEST_DIR/dsmeta_pgie_config.txt" "$work/dsmeta_pgie_config.txt"

# One access unit per input picture; no B frames or delayed output.
gst-launch-1.0 -q videotestsrc num-buffers=12 pattern=ball ! \
    video/x-raw,format=I420,width=320,height=240,framerate=30/1 ! \
    x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true \
    bframes=0 key-int-max=12 ! h264parse ! \
    video/x-h264,stream-format=byte-stream,alignment=au ! \
    filesink location="$work/stream.h264" >"$work/generate.log" 2>&1 || {
        cat "$work/generate.log" >&2
        fail "could not generate H.264"
    }
[ -s "$work/stream.h264" ] || fail "generated H.264 is empty"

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
[ "$rc" -eq 0 ] || fail "sample exited with status $rc"
! grep -q 'ERROR from element' "$work/run.log" || fail "pipeline error (sample returns 0 on bus error)"
grep -q '^End of stream$' "$work/run.log" || fail "sample did not reach EOS"

python3 - "$work/run.log" <<'PY'
import re
import sys

log = open(sys.argv[1], encoding="utf-8").read()
patterns = {
    "parser attached": r"GST H264parse Meta attached for Frame_Num = (\d+)",
    "parser retrieved": r"Parser Meta retrieved For Frame_Num = (\d+)",
    "decoder attached": r"GST Dec Meta attached with gst decoder output buffer for Frame_Num = (\d+)",
    "decoder retrieved": r"Dec Meta retrieved as NVDS USER METADTA For Frame_Num = (\d+)",
}
found = {name: [int(n) for n in re.findall(pattern, log)] for name, pattern in patterns.items()}
expected = list(range(12))
# The generated stream has no B frames, so each probe must observe frame
# identities in input order. A sorted/multiset check would miss metadata from
# frame N being attached to a different frame after the mux.
for name, values in found.items():
    if values != expected:
        sys.exit(f"FAIL: {name}: expected ordered frame IDs 0..11, got {values}")
for stage in ("parser", "decoder"):
    if found[f"{stage} attached"] != found[f"{stage} retrieved"]:
        sys.exit(f"FAIL: {stage} metadata changed between attachment and retrieval")
print("PASS: parser and decoder metadata matched all 12 frames through nvstreammux; EOS")
PY
