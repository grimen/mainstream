get_filename_component(POSTPROCESS_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures" ABSOLUTE)

add_executable(test_nvdspostprocess test_nvdspostprocess.cpp)
target_link_libraries(test_nvdspostprocess PRIVATE gstelements_nvdspostprocess)
target_compile_options(test_nvdspostprocess PRIVATE -Wall -Wextra -Werror
                           -Wno-missing-field-initializers -Wno-non-c-typedef-for-linkage)
target_compile_definitions(test_nvdspostprocess PRIVATE
                           "POSTPROCESS_FIXTURE_DIR=\"${POSTPROCESS_FIXTURE_DIR}\"")
set_target_properties(test_nvdspostprocess PROPERTIES LINKER_LANGUAGE CXX CXX_STANDARD 17)

add_test(NAME nvdspostprocess COMMAND test_nvdspostprocess)
set_tests_properties(nvdspostprocess PROPERTIES TIMEOUT 60)
