# packet #209 — Python cvcuda (ctypes over libcvcuda; like pyds_lite / nvimgcodec)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_EXECUTABLE)
    get_filename_component(_cvc_repo "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
    add_test(NAME cvcuda_python COMMAND ${Python3_EXECUTABLE}
             ${_cvc_repo}/tests/bindings/test_cvcuda.py)
    set_tests_properties(cvcuda_python PROPERTIES
                         ENVIRONMENT "PYTHONPATH=${_cvc_repo}/src/bindings"
                         TIMEOUT 30
                         SKIP_REGULAR_EXPRESSION "^SKIP")
endif()
