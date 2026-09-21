# packet nvds-rest-server — POSIX HTTP + JSON implementing includes/nvds_rest_server.h
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
pkg_check_modules(JSONCPP QUIET IMPORTED_TARGET jsoncpp)
if(NOT JSONCPP_FOUND)
    message(STATUS "nvds_rest_server skipped (jsoncpp not found; frozen header includes json/json.h)")
    return()
endif()

add_library(nvds_rest_server STATIC nvds_rest_server.cpp)
target_include_directories(nvds_rest_server PUBLIC ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvds_rest_server PUBLIC PkgConfig::GST PkgConfig::JSONCPP Threads::Threads)
target_compile_options(nvds_rest_server PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvds_rest_server PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_STANDARD 17
                      CXX_STANDARD_REQUIRED ON)

add_library(nvds_rest_server_shared SHARED nvds_rest_server.cpp)
target_include_directories(nvds_rest_server_shared PUBLIC ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvds_rest_server_shared PUBLIC PkgConfig::GST PkgConfig::JSONCPP
                      Threads::Threads)
target_compile_options(nvds_rest_server_shared PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvds_rest_server_shared PROPERTIES OUTPUT_NAME nvds_rest_server
                      POSITION_INDEPENDENT_CODE ON CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
