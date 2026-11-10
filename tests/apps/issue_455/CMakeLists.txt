# #455 CPU compile boundary for the unchanged upstream OpenCV sample. The AMD ctest is off unless
# ISSUE_455_ENABLE_AMD is set, so CPU CI cannot skip-succeed. The host configure turns it on and
# launches the unmodified app.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE455_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(ISSUE455_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE455_APP
    "${ISSUE455_REPO_ROOT}/src/apps/sample_apps/deepstream-opencv-test/deepstream_opencv_test.c")
add_library(issue_455_unmodified_sample_compile OBJECT "${ISSUE455_APP}")
target_include_directories(issue_455_unmodified_sample_compile
                           PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${ISSUE455_REPO_ROOT}/includes")
target_link_libraries(issue_455_unmodified_sample_compile PRIVATE PkgConfig::ISSUE455_GST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME issue_455_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                         "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME issue_455_fixture COMMAND "${Python3_EXECUTABLE}"
                                        "${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py")
set_tests_properties(issue_455_contract issue_455_fixture PROPERTIES TIMEOUT 60)

option(ISSUE_455_ENABLE_AMD "Register Issue 455 AMD device acceptance" OFF)
if(ISSUE_455_ENABLE_AMD)
    set_source_files_properties("${ISSUE455_APP}" PROPERTIES COMPILE_FLAGS "-w")
    add_executable(issue_455_opencv_app "${ISSUE455_APP}")
    target_include_directories(issue_455_opencv_app BEFORE PRIVATE "${ISSUE455_REPO_ROOT}/includes")
    target_link_libraries(issue_455_opencv_app PRIVATE nvds_meta nvdsgst_meta nvbufsurface
                                                       ms_cudart PkgConfig::ISSUE455_GST m)
    set_target_properties(issue_455_opencv_app PROPERTIES OUTPUT_NAME deepstream-opencv-test)
    add_dependencies(
        issue_455_opencv_app
        gstdsexample
        gstnvinfer
        gstnvvideoconvert
        gstnvmultistream
        gstnvdsosd
        gstnvv4l2dec
        gstnveglglessink)
    add_test(
        NAME issue_455_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:issue_455_opencv_app>" "${ISSUE455_REPO_ROOT}"
            "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(
        issue_455_amd_acceptance
        PROPERTIES TIMEOUT
                   300
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "HIP_VISIBLE_DEVICES=0;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
endif()
