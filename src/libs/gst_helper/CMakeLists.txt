find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET glib-2.0 gstreamer-1.0)
add_library(gst_helper STATIC nvdsgst_helper.c nvds_latency_meta.c nvevent.c nvmessage.c nvquery.c)
target_include_directories(gst_helper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(gst_helper PUBLIC PkgConfig::DEPS nvdsgst_meta nvbufsurface)
target_compile_options(gst_helper PRIVATE -Wall -Wextra -Werror)

# mainstream patch (patches/savant-portable-binding.md): shared helper for native Savant and pyds consumers.
add_library(nvdsgst_helper SHARED nvdsgst_helper.c nvds_latency_meta.c nvevent.c nvmessage.c
                                  nvquery.c)
target_include_directories(nvdsgst_helper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes)
target_link_libraries(nvdsgst_helper PUBLIC PkgConfig::DEPS nvdsgst_meta nvbufsurface)
target_compile_options(nvdsgst_helper PRIVATE -Wall -Wextra -Werror)
set_target_properties(nvdsgst_helper PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/libs")

# These SDK control protocols are already supplied as Apache-2.0 source.
set(NVDS_CONTROL_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/../../gst-utils/gstnvcustomhelper/gst-nvcustomevent.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../../gst-utils/gstnvdscustomhelper/gst-nvdscustomevent.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../../gst-utils/gstnvdscustomhelper/gst-nvdscustommessage.c)
add_library(nvdsgst_customhelper SHARED ${NVDS_CONTROL_SOURCES})
target_include_directories(nvdsgst_customhelper PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../includes ${CMAKE_CURRENT_SOURCE_DIR}/../../apps/common/includes)
target_link_libraries(nvdsgst_customhelper PUBLIC PkgConfig::DEPS)
set_target_properties(nvdsgst_customhelper PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs)
install(TARGETS nvdsgst_helper nvdsgst_customhelper LIBRARY DESTINATION lib)

# Preserve the frozen helper ABI placement while providing the SDK loader names.
function(mainstream_helper_sdk_alias target sdk_name)
    set(alias_name "lib${sdk_name}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E create_symlink "$<TARGET_FILE_NAME:${target}>"
                "$<TARGET_FILE_DIR:${target}>/${alias_name}")
    install(CODE "file(CREATE_LINK \"$<TARGET_FILE_NAME:${target}>\" \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/lib/${alias_name}\" SYMBOLIC)")
endfunction()
mainstream_helper_sdk_alias(nvdsgst_helper nvdsbufferpool)
mainstream_helper_sdk_alias(nvdsgst_customhelper gstnvcustomhelper)
