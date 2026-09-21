add_executable(test_nvimgcodec test_nvimgcodec.c)
target_link_libraries(test_nvimgcodec PRIVATE nvimgcodec)
target_compile_options(test_nvimgcodec PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvimgcodec PRIVATE
                           NVIMGCODEC_FIXTURE_JPEG="${CMAKE_CURRENT_SOURCE_DIR}/rgb_32x24.jpg")
add_test(NAME nvimgcodec COMMAND test_nvimgcodec)
set_tests_properties(nvimgcodec PROPERTIES TIMEOUT 30 SKIP_REGULAR_EXPRESSION "^SKIP")
