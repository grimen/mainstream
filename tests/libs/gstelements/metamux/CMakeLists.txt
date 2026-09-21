find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
add_executable(test_nvdsmetamux test_nvdsmetamux.c)
target_link_libraries(test_nvdsmetamux PRIVATE gstelements_metamux PkgConfig::GST)
target_compile_options(test_nvdsmetamux PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvdsmetamux PRIVATE
                           "METAMUX_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
add_test(NAME nvdsmetamux COMMAND test_nvdsmetamux)
set_tests_properties(nvdsmetamux PROPERTIES TIMEOUT 30)
