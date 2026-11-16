#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ -n "${CONTAINER_CLI:-}" ]; then
    cli=$CONTAINER_CLI
elif command -v podman >/dev/null 2>&1; then
    cli=podman
elif command -v docker >/dev/null 2>&1; then
    cli=docker
else
    echo "coverage requires podman/docker or preinstalled host dependencies" >&2
    exit 1
fi

exec "$cli" run --rm -v "$ROOT:/src" -w /src \
    -e COVERAGE_BUILD_DIR=/tmp/mainstream-coverage-build \
    -e COVERAGE_REPORT_DIR=/src/build/coverage-report \
    rocm/dev-ubuntu-24.04:7.2 bash -c '
    set -e
    sh scripts/install-cpu-deps.sh
    sh scripts/install-amd-build-deps.sh
    python3 -m pip install --break-system-packages gcovr==8.8
    sh scripts/coverage.sh
'
