find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME lidar_fusion_lidar_fusion
    COMMAND ${CMAKE_COMMAND} -E env PYTHONUNBUFFERED=1 ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/test_lidar_fusion.py
            --repo ${CMAKE_SOURCE_DIR}/..
            --build ${CMAKE_BINARY_DIR})
set_tests_properties(lidar_fusion_lidar_fusion PROPERTIES
    LABELS hardware
    TIMEOUT 300
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
mainstream_archive_link_env(lidar_fusion_lidar_fusion)
