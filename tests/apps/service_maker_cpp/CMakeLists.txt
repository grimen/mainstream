# Contract checks for the seven unmodified C++ Service Maker samples (#444).
find_package(Python3 COMPONENTS Interpreter REQUIRED)
get_filename_component(_sm_repo "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
foreach(_app IN ITEMS test1 test2 test3 test4 test5 appsrc sr)
    add_test(NAME service_maker_cpp_${_app}
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/run_sample.py
                     ${_app} --repo ${_sm_repo} --build ${CMAKE_BINARY_DIR})
    set_tests_properties(service_maker_cpp_${_app} PROPERTIES
        TIMEOUT 180 RUN_SERIAL TRUE)
endforeach()
