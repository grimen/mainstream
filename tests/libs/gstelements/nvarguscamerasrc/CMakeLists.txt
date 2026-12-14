find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nvarguscamerasrc test_nvarguscamerasrc.c)
target_link_libraries(test_nvarguscamerasrc PRIVATE gstelements_nvarguscamerasrc)
target_compile_options(test_nvarguscamerasrc PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvarguscamerasrc COMMAND test_nvarguscamerasrc)

add_executable(test_nvarguscamerasrc_live test_nvarguscamerasrc_live.c)
target_link_libraries(test_nvarguscamerasrc_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvarguscamerasrc_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvarguscamerasrc_live gstnvarguscamerasrc)
add_test(NAME nvarguscamerasrc_live COMMAND test_nvarguscamerasrc_live)
set_tests_properties(
    nvarguscamerasrc_live PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                     "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

# Fake camera registered as v4l2src — DS CSI NVMM link, num-buffers / timeout EOS.
pkg_check_modules(GSTFAKECAM REQUIRED IMPORTED_TARGET gstreamer-base-1.0 gstreamer-video-1.0)
add_executable(test_nvarguscamerasrc_fakecam test_nvarguscamerasrc_fakecam.c)
target_link_libraries(test_nvarguscamerasrc_fakecam PRIVATE gstelements_nvarguscamerasrc
                                                            PkgConfig::GSTFAKECAM)
target_compile_options(test_nvarguscamerasrc_fakecam PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvarguscamerasrc_fakecam COMMAND test_nvarguscamerasrc_fakecam)
set_tests_properties(nvarguscamerasrc_fakecam PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvarguscamerasrc_faults test_nvarguscamerasrc_faults.c)
target_link_libraries(test_nvarguscamerasrc_faults PRIVATE gstelements_nvarguscamerasrc
                                                           PkgConfig::GSTFAKECAM ${CMAKE_DL_LIBS})
target_compile_definitions(test_nvarguscamerasrc_faults
                           PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnvarguscamerasrc>")
target_compile_options(test_nvarguscamerasrc_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nvarguscamerasrc_faults
    PRIVATE
    -Wl,--wrap=gst_element_factory_find
    -Wl,--wrap=gst_element_factory_make
    -Wl,--wrap=gst_bin_add
    -Wl,--wrap=gst_element_link_many
    -Wl,--wrap=gst_element_link
    -Wl,--wrap=gst_element_get_clock
    -Wl,--wrap=gst_clock_id_wait_async)
add_dependencies(test_nvarguscamerasrc_faults gstnvarguscamerasrc)
add_test(NAME nvarguscamerasrc_faults COMMAND test_nvarguscamerasrc_faults)
