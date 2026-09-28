# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Issue #431: build the smart-record sample with only the tracked EOS patch.
find_package(PkgConfig REQUIRED)
pkg_check_modules(TESTSR_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(TESTSR_REPO_ROOT "${CMAKE_SOURCE_DIR}/..")
set(TESTSR_APP "${TESTSR_REPO_ROOT}/src/apps/sample_apps/deepstream-testsr/deepstream_test_sr_app.c")
set(TESTSR_CUDA_STUBS "${TESTSR_REPO_ROOT}/tests/libs/gstelements/eglsink/stubs")
set_source_files_properties("${TESTSR_APP}" PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_testsr_host "${TESTSR_APP}"
               "${TESTSR_CUDA_STUBS}/cuda_runtime_stub.c")
target_include_directories(deepstream_testsr_host PRIVATE
                           "${TESTSR_CUDA_STUBS}" "${TESTSR_REPO_ROOT}/includes")
target_link_libraries(deepstream_testsr_host PRIVATE PkgConfig::TESTSR_GST
                      gstelements_nvdssr nvdsgst_meta nvds_meta)
add_dependencies(deepstream_testsr_host gstnvv4l2dec gstnvmultistream gstnvinfer
                 gstnvvideoconvert gstnvdsosd)

add_test(NAME deepstream_testsr_record
         COMMAND ${Python3_EXECUTABLE}
                 "${CMAKE_CURRENT_SOURCE_DIR}/run_deepstream_testsr.py"
                 $<TARGET_FILE:deepstream_testsr_host>
                 "${TESTSR_REPO_ROOT}/src/apps/sample_apps/deepstream-testsr")
set_tests_properties(deepstream_testsr_record PROPERTIES TIMEOUT 90
    SKIP_REGULAR_EXPRESSION "^SKIP: "
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;MAINSTREAM_CPU_NVMM_ALIAS=1;GST_DEBUG=nvdssr:6")
