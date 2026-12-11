#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Contract test: lint selects changed additive files, never vendor baseline.
set -eu

command -v git >/dev/null 2>&1 || {
    echo 'SKIP: git not installed'
    exit 0
}
root=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
fixture=$(mktemp -d)
trap 'rm -rf "$fixture"' EXIT HUP INT TERM
mkdir -p "$fixture/tools/yolo_deepstream" "$fixture/src/libs/surface" "$fixture/src/apps/mainstream-app" \
    "$fixture/tests" "$fixture/docs/taskpackets/spikes" "$fixture/bin"
cp "$root/tools/lint.sh" "$fixture/tools/lint.sh"

cat > "$fixture/src/libs/vendor.c" <<'EOF'
/* SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
int vendor( void ){return 1;}
EOF
cat > "$fixture/src/libs/owned.c" <<'EOF'
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
int owned(void) { return 1; }
EOF
cat > "$fixture/src/libs/untouched.c" <<'EOF'
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
int untouched(void) { return 1; }
EOF
git -C "$fixture" init -q
git -C "$fixture" config user.email lint-scope@example.invalid
git -C "$fixture" config user.name 'Lint scope test'
git -C "$fixture" add .
git -C "$fixture" commit -qm baseline
git -C "$fixture" branch -f main
git -C "$fixture" checkout -qb packet/test

printf '\nint vendor_added( void ){return 2;}\n' >> "$fixture/src/libs/vendor.c"
printf '\nint owned_added(void) { return 2; }\n' >> "$fixture/src/libs/owned.c"
git -C "$fixture" add src/libs/owned.c
cat > "$fixture/src/libs/new.c" <<'EOF'
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
int new_file(void) { return 3; }
EOF
cat > "$fixture/src/libs/surface/nvbufsurface_va.h" <<'EOF'
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
int frozen_header;
EOF
cat > "$fixture/tests/test_owned.py" <<'EOF'
# SPDX-FileCopyrightText: 2026 mainstream contributors
assert True
EOF
cat > "$fixture/tools/owned.sh" <<'EOF'
#!/bin/sh
exit 0
EOF
cat > "$fixture/tools/yolo_deepstream/vendor.py" <<'EOF'
# NVIDIA-owned tool
assert True
EOF
cat > "$fixture/tools/yolo_deepstream/vendor.sh" <<'EOF'
#!/bin/sh
# NVIDIA-owned tool
exit 0
EOF

cat > "$fixture/bin/clang-format" <<'EOF'
#!/bin/sh
for arg do
    printf '%s\n' "$arg" >> "$LINT_FORMAT_LOG"
    case "$arg" in
        *unformatted.c) exit 42 ;;
    esac
done
EOF
cat > "$fixture/bin/ruff" <<'EOF'
#!/bin/sh
printf '%s\n' "$@" >> "$LINT_RUFF_LOG"
exit 0
EOF
cat > "$fixture/bin/shellcheck" <<'EOF'
#!/bin/sh
printf '%s\n' "$@" >> "$LINT_SHELL_LOG"
exit 0
EOF
chmod +x "$fixture/bin/clang-format" "$fixture/bin/ruff" "$fixture/bin/shellcheck"
PATH="$fixture/bin:$PATH"
LINT_FORMAT_LOG="$fixture/formatted"
LINT_RUFF_LOG="$fixture/ruff"
LINT_SHELL_LOG="$fixture/shellcheck"
export PATH LINT_FORMAT_LOG LINT_RUFF_LOG LINT_SHELL_LOG

sh "$fixture/tools/lint.sh" lint > "$fixture/lint.out"
grep -Fq 'src/libs/owned.c' "$LINT_FORMAT_LOG"
grep -Fq 'src/libs/new.c' "$LINT_FORMAT_LOG"
grep -Fq 'tests/test_owned.py' "$LINT_RUFF_LOG"
grep -Fq 'tools/owned.sh' "$LINT_SHELL_LOG"
if grep -Fq 'tools/yolo_deepstream/' "$LINT_RUFF_LOG" "$LINT_SHELL_LOG"; then
    echo 'lint passed NVIDIA tools to ruff or shellcheck' >&2
    exit 1
fi
if grep -Eq 'src/libs/(vendor|untouched)\.c|nvbufsurface_va\.h' "$LINT_FORMAT_LOG"; then
    echo 'lint passed vendor, baseline, or frozen source to clang-format' >&2
    cat "$LINT_FORMAT_LOG" >&2
    exit 1
fi

: > "$LINT_FORMAT_LOG"
sh "$fixture/tools/lint.sh" fmt > "$fixture/fmt.out"
grep -Fq 'src/libs/owned.c' "$LINT_FORMAT_LOG"
if grep -Eq 'src/libs/(vendor|untouched)\.c|nvbufsurface_va\.h' "$LINT_FORMAT_LOG"; then
    echo 'fmt passed vendor, baseline, or frozen source to clang-format' >&2
    cat "$LINT_FORMAT_LOG" >&2
    exit 1
fi

cat > "$fixture/src/libs/unformatted.c" <<'EOF'
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
int unformatted( void ){return 1;}
EOF
if sh "$fixture/tools/lint.sh" lint > "$fixture/bad.out" 2>&1; then
    echo 'lint accepted a malformed changed additive file' >&2
    exit 1
fi
git -C "$fixture" branch -D main >/dev/null
if sh "$fixture/tools/lint.sh" lint > "$fixture/no-base.out" 2>&1; then
    echo 'lint accepted a checkout without a main base' >&2
    exit 1
fi
grep -Fq 'lint needs main' "$fixture/no-base.out"
echo 'lint scope contract: ok'
