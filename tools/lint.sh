#!/bin/sh
# Format / lint additive files changed by this packet. Never touch NVIDIA trees.
# Usage: tools/lint.sh [fmt|lint]
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

case "${1:-lint}" in
    fmt | lint) mode=${1:-lint} ;;
    *) echo "usage: tools/lint.sh [fmt|lint]" >&2; exit 2 ;;
esac

# Compare the packet with its pull-request base (main). Include working-tree
# and untracked files so local lint runs before a commit as well as after it.
if git rev-parse --verify --quiet refs/remotes/origin/main >/dev/null; then
    base_ref=origin/main
elif git rev-parse --verify --quiet refs/heads/main >/dev/null; then
    base_ref=main
else
    echo 'lint needs main (local or origin tracking ref)' >&2
    exit 2
fi
base_commit=$(git merge-base HEAD "$base_ref") || {
    echo "lint cannot find a merge base with $base_ref" >&2
    exit 2
}
echo "lint scope: changes since $base_ref ($(git rev-parse --short "$base_commit"))"

changed_paths() {
    git diff --name-only --diff-filter=ACMRT "$base_commit" --
    git ls-files --others --exclude-standard
}
CHANGED_FILES=$(changed_paths | LC_ALL=C sort -u)

is_changed() {
    printf '%s\n' "$CHANGED_FILES" | grep -Fxq "$1"
}

