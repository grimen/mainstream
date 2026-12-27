# Test1–test4 and the other pristine app hosts must link without a
# per-test cuda_runtime_stub.c or NvInfer.h. The test fails when those
# files are still on the link line. It does not skip.
find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_test(NAME stock_app_link_stock_link
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_stock_link.py
                 --build ${CMAKE_BINARY_DIR})
set_tests_properties(stock_app_link_stock_link PROPERTIES LABELS hardware TIMEOUT 600 RUN_SERIAL TRUE
                     WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
