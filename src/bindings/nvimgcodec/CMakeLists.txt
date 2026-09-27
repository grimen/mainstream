# packet #210 — Python nvimgcodec (ctypes over libnvimgcodec; like pyds_lite)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_EXECUTABLE)
    get_filename_component(_nvc_repo "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
    add_test(NAME nvimgcodec_python COMMAND ${Python3_EXECUTABLE}
             ${_nvc_repo}/tests/bindings/test_nvimgcodec.py)
    set_tests_properties(nvimgcodec_python PROPERTIES
                         ENVIRONMENT "PYTHONPATH=${_nvc_repo}/src/bindings"
                         TIMEOUT 30
                         SKIP_REGULAR_EXPRESSION "^SKIP")
    add_test(NAME nvimgcodec_remainder COMMAND ${Python3_EXECUTABLE}
             ${_nvc_repo}/tests/bindings/test_nvimgcodec_remainder.py)
    set_tests_properties(nvimgcodec_remainder PROPERTIES
                         ENVIRONMENT "PYTHONPATH=${_nvc_repo}/src/bindings"
                         TIMEOUT 30)
endif()
