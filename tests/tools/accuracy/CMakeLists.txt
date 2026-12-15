# Accuracy tuning (KITTI mAP + FP32-vs-FP16/INT8 drift) contract tests
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME accuracy_kitti_unit COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                          ${CMAKE_CURRENT_SOURCE_DIR} -v)
set_tests_properties(accuracy_kitti_unit PROPERTIES TIMEOUT 60)
