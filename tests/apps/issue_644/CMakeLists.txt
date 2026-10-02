# Issue #644: real dsexample blur plus same-frame sink/source RGBA evidence.
# The deepstream-opencv-test sources and configs stay byte-for-byte.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE644_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 glib-2.0)
get_filename_component(ISSUE644_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE644_APP_SRC
    "${ISSUE644_ROOT}/src/apps/sample_apps/deepstream-opencv-test/deepstream_opencv_test.c")
set(ISSUE644_CUDA "${ISSUE644_ROOT}/tests/libs/gstelements/eglsink/stubs")

set_source_files_properties("${ISSUE644_APP_SRC}" PROPERTIES COMPILE_FLAGS "-w")
add_executable(deepstream_opencv_test_host
               "${ISSUE644_APP_SRC}"
               "${ISSUE644_CUDA}/cuda_runtime_stub.c")
target_include_directories(deepstream_opencv_test_host PRIVATE
                           "${ISSUE644_CUDA}" "${ISSUE644_ROOT}/includes")
target_link_libraries(deepstream_opencv_test_host PRIVATE
                      nvds_meta nvdsgst_meta nvbufsurface PkgConfig::ISSUE644_GST m)
add_dependencies(deepstream_opencv_test_host gstdsexample gstnvinfer gstnvvideoconvert
                 gstnvmultistream gstnvdsosd gstnvv4l2dec gstnveglglessink)

add_executable(issue_644_blur_probe test_blur_probe.c)
target_link_libraries(issue_644_blur_probe PRIVATE nvds_meta nvdsgst_meta PkgConfig::ISSUE644_GST)
target_compile_options(issue_644_blur_probe PRIVATE -Wall -Wextra -Werror)
add_dependencies(issue_644_blur_probe gstdsexample)

add_test(NAME issue_644_contract
         COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/test_contract.py")
set_tests_properties(issue_644_contract PROPERTIES TIMEOUT 60)

add_test(NAME issue_644_link
         COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/check_link.py"
                 "$<TARGET_FILE:gstdsexample>"
                 "${ISSUE644_APP_SRC}")
set_tests_properties(issue_644_link PROPERTIES TIMEOUT 60
                     DEPENDS "gstdsexample")

add_test(NAME issue_644_blur
         COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/test_blur.py"
                 "$<TARGET_FILE:issue_644_blur_probe>"
                 "$<TARGET_FILE_DIR:gstdsexample>"
                 "$<TARGET_FILE:gstdsexample>")
set_tests_properties(issue_644_blur PROPERTIES TIMEOUT 60
                     SKIP_REGULAR_EXPRESSION "^SKIP:"
                     DEPENDS "issue_644_blur_probe;gstdsexample")

add_test(NAME issue_644_amd
         COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/run_amd.sh"
                 "$<TARGET_FILE:deepstream_opencv_test_host>"
                 "$<TARGET_FILE_DIR:gstdsexample>"
                 "${ISSUE644_ROOT}")
set_tests_properties(issue_644_amd PROPERTIES
                     TIMEOUT 900
                     RUN_SERIAL TRUE
                     ENVIRONMENT "HIP_VISIBLE_DEVICES=0")
if(NOT EXISTS "/dev/dri/renderD128")
    set_tests_properties(issue_644_amd PROPERTIES SKIP_REGULAR_EXPRESSION "(^|\n)SKIP:")
endif()
