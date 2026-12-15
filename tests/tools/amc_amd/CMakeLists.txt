# AutoMagicCalib AMD calibration tool contract tests
find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME amc_calib_unit COMMAND ${Python3_EXECUTABLE} -m unittest discover -s
                                     ${CMAKE_CURRENT_SOURCE_DIR} -v)
set_tests_properties(amc_calib_unit PROPERTIES TIMEOUT 60)
