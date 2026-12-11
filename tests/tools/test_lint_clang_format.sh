#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Contract test: tools/lint.sh really runs clang-format, both with the Nix
# shell's clang-format wrapper (a #!/bin/sh script that uses bash syntax and
# execs clang-format-unwrapped) and with a plain host binary. lint fails on an
# unformatted changed file, passes once fmt has formatted it, and fails when
# the clang-format it finds does not check anything.
set -eu

command -v git >/dev/null 2>&1 || {
    echo 'SKIP: git not installed'
    exit 0
}
root=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
real=$(command -v clang-format 2>/dev/null) || {
    echo 'SKIP: clang-format not installed'
    exit 0
}
if [ -x "$(dirname -- "$real")/clang-format-unwrapped" ]; then
    real=$(dirname -- "$real")/clang-format-unwrapped
fi
case "$real" in /*) ;; *) real=$(pwd)/$real ;; esac

fixture=$(mktemp -d)
trap 'rm -rf "$fixture"' EXIT HUP INT TERM
repo=$fixture/repo
mkdir -p "$repo/tools" "$repo/tests"
cp "$root/tools/lint.sh" "$repo/tools/lint.sh"
cp "$root/.clang-format" "$repo/.clang-format"
git -C "$repo" init -q
git -C "$repo" config user.email lint-format@example.invalid
git -C "$repo" config user.name 'Lint format test'
git -C "$repo" add .
git -C "$repo" commit -qm baseline
git -C "$repo" branch -f main
git -C "$repo" checkout -qb packet/test

unformatted() {
    cat > "$repo/tests/owned.c" <<'EOF'
/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
int  owned( void ){return 1;}
EOF
}

failures=0
fail() {
    echo "FAIL: $*" >&2
    failures=$((failures + 1))
}

# ruff and shellcheck are required by lint but get no files here.
toolbin() {
    mkdir -p "$1"
    printf '#!/bin/sh\nexit 0\n' > "$1/ruff"
    printf '#!/bin/sh\nexit 0\n' > "$1/shellcheck"
    chmod +x "$1/ruff" "$1/shellcheck"
}

# Run lint/fmt with $1 first on PATH. Output goes to $fixture/<name>.out.
run() {
    bin=$1 mode=$2 name=$3
    PATH="$bin:$PATH" sh "$repo/tools/lint.sh" "$mode" > "$fixture/$name.out" 2>&1
}

# A working clang-format setup: lint rejects the unformatted file, prints no
# shell errors, fmt formats it, and lint then passes.
check_working() {
    bin=$1 label=$2
    unformatted
    if run "$bin" lint "$label-lint-bad"; then
        fail "$label: lint accepted an unformatted changed file"
    fi
    grep -q 'clang-format-violations' "$fixture/$label-lint-bad.out" ||
        fail "$label: lint did not report clang-format violations"
    if grep -Eq 'not found|syntax error' "$fixture/$label-lint-bad.out"; then
        fail "$label: lint ran clang-format through a shell that cannot run it"
    fi
    run "$bin" fmt "$label-fmt" || fail "$label: fmt failed"
    if grep -Eq 'not found|syntax error' "$fixture/$label-fmt.out"; then
        fail "$label: fmt ran clang-format through a shell that cannot run it"
    fi
    if grep -Fq 'int  owned( void )' "$repo/tests/owned.c"; then
        fail "$label: fmt left the changed file unformatted"
    fi
    run "$bin" lint "$label-lint-good" || fail "$label: lint rejected a formatted file"
    grep -Fq 'lint clean' "$fixture/$label-lint-good.out" || fail "$label: no 'lint clean'"
    rm -f "$fixture"/*.out
}

# Host: clang-format is the binary itself.
host=$fixture/host
toolbin "$host"
ln -s "$real" "$host/clang-format"
check_working "$host" host

# Nix shell: the wrapper is a #!/bin/sh script with bash syntax that execs the
# unwrapped binary next to it. /bin/sh may be dash, which stops at the bash
# syntax (set -e makes that fatal here).
nix=$fixture/nix
toolbin "$nix"
ln -s "$real" "$nix/clang-format-unwrapped"
cat > "$nix/clang-format" <<'EOF'
#!/bin/sh
set -e
extend=true
for arg in "$@"; do
    [[ "$arg" == --query-driver* ]] && extend=false
done
exec "$(dirname "$0")/clang-format-unwrapped" "$@"
EOF
chmod +x "$nix/clang-format"
check_working "$nix" nix

# A bash wrapper with no unwrapped binary beside it.
wrapped=$fixture/wrapped
toolbin "$wrapped"
cat > "$wrapped/clang-format" <<EOF
#!/bin/sh
set -e
for arg in "\$@"; do
    [[ "\$arg" == --query-driver* ]] && :
done
exec "$real" "\$@"
EOF
chmod +x "$wrapped/clang-format"
if command -v bash >/dev/null 2>&1; then
    check_working "$wrapped" wrapped
fi

# A clang-format that exits 0 without checking: lint must not say clean.
noop=$fixture/noop
toolbin "$noop"
printf '#!/bin/sh\nexit 0\n' > "$noop/clang-format"
chmod +x "$noop/clang-format"
unformatted
if run "$noop" lint noop-lint; then
    fail 'lint reported clean with a clang-format that checks nothing'
fi
if run "$noop" fmt noop-fmt; then
    fail 'fmt succeeded with a clang-format that formats nothing'
fi
grep -Fq 'clang-format self-test failed' "$fixture/noop-lint.out" ||
    fail 'lint did not explain that clang-format does not check formatting'
if [ "$failures" -ne 0 ]; then
    echo "$failures check(s) failed" >&2
    exit 1
fi
echo 'lint clang-format contract: ok'
