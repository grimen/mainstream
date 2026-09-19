find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)

add_executable(test_nveglglessink test_nveglglessink.c)
target_link_libraries(test_nveglglessink PRIVATE gstelements_eglsink)
target_compile_options(test_nveglglessink PRIVATE -Wall -Wextra -Werror)
add_test(NAME nveglglessink COMMAND test_nveglglessink)

get_filename_component(REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(TEST1_APP ${REPO_ROOT}/src/apps/sample_apps/deepstream-test1/deepstream_test1_app.c)
set_source_files_properties(${TEST1_APP} PROPERTIES COMPILE_FLAGS "-w")

add_executable(deepstream_test1_host
    ${TEST1_APP}
    stubs/cuda_runtime_stub.c
    nvds_yml_parser_stub.c)
target_include_directories(deepstream_test1_host PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${REPO_ROOT}/includes)
target_link_libraries(deepstream_test1_host PRIVATE nvdsgst_meta PkgConfig::GST)
target_compile_options(deepstream_test1_host PRIVATE -Wall -Wextra)
add_test(NAME deepstream_test1_host COMMAND deepstream_test1_host)
set_tests_properties(deepstream_test1_host PROPERTIES PASS_REGULAR_EXPRESSION "Usage:")
