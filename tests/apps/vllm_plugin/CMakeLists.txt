find_package(
    Python3
    COMPONENTS Interpreter
    QUIET)
if(NOT Python3_Interpreter_FOUND)
    return()
endif()

set(VLLM_VENV
    "${CMAKE_BINARY_DIR}/vllm-venv"
    CACHE PATH "Isolated AMD ROCm vLLM environment")
add_test(NAME vllm_plugin_stock_app
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_stock_app.py --build
                 ${CMAKE_BINARY_DIR} --venv ${VLLM_VENV})
set_tests_properties(vllm_plugin_stock_app PROPERTIES TIMEOUT 3700 SKIP_REGULAR_EXPRESSION "^SKIP")

if(EXISTS "${VLLM_VENV}/bin/python")
    execute_process(
        COMMAND ${VLLM_VENV}/bin/python -c
                "import sysconfig; print(sysconfig.get_path('purelib', vars={'base': '/usr', 'platbase': '/usr'}))"
        OUTPUT_VARIABLE VLLM_SYSTEM_PYTHON_SITE
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    add_test(NAME vllm_buffer_dlpack COMMAND ${VLLM_VENV}/bin/python
                                             ${CMAKE_CURRENT_SOURCE_DIR}/test_buffer_dlpack.py)
    set_tests_properties(
        vllm_buffer_dlpack
        PROPERTIES
            TIMEOUT 60 ENVIRONMENT
            "PYTHONPATH=${CMAKE_SOURCE_DIR}/../src/bindings:$ENV{GST_PYTHON_SITE}:${VLLM_SYSTEM_PYTHON_SITE}")
endif()

add_custom_target(vllm_plugin_run_deps DEPENDS gstnvmultistream gstnvvideoconvert gstnvv4l2dec
                                               pyds_shim)
