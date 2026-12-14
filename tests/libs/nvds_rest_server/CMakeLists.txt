find_package(PkgConfig REQUIRED)

# This GLib-only contract runs even without the full REST server.
pkg_check_modules(METRICS_GLIB REQUIRED IMPORTED_TARGET glib-2.0)
add_executable(
    test_nvds_rest_metrics test_nvds_rest_metrics.cpp
                           ${CMAKE_SOURCE_DIR}/../src/utils/nvds_rest_server/nvds_rest_metrics.cpp)
target_include_directories(test_nvds_rest_metrics
                           PRIVATE ${CMAKE_SOURCE_DIR}/../src/utils/nvds_rest_server)
target_link_libraries(test_nvds_rest_metrics PRIVATE PkgConfig::METRICS_GLIB)
target_compile_options(test_nvds_rest_metrics PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvds_rest_metrics PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nvds_rest_metrics COMMAND test_nvds_rest_metrics)
set_tests_properties(nvds_rest_metrics PROPERTIES TIMEOUT 30)

# Element-side reload events (nvinfer / nvtracker / nvdsanalytics). Does not need jsoncpp; the
# nvmultiurisrcbin REST part is compiled in when nvds_rest_server is built.
pkg_check_modules(RELOAD_GST QUIET IMPORTED_TARGET gstreamer-1.0 gstreamer-check-1.0)
if(RELOAD_GST_FOUND
   AND TARGET gstnvinfer
   AND TARGET gstnvtracker
   AND TARGET gstnvdsanalytics)
    add_library(test_mock_nvmot MODULE mock_nvmot.cpp)
    target_include_directories(test_mock_nvmot PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
    target_compile_options(test_mock_nvmot PRIVATE -Wall -Wextra -Werror)
    set_target_properties(
        test_mock_nvmot
        PROPERTIES PREFIX "lib"
                   CXX_STANDARD 17
                   CXX_STANDARD_REQUIRED ON)

    add_executable(test_nvds_reload_events test_nvds_reload_events.c)
    target_include_directories(test_nvds_reload_events PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
    target_link_libraries(test_nvds_reload_events PRIVATE PkgConfig::RELOAD_GST nvdsgst_meta
                                                          nvds_meta ${CMAKE_DL_LIBS})
    target_compile_options(test_nvds_reload_events PRIVATE -Wall -Wextra -Werror)
    target_compile_definitions(test_nvds_reload_events
                               PRIVATE MOCK_NVMOT_SO="$<TARGET_FILE:test_mock_nvmot>")
    add_dependencies(test_nvds_reload_events test_mock_nvmot gstnvinfer gstnvtracker
                     gstnvdsanalytics)
    if(TARGET nvds_rest_server AND TARGET gstnvmultiurisrcbin)
        target_compile_definitions(test_nvds_reload_events PRIVATE MS_TEST_NVDS_REST=1)
        add_dependencies(test_nvds_reload_events gstnvmultiurisrcbin gstnvurisrcbin
                         gstnvmultistream)
    endif()
    add_test(NAME nvds_reload_events COMMAND test_nvds_reload_events)
    set_tests_properties(
        nvds_reload_events PROPERTIES TIMEOUT 90 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                      "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
endif()

if(NOT TARGET nvds_rest_server)
    message(STATUS "test_nvds_rest_server skipped (no nvds_rest_server / jsoncpp)")
    return()
endif()
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
pkg_check_modules(JSONCPP REQUIRED IMPORTED_TARGET jsoncpp)

add_executable(test_nvds_rest_server test_nvds_rest_server.cpp)
target_link_libraries(test_nvds_rest_server PRIVATE nvds_rest_server PkgConfig::GST
                                                    PkgConfig::JSONCPP)
target_compile_options(test_nvds_rest_server PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvds_rest_server PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nvds_rest_server COMMAND test_nvds_rest_server)
set_tests_properties(nvds_rest_server PROPERTIES TIMEOUT 30)

# G12: /api/v1/metrics reconfigure + shared fps/latency auto-source.
if(TARGET nvds_otel)
    add_executable(test_nvds_rest_metrics_otel test_nvds_rest_metrics_otel.cpp)
    target_include_directories(test_nvds_rest_metrics_otel
                               PRIVATE ${CMAKE_SOURCE_DIR}/../src/utils/nvds_rest_server)
    target_link_libraries(test_nvds_rest_metrics_otel PRIVATE nvds_rest_server nvds_otel
                                                              PkgConfig::JSONCPP)
    target_compile_options(test_nvds_rest_metrics_otel PRIVATE -Wall -Wextra -Werror)
    set_target_properties(test_nvds_rest_metrics_otel PROPERTIES CXX_STANDARD 17
                                                                 CXX_STANDARD_REQUIRED ON)
    add_test(NAME nvds_rest_metrics_otel COMMAND test_nvds_rest_metrics_otel)
    set_tests_properties(nvds_rest_metrics_otel PROPERTIES TIMEOUT 30)

    add_executable(test_nvds_rest_faults test_nvds_rest_faults.cpp)
    target_include_directories(test_nvds_rest_faults
                               PRIVATE ${CMAKE_SOURCE_DIR}/../src/utils/nvds_rest_server)
    target_link_libraries(
        test_nvds_rest_faults PRIVATE nvds_rest_server nvds_otel nvdsgst_customevent PkgConfig::GST
                                      PkgConfig::JSONCPP)
    target_compile_options(test_nvds_rest_faults PRIVATE -Wall -Wextra -Werror)
    target_link_options(
        test_nvds_rest_faults
        PRIVATE
        -Wl,--wrap=socket
        -Wl,--wrap=getsockname
        -Wl,--wrap=poll
        -Wl,--wrap=accept
        -Wl,--wrap=nvds_otel_start
        -Wl,--wrap=nvds_otel_reconfigure)
    set_target_properties(test_nvds_rest_faults PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    add_test(NAME nvds_rest_faults COMMAND test_nvds_rest_faults)
    set_tests_properties(nvds_rest_faults PROPERTIES TIMEOUT 60)
endif()
