get_filename_component(NVINFERSERVER_REPO_ROOT "${CMAKE_SOURCE_DIR}/.." ABSOLUTE)

add_executable(test_nvinferserver test_nvinferserver.c)
target_link_libraries(test_nvinferserver PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinferserver COMMAND test_nvinferserver)
set_tests_properties(nvinferserver PROPERTIES TIMEOUT 60)

add_executable(test_nvinferserver_live test_nvinferserver_live.c)
target_link_libraries(test_nvinferserver_live PRIVATE gstelements_nvinferserver ${CMAKE_DL_LIBS})
target_compile_options(test_nvinferserver_live PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(test_nvinferserver_live PRIVATE
    "NVINFERSERVER_REPO_ROOT=\"${NVINFERSERVER_REPO_ROOT}\"")
add_test(NAME nvinferserver_live COMMAND test_nvinferserver_live)
set_tests_properties(nvinferserver_live PROPERTIES
    TIMEOUT 600
    SKIP_REGULAR_EXPRESSION "^SKIP")

add_executable(test_nvinferserver_triton test_nvinferserver_triton.c)
target_link_libraries(test_nvinferserver_triton PRIVATE gstelements_nvinferserver)
target_compile_options(test_nvinferserver_triton PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvinferserver_triton COMMAND test_nvinferserver_triton)
set_tests_properties(nvinferserver_triton PROPERTIES
    TIMEOUT 30
    SKIP_REGULAR_EXPRESSION "^SKIP")
