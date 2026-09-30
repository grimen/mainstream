#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Build the unchanged sample source with its shipped Makefile and run REST acceptance.
set -eu

[ "$#" -eq 9 ] || { echo "usage: $0 REPO TEST_DIR YAML_LIB REST_LIB OTEL_LIB GST_META_LIB META_LIB PLUGINS LOGGER" >&2; exit 2; }
repo=$1
test_dir=$2
yaml_lib=$3
rest_lib=$4
otel_lib=$5
gst_meta_lib=$6
meta_lib=$7
plugins=$8
logger=$9
sample=$repo/src/apps/sample_apps/deepstream-server
stubs=$repo/tests/libs/gstelements/eglsink/stubs
message=$repo/src/gst-utils/gstnvdscustomhelper

for tool in make cc pkg-config python3; do
    command -v "$tool" >/dev/null 2>&1 || { echo "SKIP: $tool unavailable"; exit 0; }
done

work=$(mktemp -d "${TMPDIR:-/tmp}/deepstream-server-make.XXXXXX")
trap 'rm -rf "$work"' EXIT
cp "$sample/Makefile" "$sample/deepstream_server_app.cpp" \
   "$sample/rest_server_callbacks.h" "$test_dir/host_unused_rest_stubs.cpp" "$work/"

# gstnvdsmeta.h includes gst/video/video.h. gstreamer-1.0.pc does not.
gst_cflags=$(pkg-config --cflags gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0 yaml-cpp jsoncpp)
gst_libs=$(pkg-config --libs gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0 yaml-cpp jsoncpp gmodule-2.0)
# libnvds_rest_server.a calls nvds_otel_*. The sample Makefile is unchanged
# and a static archive does not carry CMake's PUBLIC link, so OpenSSL has
# to follow libnvds_otel.a on this line.
ssl_libs=$(pkg-config --libs openssl)
includes="-I$repo/includes -I$sample -I$repo/src/apps/common/includes -I$message -I$stubs $gst_cflags"
# The include flags from pkg-config must be separate compiler arguments.
# shellcheck disable=SC2086
cc -c "$stubs/cuda_runtime_stub.c" -o "$work/cuda_runtime_stub.o" $includes
# shellcheck disable=SC2086
cc -c "$message/gst-nvdscustommessage.c" -o "$work/gst-nvdscustommessage.o" $includes
# shellcheck disable=SC2086
cc -c "$repo/tests/apps/test3_multiuri/gst_nvmessage_standin.c" \
    -o "$work/gst_nvmessage_standin.o" $includes

make -s -C "$work" CUDA_VER=stub \
    CFLAGS="$includes -std=c++17 -w" \
    OBJS='deepstream_server_app.o host_unused_rest_stubs.o cuda_runtime_stub.o gst-nvdscustommessage.o gst_nvmessage_standin.o' \
    LIBS="$yaml_lib $rest_lib $otel_lib $gst_meta_lib $meta_lib $gst_libs $ssl_libs -lm -pthread -Wl,--export-dynamic" \
    >"$work/build.log" 2>&1 || {
        cat "$work/build.log" >&2
        echo "FAIL: upstream Makefile build failed" >&2
        exit 1
    }
[ -x "$work/deepstream-server-app" ] || { echo "FAIL: upstream Makefile produced no app" >&2; exit 1; }
echo "UPSTREAM_MAKEFILE: built unchanged deepstream-server source"
python3 "$test_dir/test_server_rest.py" "$work/deepstream-server-app" "$plugins" \
        "$logger" "$sample/dsserver_config.yml"