# Only mainstream-authored C-family files may be restyled. A packet may touch
# an NVIDIA file with a change notice, but that does not grant format ownership.
list_c() {
    printf '%s\n' "$CHANGED_FILES" | while IFS= read -r f; do
        case "$f" in
            src/libs/* | src/apps/mainstream-app/* | tests/* | docs/taskpackets/spikes/*) ;;
            *) continue ;;
        esac
        case "$f" in
            *.c | *.h | *.cpp | *.hpp | *.cu | *.hip) ;;
            *) continue ;;
        esac
        case "$f" in
            src/libs/surface/nvbufsurface_va.h | src/libs/infer/providers/provider.h) continue ;;
        esac
        [ -f "$f" ] || continue
        head -n 20 "$f" | grep -Eiq 'SPDX-FileCopyrightText:.*mainstream contributors' || continue
        if head -n 20 "$f" | grep -Eiq 'SPDX-FileCopyrightText:.*NVIDIA'; then
            continue
        fi
        printf '%s\n' "$f"
    done
}

list_py() {
    printf '%s\n' "$CHANGED_FILES" | while IFS= read -r f; do
        [ -f "$f" ] || continue
        case "$f" in *.py) ;; *) continue ;; esac
        case "$f" in
            tools/*.py)
                dir=$(dirname -- "$f")
                case "$dir" in tools | tools/fleet | tools/goldens | tools/mainstream_cli | tools/mainstream_cli/*) ;; *) continue ;; esac
                ;;
            tests/* | src/bindings/* | src/apps/mainstream-app/*) ;;
            *) continue ;;
        esac
        printf '%s\n' "$f"
    done
}

# The scripts/install.sh tree is NVIDIA-derived; only these host setup scripts
# are owned by this project.
list_sh() {
    printf '%s\n' "$CHANGED_FILES" | while IFS= read -r f; do
        [ -f "$f" ] || continue
        case "$f" in *.sh) ;; *) continue ;; esac
        case "$f" in
            tools/*.sh)
                dir=$(dirname -- "$f")
                case "$dir" in tools | tools/fleet | tools/goldens) ;; *) continue ;; esac
                ;;
            tests/* | scripts/fetch-models.sh | scripts/fetch-datasets.sh | scripts/install-cpu-deps.sh | scripts/check-devshell.sh | scripts/bootstrap-dev.sh) ;;
            *) continue ;;
        esac
        printf '%s\n' "$f"
    done
}

list_cmake() {
    printf '%s\n' "$CHANGED_FILES" | while IFS= read -r f; do
        [ -f "$f" ] || continue
        case "$f" in
            src/libs/*/CMakeLists.txt | src/apps/mainstream-app/CMakeLists.txt | tests/*/CMakeLists.txt) printf '%s\n' "$f" ;;
        esac
    done
}

need() {
    command -v "$1" >/dev/null 2>&1 || {
        echo "missing: $1 (nix develop, or install $1)" >&2
        exit 2
    }
}
have() { command -v "$1" >/dev/null 2>&1; }

# Find a clang-format that runs from this POSIX shell. The Nix shell's
# clang-format is a #!/bin/sh wrapper written in bash syntax: under dash it
# prints "[[: not found" and may stop before formatting. It only adds include
# paths, which clang-format does not use, so run the clang-format-unwrapped
# binary beside it; failing that, run a #!/bin/sh script with bash.
clang_format() {
    "$CLANG_FORMAT_SHELL" "$CLANG_FORMAT_BIN" "$@"
}
resolve_clang_format() {
    need clang-format
    CLANG_FORMAT_BIN=$(command -v clang-format)
    CLANG_FORMAT_SHELL='command'
    dir=$(dirname -- "$CLANG_FORMAT_BIN")
    if [ -x "$dir/clang-format-unwrapped" ]; then
        CLANG_FORMAT_BIN=$dir/clang-format-unwrapped
    elif head -c 2 "$CLANG_FORMAT_BIN" | grep -q '^#!' && have bash; then
        CLANG_FORMAT_SHELL=bash
    fi
    # Prove it checks formatting before trusting its verdict on the packet: it
    # must reject an unformatted file and accept a formatted one.
    probe=$(mktemp -d)
    printf 'int  probe( void ){return 0;}\n' > "$probe/unformatted.c"
    printf 'int probe(void) { return 0; }\n' > "$probe/formatted.c"
    if clang_format --style=LLVM --dry-run -Werror "$probe/unformatted.c" >/dev/null 2>&1 ||
        ! clang_format --style=LLVM --dry-run -Werror "$probe/formatted.c" >/dev/null 2>&1; then
        rm -rf "$probe"
        echo "clang-format self-test failed: $CLANG_FORMAT_BIN does not check formatting" >&2
        exit 2
    fi
    rm -rf "$probe"
}

C_FILES=$(list_c)
PY_FILES=$(list_py)
SH_FILES=$(list_sh)
CMAKE_FILES=$(list_cmake)

case "$mode" in
fmt)
    resolve_clang_format
    need ruff
    if [ -n "$C_FILES" ]; then
        printf '%s\n' "$C_FILES" | while IFS= read -r f; do clang_format -i "$f"; done
    fi
    if [ -n "$PY_FILES" ]; then
        printf '%s\n' "$PY_FILES" | while IFS= read -r f; do ruff format "$f"; done
    fi
    if have nixfmt && is_changed flake.nix; then nixfmt flake.nix; fi
    if have cmake-format && [ -n "$CMAKE_FILES" ]; then
        printf '%s\n' "$CMAKE_FILES" | while IFS= read -r f; do cmake-format -i "$f"; done
    fi
    echo 'formatted changed additive files'
    ;;
lint)
    resolve_clang_format
    need ruff
    need shellcheck
    if [ -n "$C_FILES" ]; then
        printf '%s\n' "$C_FILES" | while IFS= read -r f; do clang_format --dry-run -Werror "$f"; done
    fi
    if [ -n "$PY_FILES" ]; then
        printf '%s\n' "$PY_FILES" | while IFS= read -r f; do
            ruff format --check "$f"
            ruff check "$f"
        done
    fi
    if [ -n "$SH_FILES" ]; then
        printf '%s\n' "$SH_FILES" | while IFS= read -r f; do shellcheck -S warning "$f"; done
    fi
    if have nixfmt && is_changed flake.nix; then
        nixfmt --check flake.nix
    else
        echo 'SKIP nixfmt (flake.nix unchanged or nixfmt unavailable)'
    fi
    if have statix && is_changed flake.nix; then
        statix check flake.nix
    else
        echo 'SKIP statix (flake.nix unchanged or statix unavailable)'
    fi
    if [ "${CMAKE_FORMAT:-0}" = 1 ] && have cmake-format && [ -n "$CMAKE_FILES" ]; then
        printf '%s\n' "$CMAKE_FILES" | while IFS= read -r f; do cmake-format --check "$f"; done
    else
        echo 'SKIP cmake-format (set CMAKE_FORMAT=1 to gate changed CMakeLists)'
    fi
    if have clang-tidy && [ -f build/compile_commands.json ] && [ -n "$C_FILES" ]; then
        printf '%s\n' "$C_FILES" | while IFS= read -r f; do
            case "$f" in *.c | *.cpp) clang-tidy -p build --quiet "$f" || true ;; esac
        done
        echo 'clang-tidy: ran (non-gating)'
    else
        echo 'SKIP clang-tidy (need changed C/C++ files and compile_commands.json)'
    fi
    echo 'lint clean'
    ;;
esac
