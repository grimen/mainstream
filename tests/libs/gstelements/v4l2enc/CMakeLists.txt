add_executable(test_nvv4l2enc test_nvv4l2enc.c)
target_link_libraries(test_nvv4l2enc PRIVATE gstelements_v4l2enc)
target_compile_options(test_nvv4l2enc PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvv4l2enc COMMAND test_nvv4l2enc)
