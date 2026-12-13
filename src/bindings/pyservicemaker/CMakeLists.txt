# pyservicemaker — Pipeline/Flow over nvstreammux/convert/osd/nvinfer
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_EXECUTABLE)
    return()
endif()
get_filename_component(_psm_repo "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_test(NAME pyservicemaker COMMAND ${Python3_EXECUTABLE}
         ${_psm_repo}/tests/bindings/test_pyservicemaker.py)
set_tests_properties(
    pyservicemaker PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP"
    ENVIRONMENT
    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;PYTHONPATH=${_psm_repo}/src/bindings")
set(_psm_deps)
foreach(_t gstnvmultistream gstnvvideoconvert gstnvdsosd gstnvinfer gstnvv4l2dec
        gstnvurisrcbin gstnvdslogger)
    if(TARGET ${_t})
        list(APPEND _psm_deps ${_t})
    endif()
endforeach()
if(_psm_deps)
    add_custom_target(pyservicemaker_plugins ALL DEPENDS ${_psm_deps})
endif()
# Remainder surface: Flow.fork, YAML edges, metadata write API.
add_test(NAME pyservicemaker_api COMMAND ${Python3_EXECUTABLE}
         ${_psm_repo}/tests/bindings/test_pyservicemaker_api.py)
set_tests_properties(
    pyservicemaker_api PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP"
    ENVIRONMENT
    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;PYTHONPATH=${_psm_repo}/src/bindings")

# C++ analytics user-meta fields cannot be read by a ctypes struct.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ANALYTICS_BRIDGE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_library(analytics_meta_bridge SHARED analytics_bridge.cpp)
set_target_properties(analytics_meta_bridge PROPERTIES
    OUTPUT_NAME analytics_meta_bridge
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/_shim
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
target_include_directories(analytics_meta_bridge PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(analytics_meta_bridge PRIVATE PkgConfig::ANALYTICS_BRIDGE_GST)
target_compile_options(analytics_meta_bridge PRIVATE -Wall -Wextra -Werror)

# Upstream Python sample support contracts.
foreach(_case sample_config publish sr_action remainder gst_overrides)
    add_test(NAME pyservicemaker_${_case} COMMAND ${Python3_EXECUTABLE}
             ${_psm_repo}/tests/bindings/test_pyservicemaker_${_case}.py)
    set_tests_properties(pyservicemaker_${_case} PROPERTIES TIMEOUT 60
        SKIP_REGULAR_EXPRESSION "^SKIP"
        ENVIRONMENT
        "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;PYTHONPATH=${_psm_repo}/src/bindings")
endforeach()
