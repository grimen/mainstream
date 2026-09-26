find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_library(pyds_shim SHARED pyds_shim.c ../pyds/schema_shim.c)
set_target_properties(pyds_shim PROPERTIES
    OUTPUT_NAME pyds_shim
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/_shim
    POSITION_INDEPENDENT_CODE ON)
target_include_directories(pyds_shim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(pyds_shim PRIVATE nvds_meta nvdsgst_meta nvbufsurface
                      PkgConfig::GLIB PkgConfig::GST)
target_compile_options(pyds_shim PRIVATE -Wall -Wextra -Werror)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_EXECUTABLE)
    get_filename_component(_pyds_repo "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
    add_test(NAME pyds_lite COMMAND ${Python3_EXECUTABLE}
             ${_pyds_repo}/tests/bindings/test_pyds_lite.py)
    set_tests_properties(pyds_lite PROPERTIES
                         ENVIRONMENT "PYTHONPATH=${_pyds_repo}/src/bindings")
    add_test(NAME pyds_import COMMAND ${Python3_EXECUTABLE}
             ${_pyds_repo}/tests/bindings/test_pyds_import.py)
    set_tests_properties(pyds_import PROPERTIES
                         ENVIRONMENT "PYTHONPATH=${_pyds_repo}/src/bindings")
    add_test(NAME pyds_lite_samples COMMAND ${Python3_EXECUTABLE}
             ${_pyds_repo}/tests/bindings/test_pyds_lite_samples.py)
    set_tests_properties(pyds_lite_samples PROPERTIES
                         ENVIRONMENT "PYTHONPATH=${_pyds_repo}/src/bindings")
endif()
