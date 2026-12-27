# mainstream Tier-1 scaffold (A0) — packet owners replace stubs; build system owned by A0/A8
cmake_minimum_required(VERSION 3.16)
project(mainstream_libs C CXX)
# mainstream patch packaging: staged runtime install; see patches/packaging-mainstream-install.md
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# GCC < 15 defaults to C17: frozen includes/nvdsmeta_schema.h uses bool without <stdbool.h>.
add_compile_options($<$<COMPILE_LANGUAGE:C>:-include$<SEMICOLON>stdbool.h>)
enable_testing()
# Frozen includes/nvdsinfer.h names an anonymous struct with default member
# initializers through a typedef. GCC 16 (and Clang) warn about that with
# -Wnon-c-typedef-for-linkage; the header may not change, so C++ targets that
# include it under -Werror keep the warning but not the error. GCC 15 and
# older do not know the flag, so it is added only where the compiler does.
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-Wnon-c-typedef-for-linkage MAINSTREAM_CXX_WARNS_NON_C_TYPEDEF)
function(mainstream_frozen_header_warnings)
    if(MAINSTREAM_CXX_WARNS_NON_C_TYPEDEF)
        foreach(_target IN LISTS ARGN)
            target_compile_options(${_target} PRIVATE
                $<$<COMPILE_LANGUAGE:CXX>:-Wno-error=non-c-typedef-for-linkage>)
        endforeach()
    endif()
endfunction()
option(MAINSTREAM_TRACE_FUNCTIONS "Instrument portable C/C++ function spans" OFF)
if(MAINSTREAM_TRACE_FUNCTIONS)
    if(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "Function tracing requires GCC C/C++ on Linux")
    endif()
    add_subdirectory(libs/trace)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-finstrument-functions>")
    link_libraries(mainstream_function_trace)
endif()
include(cmake/MainstreamReproducible.cmake)
# Without ROCm the runtime still builds for the CPU demo: targets that are only
# a layer over HIP are left out, and the others compile their host path.
set(MAINSTREAM_ROCM_HIP OFF)
if(EXISTS /opt/rocm/include/hip/hip_runtime_api.h AND EXISTS /opt/rocm/lib/libamdhip64.so)
    set(MAINSTREAM_ROCM_HIP ON)
else()
    message(STATUS "ROCm HIP not found in /opt/rocm: CPU-only build, no GPU inference")
endif()
add_subdirectory(utils/nvll_osd_hip)
add_subdirectory(libs)
add_subdirectory(bindings/pyds_lite)
# mainstream patch (patches/savant-portable-binding.md): optional portable Savant support binding.
add_subdirectory(bindings/pysavantboost)
add_subdirectory(bindings/pynvbufsurfacegenerator)
if(MAINSTREAM_ROCM_HIP)
    add_subdirectory(bindings/cuda)
endif()
add_subdirectory(bindings/pynvvideocodec)
add_subdirectory(bindings/nvimgcodec)
add_subdirectory(bindings/pyservicemaker)
add_subdirectory(bindings/cvcuda)
add_subdirectory(apps/mainstream-app)
add_subdirectory(service-maker/native ${CMAKE_BINARY_DIR}/service-maker-native)
# Opt-in suites (*_ENABLE_AMD OFF) name the tests they would register, so the
# parity map (tools/parity/report.py --check) can tell them from typos.
function(mainstream_opt_in_tests option)
    foreach(_name IN LISTS ARGN)
        set_property(GLOBAL APPEND PROPERTY MAINSTREAM_OPT_IN_TESTS "${option}\t${_name}")
    endforeach()
endfunction()
option(MAINSTREAM_BUILD_TESTS "Configure and build the test tree" ON)
if(MAINSTREAM_BUILD_TESTS)
    add_subdirectory(../tests tests)  # tests/ at repo root
    get_property(_opt_in GLOBAL PROPERTY MAINSTREAM_OPT_IN_TESTS)
    list(JOIN _opt_in "\n" _opt_in)
    file(WRITE "${CMAKE_BINARY_DIR}/opt_in_tests.txt" "${_opt_in}\n")

    # Partition every configured test into one CI check. CMake 3.28 adds
    # cross-directory TEST property access; older local CMake keeps plain ctest.
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)
        function(mainstream_label_ci_tests dir)
            get_property(_tests DIRECTORY "${dir}" PROPERTY TESTS)
            foreach(_test IN LISTS _tests)
                get_property(_labels TEST "${_test}" DIRECTORY "${dir}" PROPERTY LABELS)
                if("hardware" IN_LIST _labels OR
                   _test MATCHES "(^|_)(gpu|hip|amd|hw|va)(_|$)" OR
                   _test MATCHES "^gst_va_dmabuf_")
                    set(_group ci-hardware)
                elseif(_test MATCHES "^pyds_" OR
                       dir MATCHES "/(tests|src)/bindings(/|$)")
                    set(_group ci-bindings)
                elseif(_test MATCHES "(parity|_contract|goldens_harness)")
                    set(_group ci-cpu-parity)
                elseif(_test MATCHES "^deepstream_python_")
                    set(_group ci-python-samples)
                elseif(dir MATCHES "/tests/apps/(service_maker_cpp|pyservicemaker_samples)(/|$)")
                    set(_group ci-service-maker-samples)
                elseif(dir MATCHES "/tests/apps(/|$)")
                    set(_group ci-native-samples)
                elseif(dir MATCHES "/tests/(config_corpus|models|libs/gstelements)(/|$)")
                    set(_group ci-conformance)
                else()
                    set(_group ci-unit)
                endif()
                set_property(TEST "${_test}" DIRECTORY "${dir}" APPEND PROPERTY LABELS "${_group}")
            endforeach()
            get_property(_children DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
            foreach(_child IN LISTS _children)
                mainstream_label_ci_tests("${_child}")
            endforeach()
        endfunction()
        mainstream_label_ci_tests("${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
endif()

include(cmake/MainstreamInstall.cmake)
