if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(custom_tile_contract LANGUAGES C)
    include(CTest)
    enable_testing()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTREAMER REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)

set(REPOSITORY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(SAMPLE_ROOT
    "${REPOSITORY_ROOT}/examples/nvidia/deepstream_reference_apps/deepstream-custom-tile-config")
set(FIXTURE_ROOT "${REPOSITORY_ROOT}/tests/fixtures/custom_tile")

# Compile and link the unchanged sample against a local, CPU-only CUDA API stand-in. This target is
# never executed by the CPU contract suite.
add_executable(custom_tile_sample_compile "${SAMPLE_ROOT}/custom_tiler_cfg.c"
                                        stubs/cuda_runtime_stub.c)
target_include_directories(custom_tile_sample_compile PRIVATE "${SAMPLE_ROOT}"
                                                            "${CMAKE_CURRENT_LIST_DIR}/stubs")
target_link_libraries(custom_tile_sample_compile PRIVATE PkgConfig::GSTREAMER m)
target_compile_options(custom_tile_sample_compile PRIVATE -Wall -Wextra)

add_test(NAME custom_tile_gap_oracle COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                           "${CMAKE_CURRENT_LIST_DIR}" -p test_contract.py)

add_test(NAME custom_tile_source_contract
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/source_contract.py"
                 --repository "${REPOSITORY_ROOT}")

add_test(NAME custom_tile_fixture_hashes
         COMMAND "${Python3_EXECUTABLE}" "${FIXTURE_ROOT}/generate_sources.py" --manifest
                 "${FIXTURE_ROOT}/manifest.json" --output-dir "${CMAKE_CURRENT_BINARY_DIR}/sources")

add_test(NAME custom_tile_background_requirement_blocker
         COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/background_contract.py"
                 --repository "${REPOSITORY_ROOT}")

add_test(NAME custom_tile_cmake_subdirectory_contract
         COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/integration-parent" -B
                 "${CMAKE_CURRENT_BINARY_DIR}/integration-parent-build" -G Ninja)

add_test(
    NAME custom_tile_oracle_accepts_custom_layout
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/cpu_oracle_test.py" --repository
        "${REPOSITORY_ROOT}" --output-dir "${CMAKE_CURRENT_BINARY_DIR}/oracle-pass" --expect accept)

add_test(
    NAME custom_tile_oracle_rejects_default_grid
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/cpu_oracle_test.py" --repository
        "${REPOSITORY_ROOT}" --output-dir "${CMAKE_CURRENT_BINARY_DIR}/oracle-grid" --expect
        reject-default-grid)

# Launches the unmodified app on the discrete GPU. Off in the CPU gate.
option(CUSTOM_TILE_ENABLE_AMD "Register AMD device acceptance" OFF)
if(CUSTOM_TILE_ENABLE_AMD)
    add_test(NAME custom_tile_amd_accept
             COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/harness.py" gpu-accept
                     --build "${CMAKE_BINARY_DIR}")
    set_tests_properties(
        custom_tile_amd_accept
        PROPERTIES TIMEOUT
                   900
                   ENVIRONMENT
                   "CUSTOM_TILE_ALLOW_GPU=1"
                   WORKING_DIRECTORY
                   "${REPOSITORY_ROOT}"
                   RUN_SERIAL
                   TRUE)
endif()

add_test(
    NAME custom_tile_background_blocks_hardware_acceptance
    COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/hardware_blocker_test.py" --repository
        "${REPOSITORY_ROOT}" --output-dir "${CMAKE_CURRENT_BINARY_DIR}/hardware-blocker")
