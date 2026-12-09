# CPU compile boundary for the unchanged upstream OpenCV sample. The AMD ctest is off unless
# OPENCV_DSEXAMPLE_ENABLE_AMD is set, so CPU CI cannot skip-succeed. The host configure turns it on and
# launches the unmodified app.
find_package(PkgConfig REQUIRED)
pkg_check_modules(OPENCV_DSEXAMPLE_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(OPENCV_DSEXAMPLE_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(OPENCV_DSEXAMPLE_APP
    "${OPENCV_DSEXAMPLE_REPO_ROOT}/src/apps/sample_apps/deepstream-opencv-test/deepstream_opencv_test.c")
add_library(opencv_dsexample_unmodified_sample_compile OBJECT "${OPENCV_DSEXAMPLE_APP}")
target_include_directories(opencv_dsexample_unmodified_sample_compile
                           PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${OPENCV_DSEXAMPLE_REPO_ROOT}/includes")
target_link_libraries(opencv_dsexample_unmodified_sample_compile PRIVATE PkgConfig::OPENCV_DSEXAMPLE_GST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME opencv_dsexample_contract COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s
                                         "${CMAKE_CURRENT_SOURCE_DIR}" -p test_contract.py)
add_test(NAME opencv_dsexample_fixture COMMAND "${Python3_EXECUTABLE}"
                                        "${CMAKE_CURRENT_SOURCE_DIR}/check_fixture.py")
set_tests_properties(opencv_dsexample_contract opencv_dsexample_fixture PROPERTIES TIMEOUT 60)

option(OPENCV_DSEXAMPLE_ENABLE_AMD "Register AMD device acceptance" OFF)
if(OPENCV_DSEXAMPLE_ENABLE_AMD)
    set_source_files_properties("${OPENCV_DSEXAMPLE_APP}" PROPERTIES COMPILE_FLAGS "-w")
    add_executable(opencv_dsexample_opencv_app "${OPENCV_DSEXAMPLE_APP}")
    target_include_directories(opencv_dsexample_opencv_app BEFORE PRIVATE "${OPENCV_DSEXAMPLE_REPO_ROOT}/includes")
    target_link_libraries(opencv_dsexample_opencv_app PRIVATE nvds_meta nvdsgst_meta nvbufsurface
                                                       ms_cudart PkgConfig::OPENCV_DSEXAMPLE_GST m)
    set_target_properties(opencv_dsexample_opencv_app PROPERTIES OUTPUT_NAME deepstream-opencv-test)
    add_dependencies(
        opencv_dsexample_opencv_app
        gstdsexample
        gstnvinfer
        gstnvvideoconvert
        gstnvmultistream
        gstnvdsosd
        gstnvv4l2dec
        gstnveglglessink)
    add_test(
        NAME opencv_dsexample_amd_acceptance
        COMMAND
            "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/run_acceptance.py"
            "$<TARGET_FILE:opencv_dsexample_opencv_app>" "${OPENCV_DSEXAMPLE_REPO_ROOT}"
            "${CMAKE_BINARY_DIR}/gst-plugins")
    set_tests_properties(
        opencv_dsexample_amd_acceptance
        PROPERTIES TIMEOUT
                   300
                   RUN_SERIAL
                   TRUE
                   LABELS
                   hardware
                   ENVIRONMENT
                   "HIP_VISIBLE_DEVICES=0;GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
endif()
