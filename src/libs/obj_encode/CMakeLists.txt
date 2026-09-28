# Clean-room object JPEG encoder, public ABI: includes/nvds_obj_encode.h.
find_package(JPEG REQUIRED)
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTJPEG REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
add_library(nvds_batch_jpegenc SHARED nvds_obj_encode.c)
target_include_directories(nvds_batch_jpegenc PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(nvds_batch_jpegenc PRIVATE nvbufsurface nvbufsurftransform nvds_meta
                                                 JPEG::JPEG Threads::Threads PkgConfig::GSTJPEG)
target_compile_options(nvds_batch_jpegenc PRIVATE -Wall -Wextra -Werror)

# Statically linked dependencies are implementation details of this ABI.
if(APPLE)
    target_link_options(nvds_batch_jpegenc PRIVATE
                        "LINKER:-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/exports.macos")
elseif(UNIX)
    target_link_options(nvds_batch_jpegenc PRIVATE
                        "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
endif()
