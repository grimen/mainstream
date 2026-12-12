add_executable(test_nvv4l2enc test_nvv4l2enc.c)
target_link_libraries(test_nvv4l2enc PRIVATE gstelements_v4l2enc)
target_compile_options(test_nvv4l2enc PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvv4l2enc COMMAND test_nvv4l2enc)

add_executable(test_nvv4l2enc_va test_nvv4l2enc_va.c)
target_link_libraries(test_nvv4l2enc_va PRIVATE gstelements_v4l2enc)
target_compile_options(test_nvv4l2enc_va PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvv4l2enc_va gstnvvideoconvert)
add_test(NAME nvv4l2enc_va COMMAND test_nvv4l2enc_va $<TARGET_FILE:gstnvvideoconvert>)
set_tests_properties(nvv4l2enc_va PROPERTIES TIMEOUT 180 SKIP_REGULAR_EXPRESSION "^SKIP")

find_package(PkgConfig REQUIRED)
pkg_check_modules(GSTAPP REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0
                  gstreamer-video-1.0)
target_link_libraries(test_nvv4l2enc_va PRIVATE PkgConfig::GSTAPP)

add_executable(test_nvv4l2enc_stream test_nvv4l2enc_stream.c)
target_link_libraries(test_nvv4l2enc_stream PRIVATE gstelements_v4l2enc PkgConfig::GSTAPP)
target_compile_options(test_nvv4l2enc_stream PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvv4l2enc_stream gstnvvideoconvert)
add_test(NAME nvv4l2enc_stream
         COMMAND test_nvv4l2enc_stream $<TARGET_FILE:gstnvvideoconvert>)
set_tests_properties(nvv4l2enc_stream PROPERTIES TIMEOUT 300 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvv4l2enc_fallback test_nvv4l2enc_fallback.c)
target_link_libraries(test_nvv4l2enc_fallback PRIVATE PkgConfig::GSTAPP)
target_compile_options(test_nvv4l2enc_fallback PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvv4l2enc_fallback gstnvv4l2enc)
add_test(NAME nvv4l2enc_fallback COMMAND test_nvv4l2enc_fallback $<TARGET_FILE:gstnvv4l2enc>)
add_test(NAME nvv4l2enc_plugin_static
         COMMAND test_nvv4l2enc_fallback --static $<TARGET_FILE:gstnvv4l2enc>)

# Backend selection and failure handling against stand-in encoder factories.
add_executable(test_nvv4l2enc_backend test_nvv4l2enc_backend.c)
target_link_libraries(test_nvv4l2enc_backend PRIVATE gstelements_v4l2enc PkgConfig::GSTAPP)
target_compile_options(test_nvv4l2enc_backend PRIVATE -Wall -Wextra -Werror)
# A factory whose plugin cannot load: gst_element_factory_make() returns NULL.
target_link_options(test_nvv4l2enc_backend PRIVATE -Wl,--wrap=gst_element_factory_make)
add_test(NAME nvv4l2enc_backend COMMAND test_nvv4l2enc_backend)
set_tests_properties(nvv4l2enc_backend PROPERTIES TIMEOUT 120)

# The VA encode path against stand-in VA factories (GstVideoEncoder with VA's
# min-pts): timeline restore, num-B-Frames, rate control, device selection.
pkg_check_modules(GSTBASE_VA REQUIRED IMPORTED_TARGET gstreamer-base-1.0)
add_executable(test_nvv4l2enc_va_standin test_nvv4l2enc_va_standin.c)
target_link_libraries(test_nvv4l2enc_va_standin PRIVATE gstelements_v4l2enc PkgConfig::GSTAPP
                                                        PkgConfig::GSTBASE_VA)
target_compile_options(test_nvv4l2enc_va_standin PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvv4l2enc_va_standin COMMAND test_nvv4l2enc_va_standin)
set_tests_properties(nvv4l2enc_va_standin PROPERTIES TIMEOUT 120)
target_link_options(test_nvv4l2enc_va_standin PRIVATE -Wl,--wrap=gst_element_factory_make
                    -Wl,--wrap=gst_element_factory_create)
