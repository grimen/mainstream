#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
COVERAGE_SUBMODULES="examples/nvidia/deepstream_reference_apps examples/nvidia/deepstream_python_apps
examples/nvidia/yolo_deepstream examples/nvidia/deepstream_tao_apps examples/savant"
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

# The example apps are configure- and test-time inputs. Check them out on the
# host: a worktree's .git points outside the mounted tree.
# shellcheck disable=SC2086
git -C "$ROOT" submodule update --init $COVERAGE_SUBMODULES

exec "$cli" run --rm -v "$ROOT:/src" -w /src \
    -e COVERAGE_BUILD_DIR=/tmp/mainstream-coverage-build \
    -e COVERAGE_REPORT_DIR=/src/build/coverage-report \
    -e PYTHONDONTWRITEBYTECODE=1 \
    rocm/dev-ubuntu-24.04:7.2 bash -c '
    set -e
    sh scripts/install-cpu-deps.sh
    sh scripts/install-amd-build-deps.sh
    sh tools/coverage/install-coverage-deps.sh
    sh tools/coverage/coverage-entrypoint.sh sh scripts/coverage.sh
'
