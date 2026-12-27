#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
# NVIDIA's public DeepStream repository, pinned to one commit. Set
# MAINSTREAM_DATASETS_URL to use a mirror with the same directory layout.
BASE_URL=${MAINSTREAM_DATASETS_URL:-https://media.githubusercontent.com/media/NVIDIA/DeepStream/2a77198174b5d815a57c9ebd1bfd89ca7700ccb2}

MV3DT_PATH=src/apps/reference_apps/deepstream-tracker-3d-multi-view/assets/datasets.zip
MV3DT_SHA256=c5f84916042e7bf3126ebdc958b24f1f4824a09a99ea50428bef3963ed2a60aa
NUSCENES_PATH=src/apps/sample_apps/deepstream-3d-lidar-sensor-fusion/data/nuscene.tar.gz
NUSCENES_SHA256=1aad08a23b7e90f3ca625258526321aaa92032e22c7af6712819311cb8bca344

usage() {
    cat <<'EOF'
fetch-datasets.sh: download NVIDIA sample datasets that are not stored here

Usage:
  scripts/fetch-datasets.sh mv3dt      MV3DT camera clips (169 MB)
  scripts/fetch-datasets.sh nuscenes   nuScenes subset for BEVFusion (52 MB)
  scripts/fetch-datasets.sh all        both

Each file comes from NVIDIA's public DeepStream repository, is checked against
a pinned SHA-256, and is written to the path the sample expects. A file that is
already there and matches is kept.

The nuScenes subset is licensed CC BY-NC-SA 4.0, for non-commercial use only:
https://www.nuscenes.org/terms-of-use
EOF
}

file_sha256() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

partial=
trap '[ -z "$partial" ] || rm -f "$partial"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

fetch() { # path sha256
    dest=$ROOT/$1
    if [ -f "$dest" ] && [ "$(file_sha256 "$dest")" = "$2" ]; then
        echo "ok: $1"
        return 0
    fi
    command -v curl >/dev/null 2>&1 || {
        echo "fetch-datasets.sh: missing curl" >&2
        exit 1
    }
    mkdir -p "$(dirname "$dest")"
    partial=$dest.partial.$$
    echo "downloading: $1"
    curl -fL --retry 3 -o "$partial" "$BASE_URL/$1" || {
        echo "fetch-datasets.sh: download failed: $BASE_URL/$1" >&2
        exit 1
    }
    actual=$(file_sha256 "$partial")
    if [ "$actual" != "$2" ]; then
        echo "fetch-datasets.sh: SHA-256 mismatch for $1: expected $2, got $actual" >&2
        exit 1
    fi
    mv -f "$partial" "$dest"
    partial=
    echo "ok: $1"
}

fetch_nuscenes() {
    echo "nuScenes data is CC BY-NC-SA 4.0, non-commercial use only: https://www.nuscenes.org/terms-of-use"
    fetch "$NUSCENES_PATH" "$NUSCENES_SHA256"
}

[ $# -eq 1 ] || {
    usage >&2
    exit 2
}
case "$1" in
mv3dt) fetch "$MV3DT_PATH" "$MV3DT_SHA256" ;;
nuscenes) fetch_nuscenes ;;
all)
    fetch "$MV3DT_PATH" "$MV3DT_SHA256"
    fetch_nuscenes
    ;;
-h | --help) usage ;;
*)
    echo "fetch-datasets.sh: unknown dataset: $1" >&2
    usage >&2
    exit 2
    ;;
esac
