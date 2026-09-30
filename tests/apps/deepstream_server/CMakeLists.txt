# Unmodified upstream deepstream-server app (#439), exercised through its
# nvmultiurisrcbin-owned REST mode.
if(NOT TARGET nvds_rest_server)
    message(STATUS "deepstream_server_host skipped (jsoncpp/REST server unavailable)")
    return()
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(SERVER_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0)
get_filename_component(SERVER_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(SERVER_UPSTREAM ${SERVER_REPO_ROOT}/src/apps/sample_apps/deepstream-server)
set(SERVER_CUDA_STUBS ${SERVER_REPO_ROOT}/tests/libs/gstelements/eglsink/stubs)
set_source_files_properties(${SERVER_UPSTREAM}/deepstream_server_app.cpp PROPERTIES COMPILE_FLAGS "-w")

add_executable(deepstream_server_host ${SERVER_UPSTREAM}/deepstream_server_app.cpp
               ${SERVER_CUDA_STUBS}/cuda_runtime_stub.c host_unused_rest_stubs.cpp
               ${SERVER_REPO_ROOT}/src/gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c
               ${SERVER_REPO_ROOT}/tests/apps/test3_multiuri/gst_nvmessage_standin.c)
target_include_directories(deepstream_server_host PRIVATE ${SERVER_CUDA_STUBS}
                           ${SERVER_REPO_ROOT}/includes ${SERVER_UPSTREAM}
                           ${SERVER_REPO_ROOT}/src/apps/common/includes
                           ${SERVER_REPO_ROOT}/src/gst-utils/gstnvdscustomhelper)
target_link_libraries(deepstream_server_host PRIVATE nvds_yml_parser nvds_rest_server
                      nvdsgst_meta nvds_meta PkgConfig::SERVER_GST m)
set_target_properties(deepstream_server_host PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

add_library(gstserverloggerstandin MODULE logger_standin.c)
target_link_libraries(gstserverloggerstandin PRIVATE PkgConfig::SERVER_GST nvdsgst_meta)
target_include_directories(gstserverloggerstandin PRIVATE ${SERVER_REPO_ROOT}/includes)
set_target_properties(gstserverloggerstandin PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins-server-standin)

add_dependencies(deepstream_server_host gstnvmultiurisrcbin gstnvmultistream gstnvdspreprocess gstnvinfer
                 gstnvdsanalytics gstnvdsosd gstnvmultistreamtiler gstnvvideoconvert
                 gstnvv4l2dec gstnvurisrcbin gstnveglglessink gstserverloggerstandin)

add_test(NAME deepstream_server_host_rest
         COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_makefile_host.sh
                 ${SERVER_REPO_ROOT}
                 ${CMAKE_CURRENT_SOURCE_DIR}
                 $<TARGET_FILE:nvds_yml_parser>
                 $<TARGET_FILE:nvds_rest_server>
                 $<TARGET_FILE:nvds_otel>
                 $<TARGET_FILE:nvdsgst_meta>
                 $<TARGET_FILE:nvds_meta>
                 ${CMAKE_BINARY_DIR}/gst-plugins
                 $<TARGET_FILE_DIR:gstserverloggerstandin>)
set_tests_properties(deepstream_server_host_rest PROPERTIES TIMEOUT 180
                     SKIP_REGULAR_EXPRESSION "^SKIP: ")
