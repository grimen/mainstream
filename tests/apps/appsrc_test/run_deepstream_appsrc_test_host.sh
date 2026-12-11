#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# The deepstream-appsrc-test contract: one appsink metadata line for each raw
# frame and appsink EOS. Build the shipped sample through its upstream Makefile
# with mainstream libraries, including ms_cudart for the CUDA calls.
set -eu

[ "$#" -eq 5 ] || { echo "usage: $0 PLUGIN_DIR REPO_ROOT NVDGST_META NVDS_META CUDART" >&2; exit 2; }
plugin_dir=$1
repo_root=$2
nvdsgst_meta_lib=$3
nvds_meta_lib=$4
cudart_lib=$5
sample_dir=$repo_root/src/apps/sample_apps/deepstream-appsrc-test
cudart_inc=$repo_root/src/libs/ms_cudart/include
frames=8
width=160
height=120
fps=30

fail() { echo "FAIL: $*" >&2; exit 1; }
skip() { echo "SKIP: $*"; exit 0; }

[ -d "$plugin_dir" ] || fail "mainstream plugin directory is missing"
[ -f "$nvdsgst_meta_lib" ] || fail "nvdsgst_meta library is missing"
[ -f "$nvds_meta_lib" ] || fail "nvds_meta library is missing"
command -v make >/dev/null 2>&1 || fail "make is unavailable"
command -v pkg-config >/dev/null 2>&1 || fail "pkg-config is unavailable"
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
cp "$sample_dir/Makefile" "$sample_dir/deepstream_appsrc_test_app.c" "$work/"
gst_cflags=$(pkg-config --cflags gstreamer-1.0 gstreamer-app-1.0)
gst_libs=$(pkg-config --libs gstreamer-1.0 gstreamer-app-1.0)
make -s -C "$work" CUDA_VER=stub CC=cc \
    CFLAGS="-I$repo_root/includes -I$cudart_inc $gst_cflags -w" \
    LIBS="$nvdsgst_meta_lib $nvds_meta_lib $cudart_lib /opt/rocm/lib/libamdhip64.so $gst_libs ${MAINSTREAM_ARCHIVE_LDFLAGS:-}" >"$work/build.log" 2>&1 || {
        cat "$work/build.log" >&2
        fail "upstream Makefile build failed"
    }
app=$work/deepstream-appsrc-test
[ -x "$app" ] || fail "upstream Makefile did not produce the app"
echo "UPSTREAM_MAKEFILE: built shipped deepstream-appsrc-test"
export GST_REGISTRY=$work/registry.bin
export USE_NEW_NVSTREAMMUX=yes
export MAINSTREAM_CPU_NVMM_ALIAS=1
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
