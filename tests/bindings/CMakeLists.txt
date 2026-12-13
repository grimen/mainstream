# deepstream_libraries meta-wheel (packaging/deepstream_libraries)
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_EXECUTABLE)
    return()
endif()
get_filename_component(_dsl_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(_dsl_expect 0)
if(TARGET cvcuda_shared AND TARGET nvimgcodec_shared)
    set(_dsl_expect 1) # the wheel must bundle both ctypes shims built here
endif()
add_test(NAME deepstream_libraries_wheel
         COMMAND ${Python3_EXECUTABLE} ${_dsl_repo}/tests/bindings/test_deepstream_libraries.py)
set_tests_properties(
    deepstream_libraries_wheel PROPERTIES ENVIRONMENT "DSLIBS_EXPECT_SHIMS=${_dsl_expect}" TIMEOUT
                                          120 SKIP_REGULAR_EXPRESSION "^SKIP")

# Unmodified Python sample import, NULL GList, event copy, and wheel gates.
foreach(_pyds_case import empty_lists event wheel)
    add_test(NAME pyds_${_pyds_case} COMMAND ${Python3_EXECUTABLE}
                                             ${_dsl_repo}/tests/bindings/test_pyds_${_pyds_case}.py)
    set_tests_properties(pyds_${_pyds_case}
                         PROPERTIES ENVIRONMENT "PYTHONPATH=${_dsl_repo}/src/bindings" TIMEOUT 60)
endforeach()

# Unchanged custom-binding sample's user-meta payload and copy contract.
add_test(NAME pyds_custom_meta COMMAND ${Python3_EXECUTABLE}
                                       ${_dsl_repo}/tests/bindings/test_pyds_custom_meta.py)
set_tests_properties(pyds_custom_meta PROPERTIES ENVIRONMENT "PYTHONPATH=${_dsl_repo}/src/bindings"
                                                 TIMEOUT 60)
add_test(NAME pyds_suite_views COMMAND ${Python3_EXECUTABLE}
                                       ${_dsl_repo}/tests/bindings/test_pyds_suite_views.py)
set_tests_properties(pyds_suite_views PROPERTIES ENVIRONMENT "PYTHONPATH=${_dsl_repo}/src/bindings"
                                                 TIMEOUT 60)
add_library(pyds_suite_fixture SHARED pyds_suite_fixture.cpp)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PYDS_SUITE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
target_include_directories(pyds_suite_fixture PRIVATE ${_dsl_repo}/includes)
target_link_libraries(pyds_suite_fixture PRIVATE PkgConfig::PYDS_SUITE_GST)
target_link_libraries(pyds_suite_fixture PRIVATE nvds_meta nvdsgst_meta nvbufsurface)
set_target_properties(pyds_suite_fixture PROPERTIES CXX_STANDARD 17)
add_library(pyds_analytics_parser SHARED ../apps/nvdsanalytics_host/analytics_host_bbox_parser.cpp)
target_include_directories(pyds_analytics_parser PRIVATE ${_dsl_repo}/src/libs/gstelements/nvinfer
                                                         ${_dsl_repo}/includes)
target_compile_options(
    pyds_analytics_parser PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers
                                  -Wno-non-c-typedef-for-linkage)
set_target_properties(pyds_analytics_parser PROPERTIES CXX_STANDARD 17)
add_test(NAME pyds_cpp_meta COMMAND ${Python3_EXECUTABLE}
                                    ${_dsl_repo}/tests/bindings/test_pyds_cpp_meta.py)
set_tests_properties(
    pyds_cpp_meta
    PROPERTIES
        ENVIRONMENT
        "PYTHONPATH=${_dsl_repo}/src/bindings;PYDS_SUITE_FIXTURE=$<TARGET_FILE:pyds_suite_fixture>"
        TIMEOUT 60)
add_test(NAME pyds_ssd_parser COMMAND ${Python3_EXECUTABLE}
                                      ${_dsl_repo}/tests/bindings/test_pyds_ssd.py)
set_tests_properties(
    pyds_ssd_parser
    PROPERTIES
        ENVIRONMENT
        "PYTHONPATH=${_dsl_repo}/src/bindings;PYDS_SUITE_FIXTURE=$<TARGET_FILE:pyds_suite_fixture>"
        SKIP_REGULAR_EXPRESSION "^SKIP:" TIMEOUT 60)
add_test(NAME pyds_fixed_injection COMMAND ${Python3_EXECUTABLE}
                                           ${_dsl_repo}/tests/bindings/test_pyds_fixed_injection.py)
set_tests_properties(
    pyds_fixed_injection
    PROPERTIES
        ENVIRONMENT
        "PYTHONPATH=${_dsl_repo}/src/bindings;PYDS_SUITE_FIXTURE=$<TARGET_FILE:pyds_suite_fixture>"
        TIMEOUT 60)
add_test(NAME pyds_harness_modes COMMAND ${Python3_EXECUTABLE}
                                         ${_dsl_repo}/tests/bindings/test_pyds_harness_modes.py)
add_test(NAME pyds_probe_meta COMMAND ${Python3_EXECUTABLE}
                                      ${_dsl_repo}/tests/bindings/test_pyds_probe_meta.py)
# Sample hooks keep working when gst-python's Gst overrides reset Gst methods.
add_test(NAME pyds_gst_init_order
         COMMAND ${Python3_EXECUTABLE} ${_dsl_repo}/tests/bindings/test_pyds_gst_init_order.py)
set_tests_properties(
    pyds_gst_init_order
    PROPERTIES
        ENVIRONMENT
        "PYTHONPATH=${_dsl_repo}/src/bindings;PYDS_SUITE_FIXTURE=$<TARGET_FILE:pyds_suite_fixture>;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins"
        TIMEOUT 60)
add_test(NAME pyds_probe_hook_modes
         COMMAND ${Python3_EXECUTABLE} ${_dsl_repo}/tests/bindings/test_pyds_probe_hook_modes.py)
set_tests_properties(
    pyds_probe_hook_modes
    PROPERTIES
        ENVIRONMENT
        "PYTHONPATH=${_dsl_repo}/src/bindings;PYDS_SUITE_FIXTURE=$<TARGET_FILE:pyds_suite_fixture>"
        TIMEOUT 60)
set_tests_properties(
    pyds_probe_meta
    PROPERTIES
        ENVIRONMENT
        "PYTHONPATH=${_dsl_repo}/src/bindings;PYDS_SUITE_FIXTURE=$<TARGET_FILE:pyds_suite_fixture>"
        TIMEOUT 60)
set_tests_properties(
    pyds_harness_modes
    PROPERTIES ENVIRONMENT "PYDS_ANALYTICS_PARSER=$<TARGET_FILE:pyds_analytics_parser>" TIMEOUT 60)
add_test(NAME pyds_harness_media COMMAND ${Python3_EXECUTABLE}
                                         ${_dsl_repo}/tests/bindings/test_pyds_harness_media.py)
set_tests_properties(pyds_harness_media PROPERTIES TIMEOUT 60)
add_test(NAME pyds_probe_assertions
         COMMAND ${Python3_EXECUTABLE}
                 ${_dsl_repo}/tests/bindings/test_upstream_probe_assertions.py)
set_tests_properties(pyds_probe_assertions PROPERTIES TIMEOUT 30)
add_test(NAME pyds_extended_assertions
         COMMAND ${Python3_EXECUTABLE} ${_dsl_repo}/tests/bindings/test_pyds_extended_assertions.py)
set_tests_properties(pyds_extended_assertions PROPERTIES TIMEOUT 30)
add_test(NAME pyds_upstream_source_contract
         COMMAND ${Python3_EXECUTABLE}
                 ${_dsl_repo}/tests/bindings/test_pyds_upstream_source_contract.py)
set_tests_properties(pyds_upstream_source_contract PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP:"
                                                              TIMEOUT 60)
