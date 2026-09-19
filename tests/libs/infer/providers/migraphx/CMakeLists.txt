get_filename_component(A4_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_executable(test_provider test_provider.c)
target_link_libraries(test_provider PRIVATE provider_migraphx)
target_compile_options(test_provider PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_provider PRIVATE
    "A4_MGX_HEADER=\"${A4_REPO_ROOT}/docs/research/inference/migraphx.h\"")
add_test(NAME provider_migraphx COMMAND test_provider)
add_subdirectory(functional)
