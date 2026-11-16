#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BUILD=${CLI_BUILD_DIR:-"$ROOT/build/cli"}
VENV="$BUILD/venv"
DIST="$BUILD/dist"
STAGE="$BUILD/mainstream-cli-linux-x86_64"
ARCHIVE="$BUILD/mainstream-cli-linux-x86_64.tar.gz"

python3 -m venv "$VENV"
"$VENV/bin/pip" install -q pyinstaller==6.22.3
"$VENV/bin/pyinstaller" --clean --noconfirm \
    --workpath "$BUILD/work" --distpath "$DIST" \
    "$ROOT/packaging/cli/mainstream.spec"

"$DIST/mainstream" --version
mkdir -p "$STAGE"
cp "$DIST/mainstream" "$STAGE/mainstream"
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$STAGE/"
tmp=$BUILD/create-smoke
rm -rf "$tmp"
"$DIST/mainstream" create "$tmp" --template video
test -f "$tmp/mainstream.toml"
rm -rf "$tmp"
tar -C "$BUILD" -czf "$ARCHIVE" "$(basename "$STAGE")"
(cd "$BUILD" && sha256sum "$(basename "$ARCHIVE")" >"$(basename "$ARCHIVE").sha256")
printf 'PASS: standalone CLI %s\n' "$ARCHIVE"
