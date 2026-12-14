find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0)
add_library(test_metautils_custom_serlib MODULE custom_serlib.c)
target_link_libraries(test_metautils_custom_serlib PRIVATE PkgConfig::GST)
target_compile_options(test_metautils_custom_serlib PRIVATE -Wall -Wextra -Werror)
add_library(test_metautils_empty_serlib MODULE empty_serlib.c)
target_compile_options(test_metautils_empty_serlib PRIVATE -Wall -Wextra -Werror)
add_executable(test_nvdsmetautils test_nvdsmetautils.c)
target_link_libraries(test_nvdsmetautils PRIVATE gstelements_metautils PkgConfig::GST)
target_compile_options(test_nvdsmetautils PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvdsmetautils PRIVATE "CUSTOM_SERLIB=\"$<TARGET_FILE:test_metautils_custom_serlib>\""
                               "EMPTY_SERLIB=\"$<TARGET_FILE:test_metautils_empty_serlib>\"")
add_dependencies(test_nvdsmetautils test_metautils_custom_serlib test_metautils_empty_serlib)
add_test(NAME nvdsmetautils COMMAND test_nvdsmetautils)
set_tests_properties(nvdsmetautils PROPERTIES TIMEOUT 30)

add_executable(test_nvdsseimeta_cpp test_nvdsseimeta_cpp.cpp)
target_include_directories(test_nvdsseimeta_cpp PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_nvdsseimeta_cpp PRIVATE gstelements_metautils PkgConfig::GST)
target_compile_options(test_nvdsseimeta_cpp PRIVATE -Wall -Wextra -Werror)
set_target_properties(test_nvdsseimeta_cpp PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME nvdsseimeta_cpp COMMAND test_nvdsseimeta_cpp)
set_tests_properties(nvdsseimeta_cpp PROPERTIES TIMEOUT 30)

add_executable(test_nvdsmetautils_faults test_nvdsmetautils_faults.c)
target_include_directories(test_nvdsmetautils_faults PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_nvdsmetautils_faults PRIVATE gstelements_metautils PkgConfig::GST
                                                        ${CMAKE_DL_LIBS})
target_compile_options(test_nvdsmetautils_faults PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_nvdsmetautils_faults PRIVATE "PLUGIN_SO=\"$<TARGET_FILE:gstnvdsmetautils>\""
                                      "EMPTY_SERLIB=\"$<TARGET_FILE:test_metautils_empty_serlib>\"")
set_target_properties(test_nvdsmetautils_faults PROPERTIES ENABLE_EXPORTS ON)
add_dependencies(test_nvdsmetautils_faults gstnvdsmetautils test_metautils_empty_serlib)
add_test(NAME nvdsmetautils_faults COMMAND test_nvdsmetautils_faults)
set_tests_properties(nvdsmetautils_faults PROPERTIES TIMEOUT 30)
