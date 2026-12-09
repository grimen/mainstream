find_package(PkgConfig REQUIRED)
pkg_check_modules(IMAGE_DECODE_LINK_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 glib-2.0)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(IMAGE_DECODE_LINK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(IMAGE_DECODE_LINK_APP
    "${IMAGE_DECODE_LINK_ROOT}/src/apps/sample_apps/deepstream-image-decode-test/deepstream_image_decode_app.c")

add_library(image_decode_link_app_obj OBJECT "${IMAGE_DECODE_LINK_APP}")
target_include_directories(image_decode_link_app_obj PRIVATE
                           "${IMAGE_DECODE_LINK_ROOT}/includes"
                           "${CMAKE_CURRENT_SOURCE_DIR}/cuda_decl")
target_link_libraries(image_decode_link_app_obj PRIVATE PkgConfig::IMAGE_DECODE_LINK_GST)
target_compile_options(image_decode_link_app_obj PRIVATE -w)

# Real runtime link. cudaGetDevice stays unresolved: this machine has no
# CUDA SDK, and a cuda stand-in must not satisfy it.
add_executable(image_decode_link_image_decode $<TARGET_OBJECTS:image_decode_link_app_obj>)
target_link_libraries(image_decode_link_image_decode PRIVATE gst_helper nvdsgst_meta nvds_meta
                      PkgConfig::IMAGE_DECODE_LINK_GST m)
target_link_options(image_decode_link_image_decode PRIVATE -Wl,--unresolved-symbols=ignore-all)

add_test(NAME image_decode_link_image_decode_link
         COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/link_oracle.py"
                 "$<TARGET_FILE:image_decode_link_image_decode>"
                 "$<TARGET_OBJECTS:image_decode_link_app_obj>"
                 "${CMAKE_CXX_COMPILER}"
                 "$<TARGET_FILE:nvdsgst_meta>"
                 "$<TARGET_FILE:nvds_meta>")
set_tests_properties(image_decode_link_image_decode_link PROPERTIES DEPENDS image_decode_link_image_decode)
