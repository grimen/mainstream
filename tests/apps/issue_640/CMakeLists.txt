find_package(PkgConfig REQUIRED)
pkg_check_modules(ISSUE640_GST REQUIRED IMPORTED_TARGET gstreamer-1.0 glib-2.0)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ISSUE640_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(ISSUE640_APP
    "${ISSUE640_ROOT}/src/apps/sample_apps/deepstream-image-decode-test/deepstream_image_decode_app.c")

add_library(issue640_app_obj OBJECT "${ISSUE640_APP}")
target_include_directories(issue640_app_obj PRIVATE
                           "${ISSUE640_ROOT}/includes"
                           "${CMAKE_CURRENT_SOURCE_DIR}/cuda_decl")
target_link_libraries(issue640_app_obj PRIVATE PkgConfig::ISSUE640_GST)
target_compile_options(issue640_app_obj PRIVATE -w)

# Real runtime link. cudaGetDevice stays unresolved: this machine has no
# CUDA SDK, and a cuda stand-in must not satisfy it.
add_executable(issue640_image_decode $<TARGET_OBJECTS:issue640_app_obj>)
target_link_libraries(issue640_image_decode PRIVATE gst_helper nvdsgst_meta nvds_meta
                      PkgConfig::ISSUE640_GST m)
target_link_options(issue640_image_decode PRIVATE -Wl,--unresolved-symbols=ignore-all)

add_test(NAME issue640_image_decode_link
         COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/link_oracle.py"
                 "$<TARGET_FILE:issue640_image_decode>"
                 "$<TARGET_OBJECTS:issue640_app_obj>"
                 "${CMAKE_CXX_COMPILER}"
                 "$<TARGET_FILE:nvdsgst_meta>"
                 "$<TARGET_FILE:nvds_meta>")
set_tests_properties(issue640_image_decode_link PROPERTIES DEPENDS issue640_image_decode)
