# Unmodified deepstream-demuxer-static with two generated URI sources.
find_package(PkgConfig REQUIRED)
pkg_check_modules(DEMUX_GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
get_filename_component(DEMUX_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

add_library(demuxer_branch_probe MODULE branch_probe.c)
target_link_libraries(demuxer_branch_probe PRIVATE PkgConfig::DEMUX_GST ${CMAKE_DL_LIBS})
target_compile_options(demuxer_branch_probe PRIVATE -Wall -Wextra -Werror)
set_target_properties(demuxer_branch_probe PROPERTIES PREFIX "")

add_custom_target(deepstream_demuxer_static_run_deps ALL
                  DEPENDS ms_cudart demuxer_branch_probe nvds_yml_parser nvdsgst_meta
                          nvds_meta gst_helper nvbufsurface
                          test3_fixed_bbox_parser gstnvmultistream
                          gstnvmultiurisrcbin gstnvurisrcbin gstnvinfer
                          gstnvdsosd gstnveglglessink gstnvv4l2dec)

add_test(NAME deepstream_demuxer_static_host
         COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_host.sh
                 $<TARGET_FILE:demuxer_branch_probe>
                 $<TARGET_FILE_DIR:gstnvmultistream>
                 $<TARGET_FILE:test3_fixed_bbox_parser>
                 ${DEMUX_REPO_ROOT}/src/apps/sample_apps/deepstream-demuxer-static
                 ${DEMUX_REPO_ROOT}
                 ${CMAKE_BINARY_DIR})
set_tests_properties(deepstream_demuxer_static_host PROPERTIES
                     TIMEOUT 120 SKIP_REGULAR_EXPRESSION "(^|\\n)SKIP: ")
mainstream_archive_link_env(deepstream_demuxer_static_host)
