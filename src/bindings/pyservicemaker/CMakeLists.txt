# pyservicemaker — Pipeline/Flow over nvstreammux/convert/osd/nvinfer (#207)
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
        gstnvurisrcbin)
    if(TARGET ${_t})
        list(APPEND _psm_deps ${_t})
    endif()
endforeach()
if(_psm_deps)
    add_custom_target(pyservicemaker_plugins ALL DEPENDS ${_psm_deps})
endif()
# Remainder surface (#386): Flow.fork, YAML edges, metadata write API.
add_test(NAME pyservicemaker_api COMMAND ${Python3_EXECUTABLE}
         ${_psm_repo}/tests/bindings/test_pyservicemaker_api.py)
set_tests_properties(
    pyservicemaker_api PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP"
    ENVIRONMENT
    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;PYTHONPATH=${_psm_repo}/src/bindings")
