#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Drive the unmodified reference app with a generated URI and bounded lifecycle.
set -eu
bin=$1
plugin_dir=$2
standin_dir=$3
config_dir=$4
app_dir=$5
cudart_inc=$6
cudart_lib=$7
nvmsg_source=$8
includes_dir=$9
shift 9
nvdsgst_meta_lib=$1
nvds_meta_lib=$2
fail() { echo "FAIL: $*" >&2; exit 1; }
skip() { echo "SKIP: $*"; exit 0; }
[ -x "$bin" ] || fail "CMake app build missing"
command -v make >/dev/null 2>&1 || fail "make unavailable"
command -v pkg-config >/dev/null 2>&1 || fail "pkg-config unavailable"
command -v timeout >/dev/null 2>&1 || skip "timeout unavailable"
command -v gst-launch-1.0 >/dev/null 2>&1 || skip "gst-launch unavailable"
command -v gst-inspect-1.0 >/dev/null 2>&1 || skip "gst-inspect unavailable"
for element in videotestsrc x264enc h264parse mp4mux uridecodebin; do
    GST_PLUGIN_PATH='' gst-inspect-1.0 "$element" >/dev/null 2>&1 ||
        skip "optional GStreamer element $element unavailable"
done
if ! GST_PLUGIN_PATH='' gst-inspect-1.0 avdec_h264 >/dev/null 2>&1 &&
   ! GST_PLUGIN_PATH='' gst-inspect-1.0 openh264dec >/dev/null 2>&1; then
    skip "optional H.264 decoder unavailable"
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/rt-source-host.XXXXXX")
trap 'rm -rf "$work"' EXIT
export GST_REGISTRY=$work/registry.bin
# Stage exact upstream Makefile and C source, plus CPU CUDA and nvmessage
# stand-ins. Overrides replace NVIDIA paths without editing upstream files.
cp "$app_dir/Makefile" "$app_dir/deepstream_test_rt_src_add_del.c" "$work/"
cp "$nvmsg_source" "$work/"
# gstnvdsmeta.h includes gst/video/video.h and gst/base/gstbasetransform.h.
# gstreamer-1.0.pc does not pull those in. Host gcc does not add them either.
gst_modules="gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0"
hip_lib=
if [ -f /opt/rocm/lib/libamdhip64.so ]; then
    hip_lib=/opt/rocm/lib/libamdhip64.so
fi
# shellcheck disable=SC2086
make -C "$work" CUDA_VER=stub \
    CFLAGS="-I$includes_dir -I$cudart_inc $(pkg-config --cflags $gst_modules)" \
    LIBS="$nvdsgst_meta_lib $nvds_meta_lib $cudart_lib $hip_lib $(pkg-config --libs $gst_modules) -lm ${MAINSTREAM_ARCHIVE_LDFLAGS:-}" >"$work/build.log" 2>&1 || {
        cat "$work/build.log"
        fail "unmodified upstream Makefile build failed"
    }
app_bin=$work/deepstream-test-rt-src-add-del
[ -x "$app_bin" ] || fail "upstream Makefile did not produce the app"
GST_PLUGIN_PATH='' gst-launch-1.0 -q videotestsrc num-buffers=3000 pattern=ball ! \
    video/x-raw,format=I420,width=160,height=90,framerate=30/1 ! \
    x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=30 ! \
    h264parse ! mp4mux ! filesink location="$work/source.mp4" >"$work/generate.log" 2>&1 ||
    fail "generated clip encode failed"
[ -s "$work/source.mp4" ] || fail "generated clip empty"
cp "$config_dir/dstest2_pgie_config.txt" "$work/dstest_pgie_config.txt"
cp "$config_dir/dstest2_sgie1_config.txt" "$work/dstest_sgie1_config.txt"
cp "$config_dir/dstest2_sgie2_config.txt" "$work/dstest_sgie2_config.txt"
cat >"$work/dstest_tracker_config.txt" <<EOF
[tracker]
tracker-width=64
tracker-height=64
gpu-id=0
enable-batch-process=1
EOF
export GST_PLUGIN_PATH=$plugin_dir:$standin_dir
# The stand-in registers only on request, with the private GST_REGISTRY above.
export MAINSTREAM_GST_TEST_STUBS=1
export GST_DEBUG_NO_COLOR=1
# No AMD device: nvvideoconvert's device output needs the opt-in host-backed
# NVMM alias, as the other CPU sample runs set it.
[ -e /dev/dri/renderD128 ] || export MAINSTREAM_CPU_NVMM_ALIAS=1
set +e
(cd "$work" && timeout -k 5 130 "$app_bin" "file://$work/source.mp4" 0 filesink 1) >"$work/run.log" 2>&1
rc=$?
set -e
cat "$work/run.log"
[ "$rc" -ne 124 ] || fail "sample deadlocked or left source pads stuck (130s timeout)"
[ "$rc" -eq 0 ] || fail "sample exited $rc"
! grep -q 'ERROR from element\|Failed to link\|could not be created' "$work/run.log" || fail "pipeline error"
grep -q '^All sources Stopped quitting' "$work/run.log" || fail "missing clean source teardown"
grep -q '^Deleting pipeline' "$work/run.log" || fail "pipeline did not clean up"
# The upstream app starts source 0 before its timed add loop and therefore
# prints no "Calling Start 0". Require its playback announcement and all four
# decodebin-to-mux links to prove that every stopped source was active.
[ "$(grep -c '^Now playing:' "$work/run.log" || true)" -eq 1 ] ||
    fail "initial source did not start playback"
[ "$(grep -c '^Decodebin linked to pipeline' "$work/run.log" || true)" -eq 4 ] ||
    fail "not all four sources linked to the mux"
for source in 0 1 2 3; do
    if [ "$source" -gt 0 ]; then
        [ "$(grep -c "^Calling Start $source " "$work/run.log" || true)" -eq 1 ] ||
            fail "source $source did not start exactly once"
    fi
    [ "$(grep -c "^Calling Stop $source " "$work/run.log" || true)" -eq 1 ] ||
        fail "source $source did not stop exactly once"
done
[ "$(grep -c '^STATE CHANGE SUCCESS 0x\|^STATE CHANGE ASYNC 0x' "$work/run.log" || true)" -eq 4 ] ||
    fail "not all four request pads were released"
echo 'PASS: unmodified runtime_source_add_delete started and stopped all four sources, released pads, and quit'
