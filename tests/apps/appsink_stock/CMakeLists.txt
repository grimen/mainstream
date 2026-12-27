find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME appsink_stock_eos
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_stock.py
                 ${CMAKE_BINARY_DIR})
set_tests_properties(appsink_stock_eos PROPERTIES TIMEOUT 400 LABELS hardware
                     WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins-appsink:${CMAKE_BINARY_DIR}/gst-plugins;GST_REGISTRY=${CMAKE_BINARY_DIR}/gst-registry-756.bin;HIP_VISIBLE_DEVICES=0")
mainstream_archive_link_env(appsink_stock_eos)
