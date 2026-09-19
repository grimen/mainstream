add_executable(test_nvstreammux test_nvstreammux.c)
target_link_libraries(test_nvstreammux PRIVATE gstelements_mux)
target_compile_options(test_nvstreammux PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvstreammux COMMAND test_nvstreammux)
