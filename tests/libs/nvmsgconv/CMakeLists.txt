add_executable(test_nvmsgconv test_nvmsgconv.c)
target_link_libraries(test_nvmsgconv PRIVATE nvds_msgconv)
target_compile_options(test_nvmsgconv PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvmsgconv COMMAND test_nvmsgconv)
