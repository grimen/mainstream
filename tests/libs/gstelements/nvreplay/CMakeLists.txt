find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
pkg_check_modules(GSTCHECK REQUIRED IMPORTED_TARGET gstreamer-check-1.0)

# DS 9.1 nvreplay: MOT-label replay transform (#342)
add_executable(test_nvreplay test_nvreplay.c)
target_link_libraries(test_nvreplay PRIVATE gstelements_nvreplay nvdsgst_meta PkgConfig::GSTCHECK m)
target_compile_options(test_nvreplay PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvreplay COMMAND test_nvreplay)
set_tests_properties(nvreplay PROPERTIES TIMEOUT 60)

# nvreplaysrc: the #260 file-URI loop source, renamed from nvreplay in #342
add_executable(test_nvreplaysrc test_nvreplaysrc.c)
target_link_libraries(test_nvreplaysrc PRIVATE gstelements_nvreplay)
target_compile_options(test_nvreplaysrc PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvreplaysrc COMMAND test_nvreplaysrc)

add_executable(test_nvreplaysrc_live test_nvreplaysrc_live.c)
target_link_libraries(test_nvreplaysrc_live PRIVATE PkgConfig::GST)
target_compile_options(test_nvreplaysrc_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nvreplaysrc_live gstnvreplay gstnvurisrcbin gstnvv4l2dec)
add_test(NAME nvreplaysrc_live COMMAND test_nvreplaysrc_live)
set_tests_properties(nvreplaysrc_live PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "^SKIP"
                     ENVIRONMENT "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")
