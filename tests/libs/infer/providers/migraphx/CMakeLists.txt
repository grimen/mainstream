get_filename_component(A4_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
add_executable(test_provider test_provider.c)
target_link_libraries(test_provider PRIVATE provider_migraphx)
target_link_options(test_provider PRIVATE -Wl,--wrap=fopen)
target_compile_options(test_provider PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_provider PRIVATE
    "A4_MGX_HEADER=\"${A4_REPO_ROOT}/docs/research/inference/migraphx.h\""
    "A4_REPO_ROOT=\"${A4_REPO_ROOT}\"")
add_test(NAME provider_migraphx COMMAND test_provider)

# Observe only HIP allocation calls resolved by the provider's loader. Internal
# MIGraphX allocator behavior is outside the application-managed allocation gate.
add_executable(test_provider_buffers test_buffers.c)
target_link_libraries(test_provider_buffers PRIVATE provider_migraphx ${CMAKE_DL_LIBS} m)
target_link_options(test_provider_buffers PRIVATE -Wl,--wrap=dlsym)
target_compile_options(test_provider_buffers PRIVATE -Wall -Wextra -Werror)
add_test(NAME provider_migraphx_buffers COMMAND test_provider_buffers)
set_tests_properties(provider_migraphx_buffers PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE
    SKIP_REGULAR_EXPRESSION "^SKIP")
add_test(NAME provider_migraphx_graph COMMAND test_provider_buffers)
set_tests_properties(provider_migraphx_graph PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE
    ENVIRONMENT "MAINSTREAM_MIGRAPHX_GRAPH=1" SKIP_REGULAR_EXPRESSION "^SKIP")
add_test(NAME provider_migraphx_graph_unavailable COMMAND test_provider_buffers)
set_tests_properties(provider_migraphx_graph_unavailable PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE
    ENVIRONMENT "MAINSTREAM_MIGRAPHX_GRAPH=1;MAINSTREAM_TEST_HIDE_GRAPH=1"
    SKIP_REGULAR_EXPRESSION "^SKIP")
add_subdirectory(functional)
