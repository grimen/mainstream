# Packet B4 — MIGraphX functional tests. dlopen libmigraphx_c at runtime; do NOT link it (cpu-ci has
# no MIGraphX).
get_filename_component(B4_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)
set(B4_RESULTS_PATH "${B4_REPO_ROOT}/docs/research/inference/B4-RESULTS.md")

add_executable(test_migraphx_functional test_functional.c)
target_link_libraries(test_migraphx_functional PRIVATE provider_migraphx ${CMAKE_DL_LIBS})
target_compile_options(test_migraphx_functional PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(
    test_migraphx_functional PRIVATE "B4_REPO_ROOT=\"${B4_REPO_ROOT}\""
                                     "B4_RESULTS_PATH=\"${B4_RESULTS_PATH}\"")
add_test(NAME provider_migraphx_functional COMMAND test_migraphx_functional)
set_tests_properties(provider_migraphx_functional PROPERTIES LABELS hardware TIMEOUT 600
                                                             SKIP_REGULAR_EXPRESSION "^SKIP")
