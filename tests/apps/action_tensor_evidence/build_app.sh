#!/bin/sh
# Compile the unmodified deepstream-3d-action-recognition sources.
# CUDA and gst_nvmessage come from test-owned stubs. The sample is not edited.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../../.." && pwd)
APP="$ROOT/src/apps/sample_apps/deepstream-3d-action-recognition"
OUT="$ROOT/build/deepstream-3d-action-recognition"
HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
PKG=$(pkg-config --cflags --libs gstreamer-1.0)
g++ -o "$OUT" -std=c++17 -fPIC \
    -I"$HERE" \
    -I"$ROOT/includes" \
    -I"$ROOT/src/gst-plugins/gst-nvdspreprocess/include" \
    "$APP/deepstream_3d_action_recognition.cpp" \
    "$APP/deepstream_action_config_parse.cpp" \
    "$HERE/cuda_stub.cpp" \
    "$HERE/gst_nvmessage_stub.c" \
    -L"$ROOT/build/libs/nvds_meta" -L"$ROOT/build/libs/nvdsgst_meta" \
    -lnvdsgst_meta -lnvds_meta \
    $PKG -lm
echo "APP $OUT"
