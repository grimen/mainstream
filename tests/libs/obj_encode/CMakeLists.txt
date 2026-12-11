find_package(JPEG REQUIRED)
add_executable(test_obj_encode test_obj_encode.c)
target_include_directories(test_obj_encode PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_obj_encode PRIVATE nvds_batch_jpegenc nvbufsurface nvds_meta JPEG::JPEG)
target_compile_options(test_obj_encode PRIVATE -Wall -Wextra -Werror)
add_test(NAME obj_encode COMMAND test_obj_encode)

# Failure contract: a private build of the encoder whose libc, thread, surface,
# metadata-pool and GStreamer calls go through the test's fail-on-demand stand-ins.
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTFAULT REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
set(OBJ_ENCODE_SOURCE ${CMAKE_SOURCE_DIR}/libs/obj_encode/nvds_obj_encode.c)
add_executable(test_obj_encode_faults test_obj_encode_faults.c ${OBJ_ENCODE_SOURCE})
set_source_files_properties(
    ${OBJ_ENCODE_SOURCE} PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/obj_encode_fault_hooks.h")
target_include_directories(test_obj_encode_faults PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_obj_encode_faults PRIVATE nvbufsurface nvbufsurftransform nvds_meta
                                                     JPEG::JPEG Threads::Threads PkgConfig::GSTFAULT)
target_compile_options(test_obj_encode_faults PRIVATE -Wall -Wextra -Werror)
add_test(NAME obj_encode_faults COMMAND test_obj_encode_faults)

# VA JPEG selection: a stand-in element registered as "vajpegenc" in the test
# process, so the path runs on hosts whose VA driver has no JPEG encode. A
# private build of the encoder lets -Wl,--wrap fail its GStreamer and surface
# calls one at a time.
add_executable(test_obj_encode_va test_obj_encode_va.c obj_encode_va_build.c)
target_include_directories(test_obj_encode_va PRIVATE ${CMAKE_SOURCE_DIR}/../includes
                                                      ${CMAKE_SOURCE_DIR}/libs/obj_encode)
target_link_libraries(test_obj_encode_va PRIVATE nvbufsurface nvbufsurftransform nvds_meta JPEG::JPEG
                                                 Threads::Threads PkgConfig::GSTFAULT)
target_link_options(
    test_obj_encode_va PRIVATE -Wl,--wrap=gst_parse_launch -Wl,--wrap=gst_buffer_new_allocate
    -Wl,--wrap=gst_buffer_map -Wl,--wrap=gst_app_src_push_buffer -Wl,--wrap=NvBufSurfaceMap
    -Wl,--wrap=gst_element_set_state)
target_compile_options(test_obj_encode_va PRIVATE -Wall -Wextra -Werror)
add_test(NAME obj_encode_va COMMAND test_obj_encode_va)

if(HIP_INCLUDE_DIR AND HIP_LIBRARY)
    add_executable(test_obj_encode_gpu test_obj_encode_gpu.c)
    target_include_directories(test_obj_encode_gpu PRIVATE ${CMAKE_SOURCE_DIR}/../includes
                                                           ${HIP_INCLUDE_DIR})
    target_link_libraries(test_obj_encode_gpu PRIVATE nvds_batch_jpegenc nvbufsurface nvds_meta
                                                      JPEG::JPEG ${HIP_LIBRARY})
    target_compile_definitions(test_obj_encode_gpu PRIVATE __HIP_PLATFORM_AMD__=1)
    target_compile_options(test_obj_encode_gpu PRIVATE -Wall -Wextra -Werror)
    add_test(NAME obj_encode_gpu COMMAND test_obj_encode_gpu)
    set_tests_properties(obj_encode_gpu PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Linker oracle: compile and link the unchanged Apache app against this encoder.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
set(IMAGE_META_APP
    ${CMAKE_SOURCE_DIR}/apps/sample_apps/deepstream-image-meta-test/deepstream_image_meta_test.c)
set_source_files_properties(
    ${IMAGE_META_APP}
    PROPERTIES COMPILE_FLAGS "-w -include ${CMAKE_CURRENT_SOURCE_DIR}/image_meta_buffer_compat.h")
add_executable(
    deepstream_image_meta_test_host
    ${IMAGE_META_APP} image_meta_buffer_compat.c
    ${CMAKE_SOURCE_DIR}/../tests/apps/test3_multiuri/gst_nvmessage_standin.c)
target_include_directories(
    deepstream_image_meta_test_host PRIVATE ${CMAKE_SOURCE_DIR}/../includes
                                            ${CMAKE_SOURCE_DIR}/libs/gstelements/mux)
target_link_libraries(
    deepstream_image_meta_test_host
    PRIVATE ms_cudart
            nvds_batch_jpegenc
            nvbufsurface
            nvbufsurftransform
            nvdsgst_meta
            nvds_meta
            PkgConfig::GST
            m)
add_dependencies(deepstream_image_meta_test_host test3_fixed_bbox_parser)
if(UNIX AND NOT APPLE)
    add_test(
        NAME obj_encode_sample
        COMMAND
            /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/run_image_meta_sample.sh
            $<TARGET_FILE:deepstream_image_meta_test_host> ${CMAKE_BINARY_DIR}/gst-plugins
            $<TARGET_FILE:test3_fixed_bbox_parser>)
    set_tests_properties(obj_encode_sample PROPERTIES LABELS hardware)
    add_test(NAME obj_encode_boundary COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/check_boundary.sh
                                              $<TARGET_FILE:nvds_batch_jpegenc>)
endif()
