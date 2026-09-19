#!/bin/sh
# Format / lint additive code only. Never touch NVIDIA trees.
# Usage: tools/lint.sh [fmt|lint]
#   fmt  — rewrite in place (clang-format, ruff format)
#   lint — check only (clang-format --dry-run, ruff, shellcheck)
set -e
ROOT=$(cd -- "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# Frozen seam headers: A8-owned, do not restyle.
SEAM='nvbufsurface_va.h
provider.h'

C_FILES=$(find src/libs tests docs/taskpackets/spikes \
    \( -name '*.c' -o -name '*.h' -o -name '*.cpp' -o -name '*.hpp' \) \
    -print | sort | while IFS= read -r f; do
        base=$(basename "$f")
        echo "$SEAM" | grep -qx "$base" && continue
        printf '%s\n' "$f"
    done)

PY_FILES="
tools/check-boundary.py
tools/check-link-edges.py
tools/gen-elements.py
tools/goldens/normalize.py
tools/goldens/diff.py
tools/fleet/gen-nvinfer-fixtures.py
tests/bindings/test_pyds_lite.py
src/bindings/pyds_lite/__init__.py
"

SH_FILES="tools/linker-oracle.sh tools/fleet/spawn-packet.sh tools/lint.sh scripts/fetch-models.sh"

need() {
    command -v "$1" >/dev/null 2>&1 || {
        echo "missing: $1 (brew install $1)" >&2
        exit 2
    }
}

mode=${1:-lint}

case "$mode" in
fmt)
    need clang-format
    need ruff
    # shellcheck disable=SC2086
    echo "$C_FILES" | xargs clang-format -i
    # shellcheck disable=SC2086
    ruff format $PY_FILES
    echo "formatted"
    ;;
lint)
    need clang-format
    need ruff
    need shellcheck
    # shellcheck disable=SC2086
    echo "$C_FILES" | xargs clang-format --dry-run -Werror
    # shellcheck disable=SC2086
    ruff format --check $PY_FILES
    # shellcheck disable=SC2086
    ruff check $PY_FILES
    # shellcheck disable=SC2086
    # Fail on warning+error; info/style nits are not a gate.
    shellcheck -S warning $SH_FILES
    echo "lint clean"
    ;;
*)
    echo "usage: tools/lint.sh [fmt|lint]" >&2
    exit 2
    ;;
esac
