find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE661_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0 glib-2.0)

get_filename_component(ISSUE661_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE661_APP "${ISSUE661_ROOT}/src/apps/reference_apps/deepstream-custom-tile-config")

add_executable(issue661_layout test_layout.c "${ISSUE661_APP}/custom_tiler_layout.c")
target_include_directories(issue661_layout PRIVATE "${ISSUE661_APP}")
target_link_libraries(issue661_layout PRIVATE PkgConfig::ISSUE661_GST m)
target_compile_options(issue661_layout PRIVATE -Wall -Wextra -Werror)
add_test(NAME issue_661_layout COMMAND issue661_layout)

add_executable(issue661_gap test_gap.c)
target_include_directories(issue661_gap PRIVATE "${ISSUE661_APP}" "${CMAKE_SOURCE_DIR}/../includes"
                           "${CMAKE_SOURCE_DIR}/libs/gstelements/tiler")
target_link_libraries(issue661_gap PRIVATE gstelements_tiler nvbufsurface nvds_meta nvdsgst_meta
                      PkgConfig::ISSUE661_GST)
target_compile_options(issue661_gap PRIVATE -Wall -Wextra -Werror)
set_target_properties(issue661_gap PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME issue_661_gap_host COMMAND issue661_gap host)
add_test(NAME issue_661_amd COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd.sh"
         "$<TARGET_FILE:issue661_gap>")
set_tests_properties(issue_661_amd PROPERTIES RUN_SERIAL TRUE TIMEOUT 300
                     ENVIRONMENT "HIP_VISIBLE_DEVICES=0" SKIP_REGULAR_EXPRESSION "^SKIP")
