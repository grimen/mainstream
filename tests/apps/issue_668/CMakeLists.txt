# Issue #668. CPU contract tests always run. The AMD ctest is opt-in and has no
# skip path: ISSUE_668_ENABLE_AMD registers it, and a missing runtime fails.
# HIP_VISIBLE_DEVICES=0 is set only on the deepstream-app child.
option(ISSUE_668_ENABLE_AMD "Register issue 668 AMD tracker-3d acceptance" OFF)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE668_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_test(NAME issue668_cpu
         COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p
                 "test_*.py")
set_tests_properties(issue668_cpu PROPERTIES TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                                             ENVIRONMENT "ISSUE_668_REPO=${ISSUE668_REPO}")

if(ISSUE_668_ENABLE_AMD)
    if(NOT TARGET deepstream-app OR NOT TARGET nvds_nvdcf)
        message(FATAL_ERROR "issue 668 needs deepstream-app and nvds_nvdcf from the mainstream src build")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ISSUE668_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
    add_library(issue668_metadata_tap SHARED "${CMAKE_CURRENT_SOURCE_DIR}/metadata_tap.c")
    target_link_libraries(issue668_metadata_tap PRIVATE PkgConfig::ISSUE668_GST ${CMAKE_DL_LIBS})
    target_compile_options(issue668_metadata_tap PRIVATE -Wall -Wextra -Werror)
    set_target_properties(issue668_metadata_tap PROPERTIES PREFIX "")
    add_custom_target(issue_668_amd_plugins DEPENDS deepstream-app issue668_metadata_tap nvds_nvdcf)
    add_test(
        NAME issue_668_amd
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
                "$<TARGET_FILE:deepstream-app>" "$<TARGET_FILE:issue668_metadata_tap>"
                "$<TARGET_FILE:nvds_nvdcf>" "${CMAKE_BINARY_DIR}/gst-plugins" "${ISSUE668_REPO}")
    set_tests_properties(issue_668_amd PROPERTIES TIMEOUT 1800 RUN_SERIAL TRUE LABELS hardware
                                                  WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}")
endif()
