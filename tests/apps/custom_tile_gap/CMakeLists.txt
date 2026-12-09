find_package(PkgConfig REQUIRED)
pkg_check_modules(CUSTOM_TILE_GAP_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0 glib-2.0)

get_filename_component(CUSTOM_TILE_GAP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(CUSTOM_TILE_GAP_APP "${CUSTOM_TILE_GAP_ROOT}/src/apps/reference_apps/deepstream-custom-tile-config")

add_executable(custom_tile_gap_layout test_layout.c "${CUSTOM_TILE_GAP_APP}/custom_tiler_layout.c")
target_include_directories(custom_tile_gap_layout PRIVATE "${CUSTOM_TILE_GAP_APP}")
target_link_libraries(custom_tile_gap_layout PRIVATE PkgConfig::CUSTOM_TILE_GAP_GST m)
target_compile_options(custom_tile_gap_layout PRIVATE -Wall -Wextra -Werror)
add_test(NAME custom_tile_gap_layout COMMAND custom_tile_gap_layout)

add_executable(custom_tile_gap_gap test_gap.c)
target_include_directories(custom_tile_gap_gap PRIVATE "${CUSTOM_TILE_GAP_APP}" "${CMAKE_SOURCE_DIR}/../includes"
                           "${CMAKE_SOURCE_DIR}/libs/gstelements/tiler")
target_link_libraries(custom_tile_gap_gap PRIVATE gstelements_tiler nvbufsurface nvds_meta nvdsgst_meta
                      PkgConfig::CUSTOM_TILE_GAP_GST)
target_compile_options(custom_tile_gap_gap PRIVATE -Wall -Wextra -Werror)
set_target_properties(custom_tile_gap_gap PROPERTIES LINKER_LANGUAGE CXX)
add_test(NAME custom_tile_gap_gap_host COMMAND custom_tile_gap_gap host)
add_test(NAME custom_tile_gap_amd COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_amd.sh"
         "$<TARGET_FILE:custom_tile_gap_gap>")
set_tests_properties(custom_tile_gap_amd PROPERTIES RUN_SERIAL TRUE TIMEOUT 300
                     ENVIRONMENT "HIP_VISIBLE_DEVICES=0" SKIP_REGULAR_EXPRESSION "^SKIP")
