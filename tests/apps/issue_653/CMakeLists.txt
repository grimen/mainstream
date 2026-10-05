# Issue #653. CPU join tests always run. The AMD ctest is opt-in and has no
# skip path: ISSUE_653_ENABLE_AMD registers it, and a missing runtime fails.
# HIP_VISIBLE_DEVICES=0 is set only on the deepstream-app child.
option(ISSUE_653_ENABLE_AMD "Register issue 653 AMD ensemble acceptance" OFF)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE653_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_executable(issue653_join_fixture fixture.cpp
               "${ISSUE653_REPO}/src/libs/gstelements/nvinferserver/ensemble_join.cpp")
target_include_directories(issue653_join_fixture PRIVATE
                           "${ISSUE653_REPO}/src/libs/gstelements/nvinferserver")
target_compile_features(issue653_join_fixture PRIVATE cxx_std_17)
target_compile_options(issue653_join_fixture PRIVATE -Wall -Wextra -Werror)

add_test(NAME issue653_cpu COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                   "${CMAKE_CURRENT_LIST_DIR}" -p "test_*.py")
set_tests_properties(
    issue653_cpu
    PROPERTIES TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
               ENVIRONMENT "ISSUE_653_FIXTURE=$<TARGET_FILE:issue653_join_fixture>")

if(ISSUE_653_ENABLE_AMD)
    if(NOT TARGET deepstream-app OR NOT TARGET gstnvinferserver OR NOT TARGET issue459_triton_backend
       OR NOT TARGET issue459_processor OR NOT TARGET nvds_nvdcf)
        message(FATAL_ERROR
                "issue 653 needs deepstream-app, gstnvinferserver, issue459_triton_backend, issue459_processor, and nvds_nvdcf")
    endif()
    add_custom_target(
        issue_653_amd_plugins DEPENDS deepstream-app gstnvinferserver issue459_triton_backend
                                     issue459_processor nvds_nvdcf issue653_join_fixture)
    add_test(
        NAME issue_653_amd
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
            "$<TARGET_FILE:deepstream-app>" "${CMAKE_BINARY_DIR}/gst-plugins"
            "$<TARGET_FILE:issue459_triton_backend>" "$<TARGET_FILE:issue459_processor>"
            "$<TARGET_FILE:nvds_nvdcf>" "${ISSUE653_REPO}" "${CMAKE_BINARY_DIR}/issue653-mgx-cache")
    set_tests_properties(issue_653_amd PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE LABELS hardware
                                                  WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}")
endif()
