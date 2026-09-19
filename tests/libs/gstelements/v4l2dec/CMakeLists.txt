add_executable(test_nvv4l2dec test_nvv4l2dec.c)
target_link_libraries(test_nvv4l2dec PRIVATE gstelements_v4l2dec)
target_compile_options(test_nvv4l2dec PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvv4l2dec COMMAND test_nvv4l2dec)
