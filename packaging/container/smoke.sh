#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

if [ "$#" -ne 1 ]; then
    echo "usage: $0 IMAGE" >&2
    exit 2
fi
image=$1
if [ -n "${CONTAINER_CLI:-}" ]; then
    cli=$CONTAINER_CLI
elif command -v docker >/dev/null 2>&1; then
    cli=docker
else
    cli=podman
fi

"$cli" run --rm "$image" gst-inspect-1.0 nvstreammux >/dev/null
"$cli" run --rm "$image" python3 -c \
    'import pyds, pyservicemaker; assert pyds.NvDsFrameMeta; assert pyservicemaker.Pipeline'
"$cli" run --rm "$image" mainstream --version
"$cli" run --rm "$image" mainstream create /tmp/mainstream-smoke --template video
"$cli" run --rm "$image" test -x /opt/mainstream/scripts/fetch-models.sh

if [ "${SMOKE_GPU:-0}" = "1" ]; then
    dri=${MAINSTREAM_DRI_DEVICE:-/dev/dri/renderD128}
    "$cli" run --rm \
        --device /dev/kfd --device /dev/dri \
        -e HIP_VISIBLE_DEVICES=0 \
        -e MAINSTREAM_VA_RENDER_DEVICE="${dri##*renderD}" \
        "$image" \
        gst-launch-1.0 -q \
        nvvideotestsrc num-buffers=8 ! \
        'video/x-raw(memory:NVMM),format=NV12,width=1280,height=720' ! \
        nvvideoconvert disable-passthrough=1 ! \
        'video/x-raw(memory:NVMM),format=RGBA' ! fakesink
fi

printf 'PASS: %s (GPU=%s)\n' "$image" "${SMOKE_GPU:-0}"
