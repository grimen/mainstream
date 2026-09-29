# packet nvds-rest-server — POSIX HTTP + JSON implementing includes/nvds_rest_server.h
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

# REST reload events (#381, includes/gst-nvdscustomevent.h). GStreamer only,
# so nvinfer / nvtracker / nvdsanalytics link it with or without jsoncpp.
add_library(nvdsgst_customevent STATIC nvds_reload_events.c)
target_include_directories(nvdsgst_customevent PUBLIC ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvdsgst_customevent PUBLIC PkgConfig::GST)
target_compile_options(nvdsgst_customevent PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdsgst_customevent PROPERTIES POSITION_INDEPENDENT_CODE ON)

pkg_check_modules(JSONCPP QUIET IMPORTED_TARGET jsoncpp)
if(NOT JSONCPP_FOUND)
    message(STATUS "nvds_rest_server skipped (jsoncpp not found; frozen header includes json/json.h)")
    return()
endif()

set(NVDS_REST_METRICS_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../utils/nvds_rest_server/nvds_rest_metrics.cpp)

add_library(nvds_rest_server STATIC nvds_rest_server.cpp ${NVDS_REST_METRICS_SRC})
target_include_directories(nvds_rest_server PUBLIC ${CMAKE_SOURCE_DIR}/../includes
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../utils/nvds_rest_server)
target_link_libraries(nvds_rest_server PUBLIC PkgConfig::GST PkgConfig::JSONCPP Threads::Threads
                      nvds_otel)
target_compile_options(nvds_rest_server PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvds_rest_server PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_STANDARD 17
                      CXX_STANDARD_REQUIRED ON)

add_library(nvds_rest_server_shared SHARED nvds_rest_server.cpp ${NVDS_REST_METRICS_SRC})
target_include_directories(nvds_rest_server_shared PUBLIC ${CMAKE_SOURCE_DIR}/../includes
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../utils/nvds_rest_server)
target_link_libraries(nvds_rest_server_shared PUBLIC PkgConfig::GST PkgConfig::JSONCPP
                      Threads::Threads nvds_otel)
target_compile_options(nvds_rest_server_shared PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvds_rest_server_shared PROPERTIES OUTPUT_NAME nvds_rest_server
                      POSITION_INDEPENDENT_CODE ON CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
