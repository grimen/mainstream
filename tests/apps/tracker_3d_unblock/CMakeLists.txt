# CPU contract tests always run. The AMD ctest is opt-in and has no
# skip path: TRACKER_3D_UNBLOCK_ENABLE_AMD registers it, and a missing runtime fails.
# HIP_VISIBLE_DEVICES=0 is set only on the deepstream-app child.
option(TRACKER_3D_UNBLOCK_ENABLE_AMD "Register AMD tracker-3d acceptance" OFF)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(TRACKER_3D_UNBLOCK_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

add_test(NAME tracker_3d_unblock_cpu
         COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_LIST_DIR}" -p
                 "test_*.py")
set_tests_properties(tracker_3d_unblock_cpu PROPERTIES TIMEOUT 60 WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                                             ENVIRONMENT "TRACKER_3D_UNBLOCK_REPO=${TRACKER_3D_UNBLOCK_REPO}")

if(TRACKER_3D_UNBLOCK_ENABLE_AMD)
    if(NOT TARGET deepstream-app OR NOT TARGET nvds_nvdcf)
        message(FATAL_ERROR "Tracker 3D needs deepstream-app and nvds_nvdcf from the mainstream src build")
    endif()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(TRACKER_3D_UNBLOCK_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
    add_library(tracker_3d_unblock_metadata_tap SHARED "${CMAKE_CURRENT_SOURCE_DIR}/metadata_tap.c")
    target_link_libraries(tracker_3d_unblock_metadata_tap PRIVATE PkgConfig::TRACKER_3D_UNBLOCK_GST ${CMAKE_DL_LIBS})
    target_compile_options(tracker_3d_unblock_metadata_tap PRIVATE -Wall -Wextra -Werror)
    set_target_properties(tracker_3d_unblock_metadata_tap PROPERTIES PREFIX "")
    add_custom_target(tracker_3d_unblock_amd_plugins DEPENDS deepstream-app tracker_3d_unblock_metadata_tap nvds_nvdcf)
    add_test(
        NAME tracker_3d_unblock_amd
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/run_acceptance.py"
                "$<TARGET_FILE:deepstream-app>" "$<TARGET_FILE:tracker_3d_unblock_metadata_tap>"
                "$<TARGET_FILE:nvds_nvdcf>" "${CMAKE_BINARY_DIR}/gst-plugins" "${TRACKER_3D_UNBLOCK_REPO}")
    set_tests_properties(tracker_3d_unblock_amd PROPERTIES TIMEOUT 1800 RUN_SERIAL TRUE LABELS hardware
                                                  WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}")
endif()
