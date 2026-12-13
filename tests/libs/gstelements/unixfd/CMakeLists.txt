find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-allocators-1.0)

add_executable(test_nvunixfd test_nvunixfd.c)
target_link_libraries(test_nvunixfd PRIVATE gstelements_unixfd PkgConfig::GST)
target_compile_options(test_nvunixfd PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvunixfd COMMAND test_nvunixfd)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME nvunixfd_dmabuf COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/test_nvunixfd_dmabuf.py")
add_executable(test_nvunixfd_surface test_nvunixfd_surface.c)
target_link_libraries(test_nvunixfd_surface PRIVATE gstelements_unixfd PkgConfig::GST)
target_compile_options(test_nvunixfd_surface PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvunixfd_surface COMMAND test_nvunixfd_surface)
set_tests_properties(nvunixfd_dmabuf PROPERTIES TIMEOUT 40
    SKIP_REGULAR_EXPRESSION "^SKIP:"
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
set_tests_properties(nvunixfd_surface PROPERTIES TIMEOUT 40
    SKIP_REGULAR_EXPRESSION "^SKIP:"
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
set_tests_properties(nvunixfd PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")
pkg_check_modules(GST_IPC REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-video-1.0 gstreamer-allocators-1.0)
add_executable(test_nvunixfd_ipc test_nvunixfd_ipc.c)
target_include_directories(test_nvunixfd_ipc PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_nvunixfd_ipc PRIVATE PkgConfig::GST_IPC)
target_compile_options(test_nvunixfd_ipc PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvunixfd_ipc gstnvunixfd)
add_test(NAME nvunixfd_ipc COMMAND test_nvunixfd_ipc)
set_tests_properties(nvunixfd_ipc PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP:"
    ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
pkg_check_modules(GST_STANDIN REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-video-1.0 gstreamer-allocators-1.0)
add_executable(test_nvunixfd_standin test_nvunixfd_standin.c)
target_link_libraries(test_nvunixfd_standin PRIVATE gstelements_unixfd PkgConfig::GST_STANDIN)
target_include_directories(test_nvunixfd_standin PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_options(test_nvunixfd_standin PRIVATE -Wl,--wrap=gst_dmabuf_allocator_alloc
                    -Wl,--wrap=gst_buffer_copy_into -Wl,--wrap=gst_buffer_add_custom_meta
                    -Wl,--wrap=nvbuf_fdmap_import -Wl,--wrap=nvbuf_fdmap_destroy)
target_compile_options(test_nvunixfd_standin PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvunixfd_standin COMMAND test_nvunixfd_standin)
set_tests_properties(nvunixfd_standin PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP:")
target_compile_definitions(test_nvunixfd_ipc PRIVATE
                           NVUNIXFD_PLUGIN="$<TARGET_FILE:gstnvunixfd>")
