#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# The acceptance manifests pin the SHA-256 of some built artifacts (the
# MaskTracker and NvDCF tracker libraries, the service-maker temporal-action
# app). A pin is only useful if every checkout builds the same bytes.
#
# This check configures the same source twice, through two different paths,
# into two build trees at different paths. It builds the pinned targets in both
# and fails unless each artifact has the same SHA-256 in both trees.
#
# usage: check_reproducible.sh REPO OUTER_BINARY_DIR TARGET=OUTER_FILE...
#   REPO              repository root (contains src/)
#   OUTER_BINARY_DIR  build tree that registered this test
#   TARGET=FILE       CMake target and its file in OUTER_BINARY_DIR
# Environment:
#   REPRO_CMAKE        cmake to run (default: cmake)
#   REPRO_CMAKE_ARGS_FILE  extra configure arguments, one per line
#   REPRO_KEEP=1       keep the work directory
set -euo pipefail

if [[ $# -lt 3 ]]; then
  echo "usage: $0 REPO OUTER_BINARY_DIR TARGET=FILE..." >&2
  exit 2
fi
repo=$(cd "$1" && pwd -P)
outer=$(cd "$2" && pwd -P)
shift 2
cmake_bin=${REPRO_CMAKE:-cmake}

# Outside the outer build tree: tests there scan it for plugins.
work=$(mktemp -d "${TMPDIR:-/tmp}/mainstream-repro-XXXXXX")
if [[ "${REPRO_KEEP:-}" != "1" ]]; then
  trap 'rm -rf "$work"' EXIT
fi
roots=("$work/a" "$work/second-checkout-at-a-longer-path")

configure_args=(-G Ninja)
command -v ninja >/dev/null 2>&1 || configure_args=()
if [[ -n "${REPRO_CMAKE_ARGS_FILE:-}" ]]; then
  while IFS= read -r line; do
    [[ -n "$line" ]] && configure_args+=("$line")
  done <"$REPRO_CMAKE_ARGS_FILE"
fi

targets=()
relatives=()
for spec in "$@"; do
  target=${spec%%=*}
  file=${spec#*=}
  file=$(realpath -m "$file")
  case "$file" in
    "$outer"/*) ;;
    *)
      echo "FAIL: $target file $file is not under $outer" >&2
      exit 2
      ;;
  esac
  targets+=("$target")
  relatives+=("${file#"$outer"/}")
done

for root in "${roots[@]}"; do
  mkdir -p "$root"
  # Each checkout path is a symlink, so the compiler sees a different source
  # path while the bytes are the same.
  ln -s "$repo" "$root/mainstream"
  echo "configure $root"
  if ! "$cmake_bin" "${configure_args[@]}" -S "$root/mainstream/src" -B "$root/build" \
    >"$root/configure.log" 2>&1; then
    tail -40 "$root/configure.log" >&2
    echo "FAIL: configure in $root" >&2
    exit 1
  fi
  echo "build $root: ${targets[*]}"
  if ! "$cmake_bin" --build "$root/build" --parallel --target "${targets[@]}" \
    >"$root/build.log" 2>&1; then
    grep -E "error|Error" "$root/build.log" | head -40 >&2 || true
    echo "FAIL: build in $root" >&2
    exit 1
  fi
done

home_a=$(grep '^CMAKE_HOME_DIRECTORY:' "${roots[0]}/build/CMakeCache.txt")
home_b=$(grep '^CMAKE_HOME_DIRECTORY:' "${roots[1]}/build/CMakeCache.txt")
if [[ "$home_a" == "$home_b" ]]; then
  echo "FAIL: both trees saw one source path ($home_a); the check proves nothing" >&2
  exit 1
fi

status=0
for index in "${!targets[@]}"; do
  relative=${relatives[$index]}
  hash_a=$(sha256sum "${roots[0]}/build/$relative" | cut -d' ' -f1)
  hash_b=$(sha256sum "${roots[1]}/build/$relative" | cut -d' ' -f1)
  if [[ "$hash_a" == "$hash_b" ]]; then
    echo "same      $hash_a  ${targets[$index]} ($relative)"
  else
    echo "DIFFERENT $hash_a $hash_b  ${targets[$index]} ($relative)"
    status=1
  fi
done
if [[ $status -ne 0 ]]; then
  echo "FAIL: pinned artifacts depend on the checkout or build path" >&2
  [[ "${REPRO_KEEP:-}" == "1" ]] && echo "kept $work" >&2
  exit 1
fi
echo "PASS: pinned artifacts are byte-identical across checkout and build paths"
