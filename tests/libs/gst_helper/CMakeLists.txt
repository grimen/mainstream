find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET glib-2.0 gstreamer-1.0)
add_executable(test_gst_helper test_gst_helper.c)
target_include_directories(test_gst_helper PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_gst_helper PRIVATE gst_helper PkgConfig::DEPS)
target_compile_options(test_gst_helper PRIVATE -Wall -Wextra -Werror)
add_test(NAME gst_helper COMMAND test_gst_helper)

# Latency family (#316): one process per environment mode.
add_executable(test_latency_meta test_latency_meta.c)
target_include_directories(test_latency_meta
                           PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_latency_meta PRIVATE gst_helper PkgConfig::DEPS m)
target_compile_options(test_latency_meta PRIVATE -Wall -Wextra -Werror)
foreach(mode off on silent component)
    add_test(NAME gst_helper_latency_${mode} COMMAND test_latency_meta ${mode})
endforeach()

add_executable(test_nvmessage test_nvmessage.c)
target_include_directories(test_nvmessage PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_nvmessage PRIVATE gst_helper PkgConfig::DEPS)
target_compile_options(test_nvmessage PRIVATE -Wall -Wextra -Werror)
add_test(NAME gst_helper_nvmessage COMMAND test_nvmessage)

add_executable(test_nvquery test_nvquery.c)
target_include_directories(test_nvquery PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes)
target_link_libraries(test_nvquery PRIVATE gst_helper PkgConfig::DEPS)
target_compile_options(test_nvquery PRIVATE -Wall -Wextra -Werror)
add_test(NAME gst_helper_nvquery COMMAND test_nvquery)
