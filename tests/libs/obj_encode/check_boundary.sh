#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu
needed=$(readelf -d "$1" | sed -n 's/.*Shared library: \[\([^]]*\)\].*/\1/p')
if printf '%s\n' "$needed" | grep -Eq '^lib(nv|gstnv)'; then
    echo "closed-library dependency in libnvds_batch_jpegenc: $needed" >&2
    exit 1
fi
echo "obj_encode: no NVIDIA runtime dependency"
