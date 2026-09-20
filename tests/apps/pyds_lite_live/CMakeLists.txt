find_package(Python3 COMPONENTS Interpreter REQUIRED)
get_filename_component(PYDS_LIVE_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(_pyds_live ${CMAKE_CURRENT_SOURCE_DIR}/test_pyds_lite_live.py)
set(_env
    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins"
    "PYTHONPATH=${PYDS_LIVE_REPO_ROOT}/src/bindings"
    "MAINSTREAM_MODELS_DIR=${PYDS_LIVE_REPO_ROOT}/../mainstream-models/docs/research/inference/models"
)
add_test(NAME pyds_lite_live_dummy COMMAND ${Python3_EXECUTABLE} ${_pyds_live} dummy)
set_tests_properties(pyds_lite_live_dummy PROPERTIES
                     TIMEOUT 60
                     ENVIRONMENT "${_env}")
add_test(NAME pyds_lite_live_yolo COMMAND ${Python3_EXECUTABLE} ${_pyds_live} yolo)
set_tests_properties(pyds_lite_live_yolo PROPERTIES
                     TIMEOUT 600
                     SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "${_env}")
add_custom_target(pyds_lite_live ALL DEPENDS gstnvvideoconvert gstnvmultistream gstnvinfer
                  gstnvdsosd pyds_shim)
