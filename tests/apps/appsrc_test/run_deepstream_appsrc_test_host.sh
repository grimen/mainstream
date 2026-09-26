#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# The deepstream-appsrc-test contract: one appsink metadata line for each raw
# frame and appsink EOS. Input/config are generated; the app is built from the
# sample source with only the recorded appsink EOS patch.
set -eu

[ "$#" -eq 2 ] || { echo "usage: $0 APP PLUGIN_DIR" >&2; exit 2; }
app=$1
plugin_dir=$2
frames=8
width=160
height=120
fps=30

fail() { echo "FAIL: $*" >&2; exit 1; }
skip() { echo "SKIP: $*"; exit 0; }

[ -x "$app" ] || fail "app binary is missing"
[ -d "$plugin_dir" ] || fail "mainstream plugin directory is missing"
command -v gst-launch-1.0 >/dev/null 2>&1 || skip "gst-launch-1.0 is unavailable"
command -v gst-inspect-1.0 >/dev/null 2>&1 || skip "gst-inspect-1.0 is unavailable"

export GST_PLUGIN_PATH=$plugin_dir
for element in videotestsrc filesink appsrc appsink capsfilter tee; do
    gst-inspect-1.0 "$element" >/dev/null 2>&1 || skip "$element is unavailable"
done
for element in nvvideoconvert nvstreammux nvinfer nvdsosd nveglglessink; do
    gst-inspect-1.0 "$element" >/dev/null 2>&1 || fail "$element factory is missing"
done

work=$(mktemp -d "${TMPDIR:-/tmp}/appsrc-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
export GST_REGISTRY=$work/registry.bin
export USE_NEW_NVSTREAMMUX=yes
unset DISPLAY WAYLAND_DISPLAY || true

gst-launch-1.0 -q videotestsrc num-buffers=$frames pattern=ball ! \
    "video/x-raw,format=NV12,width=$width,height=$height,framerate=$fps/1" ! \
    filesink location="$work/input.nv12" >"$work/generate.log" 2>&1 || {
        cat "$work/generate.log" >&2
        fail "could not generate raw frames"
    }
expected_bytes=$((frames * width * height * 3 / 2))
actual_bytes=$(wc -c < "$work/input.nv12" | tr -d ' ')
[ "$actual_bytes" -eq "$expected_bytes" ] || fail "raw input is $actual_bytes bytes, expected $expected_bytes"

# The shipped nvinfer supports a missing model as dummy passthrough on cpu-ci.
# The app always opens this cwd-relative filename.
cat > "$work/dstest_appsrc_config.txt" <<EOF
[property]
gpu-id=0
net-scale-factor=0.00392156862745098
onnx-file=missing_pgie.onnx
batch-size=1
network-mode=2
process-mode=1
num-detected-classes=4
gie-unique-id=1
cluster-mode=2
EOF

set +e
(cd "$work" && "$app" input.nv12 "$width" "$height" "$fps" NV12) > "$work/run.log" 2>&1
rc=$?
set -e
cat "$work/run.log"
[ "$rc" -eq 0 ] || fail "app exited $rc"
! grep -q 'ERROR from element' "$work/run.log" || fail "pipeline posted an error"
grep -q '^End of stream$' "$work/run.log" || fail "pipeline did not reach EOS"
grep -q '^EOS received in Appsink' "$work/run.log" || fail "appsink did not report EOS"

# Count and sequence the app's own output; a partial run must not pass.
awk -v expected="$frames" '
    /^Frame Number = / {
        if ($4 != count) bad = 1
        if (NF != 20 || $5 != "Number" || $6 != "of" || $7 != "objects" ||
            $8 != "=" || $9 !~ /^[0-9]+$/ ||
            $10 != "Vehicle" || $11 != "Count" || $12 != "=" ||
            $13 !~ /^[0-9]+$/ || $14 != "Person" || $15 != "Count" ||
            $16 != "=" || $17 !~ /^[0-9]+$/ || $18 != "PTS" ||
            $19 != "=" || $20 !~ /^[0-9]+:[0-9][0-9]:[0-9][0-9]\.[0-9]+$/)
            bad = 1
        count++
    }
    END {
        if (bad || count != expected) {
            printf "FAIL: expected Frame Number = 0..%d, saw %d frames (ordered=%s)\n", expected-1, count, bad ? "no" : "yes" > "/dev/stderr"
            exit 1
        }
    }
' "$work/run.log" || exit 1

echo "PASS: $frames raw frames reached appsink with metadata and EOS"
