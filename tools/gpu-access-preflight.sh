#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Confirm GPU access in this execution context before claiming a hardware gate ran.
set -eu

if [ ! -c /dev/kfd ]; then
    echo 'AMD GPU access unverified: /dev/kfd is hidden here. Retry the probe on the host.' >&2
    exit 2
fi

render_device=''
for candidate in /dev/dri/renderD*; do
    if [ -c "$candidate" ]; then
        render_device=$candidate
        break
    fi
done
if [ -z "$render_device" ]; then
    echo 'AMD GPU access unverified: no render node is visible here. Retry the probe on the host.' >&2
    exit 2
fi

if ! command -v rocminfo >/dev/null 2>&1; then
    echo 'AMD GPU access unverified: rocminfo is unavailable in this shell.' >&2
    exit 2
fi
if ! info=$(rocminfo 2>&1); then
    echo 'AMD GPU access unverified: rocminfo could not enumerate an agent in this shell.' >&2
    exit 2
fi
gpu=$(printf '%s\n' "$info" | awk '$1 == "Name:" && $2 ~ /^gfx[0-9]/ { print $2; exit }')
if [ -z "$gpu" ]; then
    echo 'AMD GPU access unverified: rocminfo reported no gfx compute agent.' >&2
    exit 2
fi

printf 'AMD GPU accessible: %s via /dev/kfd and %s\n' "$gpu" "$render_device"
