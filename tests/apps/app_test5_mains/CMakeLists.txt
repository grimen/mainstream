# Link the NVIDIA deepstream-app and deepstream-test5 mains and run them
# to EOS. The existing deepstream-app targets keep compiling mainstream_app.
# test_mains.py fails (it does not skip) when these binaries are missing.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(APP_TEST5_MAINS_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-video-1.0)
pkg_check_modules(APP_TEST5_MAINS_YAML REQUIRED IMPORTED_TARGET yaml-cpp)
pkg_check_modules(APP_TEST5_MAINS_RTSP REQUIRED IMPORTED_TARGET gstreamer-rtsp-server-1.0)
pkg_check_modules(APP_TEST5_MAINS_X11 REQUIRED IMPORTED_TARGET x11)
pkg_check_modules(APP_TEST5_MAINS_JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
pkg_check_modules(APP_TEST5_MAINS_CRYPTO REQUIRED IMPORTED_TARGET libcrypto)

get_filename_component(APP_TEST5_MAINS_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(APP_TEST5_MAINS_APP "${APP_TEST5_MAINS_REPO}/src/apps/sample_apps/deepstream-app")
set(APP_TEST5_MAINS_TEST5 "${APP_TEST5_MAINS_REPO}/src/apps/sample_apps/deepstream-test5")
file(GLOB APP_TEST5_MAINS_COMMON "${APP_TEST5_MAINS_REPO}/src/apps/common/src/*.c")
file(GLOB APP_TEST5_MAINS_YAML_SRC "${APP_TEST5_MAINS_REPO}/src/apps/common/src/deepstream-yaml/*.cpp")

set(APP_TEST5_MAINS_SHARED
    "${APP_TEST5_MAINS_APP}/deepstream_app.c"
    "${APP_TEST5_MAINS_APP}/deepstream_app_config_parser.c"
    "${APP_TEST5_MAINS_APP}/deepstream_app_config_parser_yaml.cpp"
    ${APP_TEST5_MAINS_COMMON}
    ${APP_TEST5_MAINS_YAML_SRC}
    "${APP_TEST5_MAINS_REPO}/src/utils/nvds_msgapi/common_src/nvds_utils.cpp"
    "${APP_TEST5_MAINS_REPO}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/cuda_hip_shim.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/nvds_version.c")

set_source_files_properties(
    ${APP_TEST5_MAINS_SHARED} "${APP_TEST5_MAINS_APP}/deepstream_app_main.c"
    "${APP_TEST5_MAINS_TEST5}/deepstream_test5_app_main.c" "${APP_TEST5_MAINS_TEST5}/deepstream_utc.c"
    PROPERTIES COMPILE_FLAGS "-w")
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/cuda_hip_shim.c"
                            PROPERTIES COMPILE_FLAGS "-w -I/opt/rocm/include")

function(app_test5_mains_app target output main)
    cmake_parse_arguments(APP "" "" "EXTRA;DEFS" ${ARGN})
    add_executable(${target} ${main} ${APP_EXTRA} ${APP_TEST5_MAINS_SHARED})
    target_include_directories(
        ${target}
        BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${APP_TEST5_MAINS_REPO}/includes"
        "${APP_TEST5_MAINS_REPO}/src/apps/common/includes" "${APP_TEST5_MAINS_APP}"
        "${APP_TEST5_MAINS_REPO}/src/gst-utils/gstnvdscustomhelper")
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE _GNU_SOURCE ${APP_DEFS})
    target_compile_options(${target} PRIVATE -w)
    target_link_libraries(
        ${target}
        PRIVATE PkgConfig::APP_TEST5_MAINS_GST
                PkgConfig::APP_TEST5_MAINS_YAML
                PkgConfig::APP_TEST5_MAINS_RTSP
                PkgConfig::APP_TEST5_MAINS_X11
                PkgConfig::APP_TEST5_MAINS_JSON
                PkgConfig::APP_TEST5_MAINS_CRYPTO
                nvbufsurface
                nvbufsurftransform
                nvdsgst_meta
                nvds_meta
                nvds_logger
                nvds_msgbroker
                gst_helper
                gstelements_nvdssr
                Threads::Threads
                m
                ${CMAKE_DL_LIBS}
                /opt/rocm/lib/libamdhip64.so)
    set_target_properties(${target} PROPERTIES OUTPUT_NAME "${output}" LINKER_LANGUAGE CXX
                                               RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    add_dependencies(
        ${target}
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
endfunction()

app_test5_mains_app(deepstream_app_nvidia deepstream-app-nvidia "${APP_TEST5_MAINS_APP}/deepstream_app_main.c"
             DEFS DS_VERSION_MAJOR=5 DS_VERSION_MINOR=1)
app_test5_mains_app(
    deepstream_test5_nvidia deepstream-test5-nvidia "${APP_TEST5_MAINS_TEST5}/deepstream_test5_app_main.c"
    EXTRA "${APP_TEST5_MAINS_TEST5}/deepstream_utc.c" DEFS DS_VERSION_MAJOR=5 DS_VERSION_MINOR=0)
target_include_directories(deepstream_test5_nvidia BEFORE PRIVATE "${APP_TEST5_MAINS_TEST5}")

add_test(NAME app_test5_mains_nvidia_mains
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_mains.py
                 --build ${CMAKE_BINARY_DIR})
set_tests_properties(app_test5_mains_nvidia_mains PROPERTIES LABELS hardware TIMEOUT 600 RUN_SERIAL TRUE
                     WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/..)
