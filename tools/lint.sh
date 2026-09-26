#!/bin/sh
# Format / lint additive code only. Never touch NVIDIA trees
# (src/gst-plugins, src/apps, src/utils except nvll_osd_hip is still NVIDIA-derived:
#  HIP kernels we own live under src/libs).
# Usage: tools/lint.sh [fmt|lint]
set -e
ROOT=$(cd -- "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# Frozen seam headers: A8-owned, do not restyle.
SEAM='nvbufsurface_va.h
provider.h'

list_c() {
    find src/libs src/apps/mainstream-app tests docs/taskpackets/spikes \
        \( -name '*.c' -o -name '*.h' -o -name '*.cpp' -o -name '*.hpp' \
        -o -name '*.cu' -o -name '*.hip' \) \
        -print 2>/dev/null | sort | while IFS= read -r f; do
        case "$f" in
            src/libs/analytics/nvds_analytics.cpp|src/libs/analytics/nvds_analytics.h|\
                src/libs/nvmsgconv/nvmsgconv.h) continue ;;
        esac
        base=$(basename "$f")
        echo "$SEAM" | grep -qx "$base" && continue
        printf '%s\n' "$f"
    done
}

list_py() {
    printf '%s\n' \
        tools/check-boundary.py \
        tools/check-link-edges.py \
        tools/gen-elements.py \
        tools/goldens/normalize.py \
        tools/goldens/diff.py \
        tools/fleet/gen-nvinfer-fixtures.py \
        tests/bindings/test_pyds_lite.py \
        tests/bindings/test_pynvvideocodec.py \
        tests/bindings/test_pyservicemaker.py \
        src/bindings/pyds_lite/__init__.py \
        src/bindings/PyNvVideoCodec.py \
        src/bindings/pynvvideocodec/__init__.py \
        src/bindings/pynvvideocodec/_gst.py \
        src/bindings/pynvvideocodec/decoder.py \
        src/bindings/pynvvideocodec/encoder.py \
        src/bindings/pyservicemaker/__init__.py \
        src/bindings/pyservicemaker/_gst.py \
        src/bindings/pyservicemaker/buffer.py \
        src/bindings/pyservicemaker/flow.py \
        src/bindings/pyservicemaker/osd.py \
        src/bindings/pyservicemaker/pipeline.py \
        src/bindings/pyservicemaker/probe.py
}

# Additive shell only — not NVIDIA scripts/install.sh etc.
list_sh() {
    find tools -maxdepth 1 -name '*.sh' -print
    find tools/fleet tools/goldens -name '*.sh' -print 2>/dev/null || true
    find scripts -maxdepth 1 \( -name 'fetch-models.sh' -o -name 'install-cpu-deps.sh' \
        -o -name 'check-devshell.sh' \) -print 2>/dev/null || true
    find tests -name '*.sh' -print 2>/dev/null || true
}

list_cmake() {
    find src/libs src/apps/mainstream-app tests -name 'CMakeLists.txt' -print 2>/dev/null | sort
}

need() {
    command -v "$1" >/dev/null 2>&1 || {
        echo "missing: $1 (nix develop, or install $1)" >&2
        exit 2
    }
}

have() { command -v "$1" >/dev/null 2>&1; }

C_FILES=$(list_c)
PY_FILES=$(list_py)
SH_FILES=$(list_sh | sort -u)
CMAKE_FILES=$(list_cmake)

mode=${1:-lint}

case "$mode" in
fmt)
    need clang-format
    need ruff
    if [ -n "$C_FILES" ]; then
        echo "$C_FILES" | xargs -r clang-format -i
    fi
    # shellcheck disable=SC2086
    ruff format $PY_FILES
    if have nixfmt && [ -f flake.nix ]; then
        nixfmt flake.nix
    fi
    if have cmake-format && [ -n "$CMAKE_FILES" ]; then
        echo "$CMAKE_FILES" | xargs -r cmake-format -i
    fi
    echo "formatted"
    ;;
lint)
    need clang-format
    need ruff
    need shellcheck
    if [ -n "$C_FILES" ]; then
        echo "$C_FILES" | xargs -r clang-format --dry-run -Werror
    fi
    # shellcheck disable=SC2086
    ruff format --check $PY_FILES
    # shellcheck disable=SC2086
    ruff check $PY_FILES
    if [ -n "$SH_FILES" ]; then
        # Fail on warning+error; info/style nits are not a gate.
        # shellcheck disable=SC2086
        shellcheck -S warning $SH_FILES
    fi
    if have nixfmt && [ -f flake.nix ]; then
        nixfmt --check flake.nix
    else
        echo "SKIP nixfmt (not installed)"
    fi
    if have statix && [ -f flake.nix ]; then
        statix check flake.nix
    else
        echo "SKIP statix (not installed)"
    fi
    if [ "${CMAKE_FORMAT:-0}" = 1 ] && have cmake-format && [ -n "$CMAKE_FILES" ]; then
        echo "$CMAKE_FILES" | xargs -r cmake-format --check
    else
        echo "SKIP cmake-format (set CMAKE_FORMAT=1 to gate; not default — would churn every packet CMakeLists)"
    fi
    if have clang-tidy && [ -f build/compile_commands.json ]; then
        echo "$C_FILES" | grep -E '\.(c|cpp)$' | xargs -r clang-tidy -p build --quiet || true
        echo "clang-tidy: ran (non-gating)"
    else
        echo "SKIP clang-tidy (need clang-tidy + build/compile_commands.json)"
    fi
    echo "lint clean"
    ;;
*)
    echo "usage: tools/lint.sh [fmt|lint]" >&2
    exit 2
    ;;
esac
