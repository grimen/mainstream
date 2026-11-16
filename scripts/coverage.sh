#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD_DIR=${COVERAGE_BUILD_DIR:-"$ROOT/build/coverage"}
REPORT_DIR=${COVERAGE_REPORT_DIR:-"$ROOT/build/coverage-report"}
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
cmake --build "$BUILD_DIR" --parallel "$JOBS"
core_tests='^(nvds_meta|nvdsgst_meta|nvmot_iou|nvmot_sort|nvmot_bytetrack|nvmot_deepsort|nvmot_nvdcf|nvmot_masktracker|provider_migraphx|gst_helper|gst_helper_latency_off|gst_helper_latency_on|gst_helper_latency_silent|nvds_mem_allocator|nvds_roi_gather|nvds_logger|nvbuf_fdmap|pyds_lite|pyds_import|pyds_lite_samples|pyds_lite_f|nvimgcodec_python|nvimgcodec_remainder|mainstream_cli_unit)$'
ctest --test-dir "$BUILD_DIR" --output-on-failure --timeout 300 -j"${COVERAGE_TEST_JOBS:-1}" \
    -R "${COVERAGE_TESTS:-$core_tests}"

mkdir -p "$REPORT_DIR"
gcovr --root "$ROOT" --object-dir "$BUILD_DIR" \
    --filter "$ROOT/src/libs/" \
    --filter "$ROOT/src/bindings/" \
    --filter "$ROOT/src/service-maker/" \
    --exclude '.*CompilerId.*' \
    --gcov-ignore-errors=source_not_found \
    --gcov-ignore-errors=no_working_dir_found \
    --print-summary \
    --txt "$REPORT_DIR/summary.txt" \
    --html-details "$REPORT_DIR/index.html" \
    --xml "$REPORT_DIR/coverage.xml"
