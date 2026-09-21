add_executable(test_masktracker test_masktracker.cpp)
target_include_directories(test_masktracker
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes
                                   ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src/libs/tracker/masktracker)
target_link_libraries(test_masktracker PRIVATE nvmot_masktracker ${CMAKE_DL_LIBS})
set_target_properties(test_masktracker PROPERTIES CXX_STANDARD 17)
target_compile_options(test_masktracker PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_masktracker PRIVATE
                           NVMOT_MASKTRACKER_SO="$<TARGET_FILE:nvds_masktracker>")
add_dependencies(test_masktracker nvds_masktracker)
add_test(NAME nvmot_masktracker COMMAND test_masktracker)

if(TARGET nvmot_masktracker_hip)
    add_executable(test_masktracker_gpu test_masktracker_gpu.cpp)
    target_include_directories(
      test_masktracker_gpu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../includes
      ${CMAKE_CURRENT_SOURCE_DIR}/../../../../../src/libs/tracker/masktracker)
    target_link_libraries(test_masktracker_gpu PRIVATE nvmot_masktracker)
    target_compile_options(test_masktracker_gpu PRIVATE -Wall -Wextra -Werror)
    set_target_properties(test_masktracker_gpu PROPERTIES CXX_STANDARD 17 LINKER_LANGUAGE CXX)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    set_target_properties(test_masktracker test_masktracker_gpu PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    add_test(NAME nvmot_masktracker_gpu COMMAND test_masktracker_gpu)
    set_tests_properties(nvmot_masktracker_gpu PROPERTIES SKIP_REGULAR_EXPRESSION "^SKIP")
endif()
