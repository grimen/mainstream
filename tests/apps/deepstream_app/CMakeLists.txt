# deepstream-app / test5-shaped YAML e2e (issue #208)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_deepstream_app test_deepstream_app.c)
target_link_libraries(test_deepstream_app PRIVATE mainstream_app PkgConfig::GST ${CMAKE_DL_LIBS})
target_include_directories(test_deepstream_app PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_deepstream_app PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_deepstream_app PRIVATE GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>"
                                "DEEPSTREAM_APP_BIN=\"$<TARGET_FILE:deepstream-app>\"")
set_target_properties(test_deepstream_app PROPERTIES LINKER_LANGUAGE CXX)
add_dependencies(
    test_deepstream_app
    deepstream-app
    gstnvvideoconvert
    gstnvmultistream
    gstnvinfer
    gstnvtracker
    gstnvdsosd
    gstnvmultistreamtiler
    gstnvurisrcbin
    gstnvv4l2dec
    gstnvv4l2enc)
add_test(NAME deepstream_app_dummy COMMAND test_deepstream_app)
set_tests_properties(
    deepstream_app_dummy PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                    "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

# deepstream-app full-config conformance via the CLI (issue #378) Fail before tests if the active
# GStreamer environment lacks a codec or muxer exercised by this config contract. In particular,
# codec=3 needs gst-libav.
find_program(GST_INSPECT_EXECUTABLE gst-inspect-1.0)
if(NOT GST_INSPECT_EXECUTABLE)
    message(FATAL_ERROR "deepstream_app_config requires gst-inspect-1.0")
endif()
foreach(
    gst_element IN
    ITEMS avenc_mpeg4
          x264enc
          x265enc
          h264parse
          h265parse
          mpeg4videoparse
          qtmux
          matroskamux
          videotestsrc
          filesink)
    execute_process(
        COMMAND ${GST_INSPECT_EXECUTABLE} ${gst_element}
        RESULT_VARIABLE gst_inspect_result
        OUTPUT_QUIET ERROR_QUIET)
    if(NOT gst_inspect_result STREQUAL "0")
        message(
            FATAL_ERROR
                "deepstream_app_config requires ${gst_element} (gst-libav provides avenc_mpeg4); configure and test from the same GStreamer environment"
        )
    endif()
endforeach()
# CTest replaces GST_PLUGIN_PATH for this test. Preserve the libav directory found at configure
# time, including when it came from a Nix development shell.
execute_process(
    COMMAND ${GST_INSPECT_EXECUTABLE} avenc_mpeg4
    OUTPUT_VARIABLE gst_libav_details
    ERROR_QUIET)
string(REGEX MATCH "Filename[ \t]+([^\r\n]+)" gst_libav_match "${gst_libav_details}")
if(NOT CMAKE_MATCH_1)
    message(FATAL_ERROR "deepstream_app_config could not locate the avenc_mpeg4 plugin file")
endif()
get_filename_component(gst_libav_dir "${CMAKE_MATCH_1}" DIRECTORY)
add_executable(test_deepstream_app_config test_deepstream_app_config.c)
target_link_libraries(test_deepstream_app_config PRIVATE PkgConfig::GST)
target_compile_options(test_deepstream_app_config PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_deepstream_app_config PRIVATE GST_PLUGIN_DIR="$<TARGET_FILE_DIR:gstnvvideoconvert>"
                                       "DEEPSTREAM_APP_BIN=\"$<TARGET_FILE:deepstream-app>\"")
add_dependencies(
    test_deepstream_app_config
    deepstream-app
    gstnvvideoconvert
    gstnvmultistream
    gstnvinfer
    gstnvtracker
    gstnvdsosd
    gstnvmultistreamtiler
    gstnvurisrcbin
    gstnvv4l2dec
    gstnvv4l2enc
    gstnveglglessink)
add_test(NAME deepstream_app_config COMMAND test_deepstream_app_config)
set(_app_test_env "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins:${gst_libav_dir}")
if(EXISTS "/dev/dri/renderD128")
    list(APPEND _app_test_env "MAINSTREAM_VA_RENDER_DEVICE=128" "MAINSTREAM_545_HARDWARE=1")
endif()
set_tests_properties(deepstream_app_config PROPERTIES TIMEOUT 300 ENVIRONMENT "${_app_test_env}")
