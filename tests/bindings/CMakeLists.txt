# packet #387 — deepstream_libraries meta-wheel (packaging/deepstream_libraries)
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_EXECUTABLE)
    return()
endif()
get_filename_component(_dsl_repo "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(_dsl_expect 0)
if(TARGET cvcuda_shared AND TARGET nvimgcodec_shared)
    set(_dsl_expect 1)  # the wheel must bundle both ctypes shims built here
endif()
add_test(NAME deepstream_libraries_wheel COMMAND ${Python3_EXECUTABLE}
         ${_dsl_repo}/tests/bindings/test_deepstream_libraries.py)
set_tests_properties(deepstream_libraries_wheel PROPERTIES
                     ENVIRONMENT "DSLIBS_EXPECT_SHIMS=${_dsl_expect}"
                     TIMEOUT 120
                     SKIP_REGULAR_EXPRESSION "^SKIP")

# #428: unmodified Python sample import, NULL GList, event copy, and wheel gates.
foreach(_pyds_case import empty_lists event wheel)
    add_test(NAME pyds_${_pyds_case} COMMAND ${Python3_EXECUTABLE}
             ${_dsl_repo}/tests/bindings/test_pyds_${_pyds_case}.py)
    set_tests_properties(pyds_${_pyds_case} PROPERTIES
                         ENVIRONMENT "PYTHONPATH=${_dsl_repo}/src/bindings"
                         TIMEOUT 60)
endforeach()
