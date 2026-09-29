#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Assert the Nix CPU shell (or an equivalent host env) has what CMake/tests need.
# GPU extras (hipcc) are required only when /dev/kfd exists.
# Usage: nix develop --command sh scripts/check-devshell.sh
set -eu

fail=0
need_pc() {
    if pkg-config --exists "$1"; then
        echo "OK  pc $1"
    else
        echo "MISS pc $1" >&2
        fail=1
    fi
}
need_el() {
    if gst-inspect-1.0 "$1" >/dev/null 2>&1; then
        echo "OK  gst $1"
    else
        echo "MISS gst $1" >&2
        fail=1
    fi
}
need_cmd() {
    if command -v "$1" >/dev/null 2>&1; then
        echo "OK  cmd $1"
    else
        echo "MISS cmd $1" >&2
        fail=1
    fi
}

need_cmd cmake
need_cmd cc
need_cmd pkg-config
need_cmd python3
need_cmd nm
need_cmd clang-format
need_cmd ruff
need_cmd shellcheck
need_cmd nixfmt
need_cmd statix
need_cmd cmake-format
need_cmd clang-tidy
need_pc gstreamer-1.0
need_pc gstreamer-base-1.0
need_pc gstreamer-video-1.0
need_pc gstreamer-app-1.0
need_pc gstreamer-check-1.0
need_pc glib-2.0
need_pc yaml-cpp
need_pc rdkafka
need_pc hiredis
need_pc librabbitmq
need_pc libmosquitto
need_pc libcjson
# shellcheck disable=SC2086
if ${CC:-cc} ${CFLAGS:-} -x c -fsyntax-only - <<'EOF'
#include <mosquitto.h>
int main(void) { return 0; }
EOF
then
    echo "OK  header mosquitto.h"
else
    echo "MISS usable mosquitto.h (check cJSON headers)" >&2
    fail=1
fi
# shellcheck disable=SC2086
if ${CC:-cc} ${CFLAGS:-} -x c -fsyntax-only - <<'EOF'
#include <gst/video/video.h>
int main(void) { return 0; }
EOF
then
    echo "OK  header gst/video/video.h"
else
    echo "MISS gst/video/video.h (Nix gst-plugins-base include path)" >&2
    fail=1
fi
need_pc libva
need_pc libva-drm
need_pc libdrm
need_el filesrc
need_el videotestsrc
need_el h264parse
need_el x264enc
need_el mp4mux
need_el matroskamux
need_el avdec_h264
need_el avenc_mpeg4

if [ -e /dev/kfd ]; then
    need_cmd hipcc
    if [ ! -f /opt/rocm/include/hip/hip_runtime_api.h ]; then
        echo "MISS host HIP headers (/opt/rocm)" >&2
        fail=1
    else
        echo "OK  host HIP headers"
    fi
else
    echo "SKIP hipcc (no /dev/kfd)"
fi

if python3 -c 'import numpy' >/dev/null 2>&1; then
    echo "OK  python numpy"
else
    echo "MISS python numpy (pyds suite imports it)" >&2
    fail=1
fi

if [ "$fail" -ne 0 ]; then
    echo "check-devshell: FAIL" >&2
    exit 1
fi
echo "check-devshell: ok"
