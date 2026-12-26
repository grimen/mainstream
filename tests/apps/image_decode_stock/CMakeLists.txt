find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME image_decode_stock_nvmm
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_stock.py
                 ${CMAKE_BINARY_DIR})
set_tests_properties(image_decode_stock_nvmm PROPERTIES TIMEOUT 300 LABELS hardware
                     WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins;HIP_VISIBLE_DEVICES=0")
mainstream_archive_link_env(image_decode_stock_nvmm)
