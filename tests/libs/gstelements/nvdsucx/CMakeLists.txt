find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

# A UCX build: UCX failures are injected at the library boundary (ucx_fault.c); a failing ucp_init
# holds the element on its host TCP fallback.
pkg_check_modules(UCX QUIET ucx)
function(nvdsucx_test_ucx_faults target)
    if(UCX_FOUND)
        target_sources(${target} PRIVATE ucx_fault.c)
        target_compile_definitions(${target} PRIVATE TEST_HAVE_UCX=1)
        target_include_directories(${target} PRIVATE ${UCX_INCLUDE_DIRS})
        target_link_options(
            ${target} PRIVATE
            -Wl,--wrap=ucp_config_read,--wrap=ucp_init_version,--wrap=ucp_worker_create
            -Wl,--wrap=ucp_request_check_status)
    endif()
endfunction()

add_executable(test_nvdsucx test_nvdsucx.c)
target_link_libraries(test_nvdsucx PRIVATE gstelements_nvdsucx)
target_compile_options(test_nvdsucx PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx COMMAND test_nvdsucx)

add_executable(test_nvdsucx_live test_nvdsucx_live.c)
target_link_libraries(test_nvdsucx_live PRIVATE gstelements_nvdsucx)
target_compile_options(test_nvdsucx_live PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx_live COMMAND test_nvdsucx_live)
set_tests_properties(nvdsucx_live PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")

pkg_check_modules(GST_APP REQUIRED IMPORTED_TARGET gstreamer-app-1.0)
add_executable(test_nvdsucx_surface test_nvdsucx_surface.c)
target_link_libraries(test_nvdsucx_surface PRIVATE gstelements_nvdsucx nvbufsurface
                                                   PkgConfig::GST_APP)
target_compile_options(test_nvdsucx_surface PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx_surface COMMAND test_nvdsucx_surface)
set_tests_properties(nvdsucx_surface PROPERTIES TIMEOUT 20 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvdsucx_multi test_nvdsucx_multi.c)
target_link_libraries(test_nvdsucx_multi PRIVATE gstelements_nvdsucx)
target_compile_options(test_nvdsucx_multi PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx_multi COMMAND test_nvdsucx_multi)
set_tests_properties(nvdsucx_multi PROPERTIES TIMEOUT 10 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvdsucx_transport test_nvdsucx_transport.c)
target_link_libraries(test_nvdsucx_transport PRIVATE gstelements_nvdsucx nvbufsurface
                                                     PkgConfig::GST_APP)
target_compile_options(test_nvdsucx_transport PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx_transport COMMAND test_nvdsucx_transport)
set_tests_properties(nvdsucx_transport PROPERTIES TIMEOUT 120)

add_executable(test_nvdsucx_stop test_nvdsucx_stop.c)
target_link_libraries(test_nvdsucx_stop PRIVATE gstelements_nvdsucx PkgConfig::GST_APP)
target_compile_options(test_nvdsucx_stop PRIVATE -Wall -Wextra -Werror)
nvdsucx_test_ucx_faults(test_nvdsucx_stop)
add_test(NAME nvdsucx_stop COMMAND test_nvdsucx_stop)
set_tests_properties(nvdsucx_stop PROPERTIES TIMEOUT 60)

add_executable(test_nvdsucx_errors test_nvdsucx_errors.c)
target_link_libraries(test_nvdsucx_errors PRIVATE gstelements_nvdsucx nvbufsurface
                                                  PkgConfig::GST_APP)
target_compile_options(test_nvdsucx_errors PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvdsucx_errors COMMAND test_nvdsucx_errors)
set_tests_properties(nvdsucx_errors PROPERTIES TIMEOUT 120)

add_executable(test_nvdsucx_io test_nvdsucx_io.c)
target_link_libraries(test_nvdsucx_io PRIVATE gstelements_nvdsucx)
target_compile_options(test_nvdsucx_io PRIVATE -Wall -Wextra -Werror)
target_link_options(test_nvdsucx_io PRIVATE -Wl,--wrap=g_socket_new,--wrap=g_socket_listen)
nvdsucx_test_ucx_faults(test_nvdsucx_io)
if(UCX_FOUND)
    target_link_options(test_nvdsucx_io PRIVATE -Wl,--wrap=ucp_ep_create
                        -Wl,--wrap=g_cond_wait_until,--wrap=g_get_monotonic_time)
endif()
add_test(NAME nvdsucx_io COMMAND test_nvdsucx_io)
set_tests_properties(nvdsucx_io PROPERTIES TIMEOUT 120)

# Loads the module itself, so it must not link the static element library.
add_executable(test_nvdsucx_plugin test_nvdsucx_plugin.c)
target_link_libraries(test_nvdsucx_plugin PRIVATE PkgConfig::GST ${CMAKE_DL_LIBS})
target_compile_options(test_nvdsucx_plugin PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvdsucx_plugin gstnvdsucx)
add_test(NAME nvdsucx_plugin COMMAND test_nvdsucx_plugin $<TARGET_FILE:gstnvdsucx>)
add_test(NAME nvdsucx_plugin_static COMMAND test_nvdsucx_plugin $<TARGET_FILE:gstnvdsucx> static)
set_tests_properties(nvdsucx_plugin_static PROPERTIES ENVIRONMENT
                                                      "GST_PLUGIN_PATH=;GST_PLUGIN_SYSTEM_PATH=")

# Damaged streams replayed to a server source (record + truncate/change every byte).
add_executable(test_nvdsucx_wire test_nvdsucx_wire.c)
target_link_libraries(test_nvdsucx_wire PRIVATE gstelements_nvdsucx nvbufsurface PkgConfig::GST_APP)
target_compile_options(test_nvdsucx_wire PRIVATE -Wall -Wextra -Werror)
nvdsucx_test_ucx_faults(test_nvdsucx_wire)
add_test(NAME nvdsucx_wire COMMAND test_nvdsucx_wire)
set_tests_properties(nvdsucx_wire PROPERTIES TIMEOUT 300 SKIP_REGULAR_EXPRESSION "^SKIP")

# Registration, property and sender failures; gst_element_register is wrapped.
add_executable(test_nvdsucx_faults test_nvdsucx_faults.c)
target_link_libraries(test_nvdsucx_faults PRIVATE gstelements_nvdsucx nvbufsurface
                                                  PkgConfig::GST_APP)
target_compile_options(test_nvdsucx_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvdsucx_faults
    PRIVATE
    -Wl,--wrap=gst_element_register
    -Wl,--wrap=gst_buffer_new_allocate,--wrap=gst_buffer_map
    -Wl,--wrap=gst_mini_object_copy,--wrap=gst_buffer_add_video_sei_meta
    -Wl,--wrap=NvBufSurfaceCreate,--wrap=NvBufSurfaceMap
    -Wl,--wrap=NvBufSurfaceSyncForDevice)
add_test(NAME nvdsucx_faults COMMAND test_nvdsucx_faults)
set_tests_properties(nvdsucx_faults PROPERTIES TIMEOUT 120)
