find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)

add_executable(test_dsexample test_dsexample.c)
target_link_libraries(test_dsexample PRIVATE gstelements_dsexample PkgConfig::GST ${CMAKE_DL_LIBS})
set_target_properties(test_dsexample PROPERTIES LINKER_LANGUAGE CXX)
target_compile_options(test_dsexample PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_dsexample PRIVATE IDENTITY_LIB="$<TARGET_FILE:nvdscustom_identity>"
                           CONTRACT_LIB="$<TARGET_FILE:nvdscustom_contract>")
add_dependencies(test_dsexample nvdscustom_identity nvdscustom_contract)
add_test(NAME dsexample COMMAND test_dsexample)
set_tests_properties(dsexample PROPERTIES TIMEOUT 60)
