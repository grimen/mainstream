add_executable(test_ms_cudart test_ms_cudart.c)
target_link_libraries(test_ms_cudart PRIVATE ms_cudart)
target_compile_options(test_ms_cudart PRIVATE -Wall -Wextra -Werror)
add_test(NAME ms_cudart COMMAND test_ms_cudart)
