# pynvvideocodec — PyNvVideoCodec subset over nvv4l2decoder / nvv4l2h264enc (#211)
find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_EXECUTABLE)
    return()
endif()
get_filename_component(_pynv_repo "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_test(NAME pynvvideocodec COMMAND ${Python3_EXECUTABLE}
         ${_pynv_repo}/tests/bindings/test_pynvvideocodec.py)
set_tests_properties(
    pynvvideocodec PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP"
    ENVIRONMENT
    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;PYTHONPATH=${_pynv_repo}/src/bindings")
# #390 AMD gate. SKIP without the nvv4l2/VA factories; MAINSTREAM_REQUIRE_VA=1 fails.
add_test(NAME pynvvideocodec_va COMMAND ${Python3_EXECUTABLE}
         ${_pynv_repo}/tests/bindings/test_pynvvideocodec_va.py)
set_tests_properties(
    pynvvideocodec_va PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP"
    ENVIRONMENT
    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;PYTHONPATH=${_pynv_repo}/src/bindings")
set(_pynv_deps gstnvv4l2dec gstnvv4l2enc)
if(TARGET gstnvvideoconvert)
    list(APPEND _pynv_deps gstnvvideoconvert)
endif()
add_custom_target(pynvvideocodec_plugins ALL DEPENDS ${_pynv_deps})
