find_package(
    Python3
    COMPONENTS Interpreter
    REQUIRED)
add_test(NAME python_app_launchers_python_apps_source
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_source_contract.py --repo
                 ${CMAKE_SOURCE_DIR}/..)
set_tests_properties(python_app_launchers_python_apps_source PROPERTIES TIMEOUT 30 WORKING_DIRECTORY
                                                             ${CMAKE_SOURCE_DIR}/..)
add_test(NAME python_app_launchers_python_apps_no_eos_only
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_no_eos_only.py --repo
                 ${CMAKE_SOURCE_DIR}/..)
set_tests_properties(python_app_launchers_python_apps_no_eos_only PROPERTIES TIMEOUT 30 WORKING_DIRECTORY
                                                                  ${CMAKE_SOURCE_DIR}/..)
add_test(NAME python_app_launchers_python_apps_probe_representatives
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_probe_representatives.py
                 --repo ${CMAKE_SOURCE_DIR}/..)
set_tests_properties(python_app_launchers_python_apps_probe_representatives
                     PROPERTIES TIMEOUT 30 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
