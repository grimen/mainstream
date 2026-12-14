find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nveglglessink test_nveglglessink.c)
target_link_libraries(test_nveglglessink PRIVATE gstelements_eglsink)
target_compile_options(test_nveglglessink PRIVATE -Wall -Wextra -Werror)
add_test(NAME nveglglessink COMMAND test_nveglglessink)

add_executable(test_nveglglessink_fallback test_nveglglessink_fallback.c)
target_link_libraries(test_nveglglessink_fallback PRIVATE gstelements_eglsink)
target_compile_options(test_nveglglessink_fallback PRIVATE -Wall -Wextra -Werror)
add_test(NAME nveglglessink_fallback COMMAND test_nveglglessink_fallback)

add_executable(test_nveglglessink_live test_nveglglessink_live.c)
target_link_libraries(test_nveglglessink_live PRIVATE PkgConfig::GST)
target_compile_options(test_nveglglessink_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nveglglessink_live gstnveglglessink)
add_test(NAME nveglglessink_live COMMAND test_nveglglessink_live)
set_tests_properties(
    nveglglessink_live PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                                  "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_nv3dsink test_nv3dsink.c)
target_link_libraries(test_nv3dsink PRIVATE gstelements_eglsink)
target_compile_options(test_nv3dsink PRIVATE -Wall -Wextra -Werror)
add_test(NAME nv3dsink COMMAND test_nv3dsink)

add_executable(test_nv3dsink_live test_nv3dsink_live.c)
target_link_libraries(test_nv3dsink_live PRIVATE PkgConfig::GST)
target_compile_options(test_nv3dsink_live PRIVATE -Wall -Wextra -Werror)
add_dependencies(test_nv3dsink_live gstnveglglessink)
add_test(NAME nv3dsink_live COMMAND test_nv3dsink_live)
set_tests_properties(
    nv3dsink_live PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP" ENVIRONMENT
                             "GST_PLUGIN_PATH=${CMAKE_BINARY_DIR}/gst-plugins")

add_executable(test_nveglglessink_faults test_nveglglessink_faults.c)
target_link_libraries(test_nveglglessink_faults PRIVATE gstelements_eglsink ${CMAKE_DL_LIBS})
target_compile_definitions(test_nveglglessink_faults
                           PRIVATE PLUGIN_SO="$<TARGET_FILE:gstnveglglessink>")
target_compile_options(test_nveglglessink_faults PRIVATE -Wall -Wextra -Werror)
target_link_options(
    test_nveglglessink_faults
    PRIVATE
    -Wl,--wrap=socket
    -Wl,--wrap=gst_element_factory_find
    -Wl,--wrap=gst_element_factory_make
    -Wl,--wrap=gst_bin_add
    -Wl,--wrap=gst_element_link
    -Wl,--wrap=gst_element_register)
add_dependencies(test_nveglglessink_faults gstnveglglessink)
add_test(NAME nveglglessink_faults COMMAND test_nveglglessink_faults)

get_filename_component(REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(TEST1_APP ${REPO_ROOT}/src/apps/sample_apps/deepstream-test1/deepstream_test1_app.c)
set_source_files_properties(${TEST1_APP} PROPERTIES COMPILE_FLAGS "-w")

add_executable(deepstream_test1_host ${TEST1_APP})
target_include_directories(deepstream_test1_host PRIVATE ${REPO_ROOT}/includes)
target_link_libraries(deepstream_test1_host PRIVATE ms_cudart nvdsgst_meta nvds_yml_parser
                                                    PkgConfig::GST)
target_compile_options(deepstream_test1_host PRIVATE -Wall -Wextra)
add_test(NAME deepstream_test1_host COMMAND deepstream_test1_host)
set_tests_properties(deepstream_test1_host PROPERTIES PASS_REGULAR_EXPRESSION "Usage:")
