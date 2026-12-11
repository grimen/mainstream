find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0)
add_executable(test_yml_parser test_yml_parser.c)
target_link_libraries(test_yml_parser PRIVATE nvds_yml_parser PkgConfig::GST)
target_compile_options(test_yml_parser PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_yml_parser PRIVATE SAMPLE_APPS_DIR="${CMAKE_SOURCE_DIR}/apps/sample_apps")
add_test(NAME yml_parser COMMAND test_yml_parser)

# Sample-app YAMLs (src/apps/sample_apps, Apache-2.0) as read-only fixtures.
add_executable(test_yml_parser_samples test_yml_parser_samples.c)
target_link_libraries(test_yml_parser_samples PRIVATE nvds_yml_parser PkgConfig::GST)
target_compile_options(test_yml_parser_samples PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_yml_parser_samples
                           PRIVATE SAMPLE_APPS_DIR="${CMAKE_SOURCE_DIR}/apps/sample_apps")
add_test(NAME yml_parser_samples COMMAND test_yml_parser_samples)
