add_executable(test_deepsort test_deepsort.cpp)
target_include_directories(test_deepsort PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes)
target_link_libraries(test_deepsort PRIVATE nvmot_deepsort ${CMAKE_DL_LIBS})
set_target_properties(test_deepsort PROPERTIES CXX_STANDARD 17)
target_compile_options(test_deepsort PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_deepsort PRIVATE NVMOT_DEEPSORT_SO="$<TARGET_FILE:nvds_nvmot_deepsort>"
                           TINY_REID_ONNX="${CMAKE_CURRENT_SOURCE_DIR}/tiny_reid.onnx")
add_dependencies(test_deepsort nvds_nvmot_deepsort)
add_test(NAME nvmot_deepsort COMMAND test_deepsort)
