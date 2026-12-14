#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD_DIR=${COVERAGE_BUILD_DIR:-"$ROOT/build/coverage"}
REPORT_DIR=${COVERAGE_REPORT_DIR:-"$ROOT/build/coverage-report"}
BASELINE=${COVERAGE_BASELINE:-"$ROOT/tests/coverage/baseline.json"}
JOBS=${COVERAGE_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}
CPATH="$ROOT/src/libs/gstelements/nvinfer${CPATH:+:$CPATH}"
export CPATH

set -- \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_FLAGS=--coverage \
    -DCMAKE_CXX_FLAGS=--coverage \
    -DCMAKE_EXE_LINKER_FLAGS=--coverage \
    -DCMAKE_SHARED_LINKER_FLAGS=--coverage
if [ -x /opt/rocm/lib/llvm/bin/clang++ ]; then
    PATH="/opt/rocm/bin:$PATH"
    export PATH
    set -- "$@" \
        -DCMAKE_HIP_COMPILER=/opt/rocm/lib/llvm/bin/clang++ \
        -DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm \
        -DCMAKE_HIP_ARCHITECTURES="gfx1100;gfx1103"
fi
cmake -G Ninja -B "$BUILD_DIR" -S "$ROOT/src" "$@"
# COVERAGE_TARGETS (space-separated) builds only those targets, for a run
# limited to some tests with COVERAGE_TESTS.
# shellcheck disable=SC2086
cmake --build "$BUILD_DIR" --parallel "$JOBS" ${COVERAGE_TARGETS:+--target $COVERAGE_TARGETS}
# Every test counts toward coverage. A failing test lowers coverage, which the
# ratchet below reports; the unit jobs are where test failures fail the build.
if ! ctest --test-dir "$BUILD_DIR" --output-on-failure --timeout 300 -j"${COVERAGE_TEST_JOBS:-1}" \
    -R "${COVERAGE_TESTS:-.}"; then
    echo "coverage: some tests failed; their lines count as uncovered" >&2
fi

mkdir -p "$REPORT_DIR"
# COVERAGE_AREA (one area, e.g. src/libs/gst_helper) limits the report to it.
if [ -n "${COVERAGE_AREA:-}" ]; then
    set -- --filter "$ROOT/${COVERAGE_AREA%/}/"
else
    set -- --filter "$ROOT/src/libs/" --filter "$ROOT/src/bindings/" \
        --filter "$ROOT/src/service-maker/"
fi
gcovr --root "$ROOT" --object-dir "$BUILD_DIR" \
    "$@" \
    --exclude '.*CompilerId.*' \
    --gcov-ignore-errors=source_not_found \
    --gcov-ignore-errors=no_working_dir_found \
    --gcov-ignore-parse-errors=suspicious_hits.warn_once_per_file \
    --gcov-ignore-parse-errors=negative_hits.warn_once_per_file \
    --print-summary \
    --txt "$REPORT_DIR/summary.txt" \
    --html-details "$REPORT_DIR/index.html" \
    --xml "$REPORT_DIR/coverage.xml"

# Line coverage may only rise, per area (tools/coverage/README.md).
# COVERAGE_RATCHET=update raises the baseline; COVERAGE_RATCHET=off skips it.
case "${COVERAGE_RATCHET:-check}" in
    off) ;;
    update) python3 "$ROOT/tools/coverage/ratchet.py" --xml "$REPORT_DIR/coverage.xml" \
        --baseline "$BASELINE" --update ;;
    *) python3 "$ROOT/tools/coverage/ratchet.py" --xml "$REPORT_DIR/coverage.xml" \
        --baseline "$BASELINE" ;;
esac
