# mainstream Tier-1 scaffold (A0) — packet owners replace stubs; build system owned by A0/A8
cmake_minimum_required(VERSION 3.16)
project(mainstream_libs C CXX)
# mainstream patch packaging: staged runtime install; see patches/packaging-mainstream-install.md
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# GCC < 15 defaults to C17: frozen includes/nvdsmeta_schema.h uses bool without <stdbool.h>.
add_compile_options($<$<COMPILE_LANGUAGE:C>:-include$<SEMICOLON>stdbool.h>)
enable_testing()
add_subdirectory(utils/nvll_osd_hip)
add_subdirectory(libs)
add_subdirectory(bindings/pyds_lite)
# mainstream patch #911: optional portable Savant support binding.
add_subdirectory(bindings/pysavantboost)
add_subdirectory(bindings/pynvbufsurfacegenerator)
add_subdirectory(bindings/cuda)
add_subdirectory(bindings/pynvvideocodec)
add_subdirectory(bindings/nvimgcodec)
add_subdirectory(bindings/pyservicemaker)
add_subdirectory(bindings/cvcuda)
add_subdirectory(apps/mainstream-app)
add_subdirectory(../tests tests)  # tests/ at repo root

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

include(cmake/MainstreamInstall.cmake)
