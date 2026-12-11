add_executable(test_nvds_logger test_nvds_logger.c)
target_include_directories(test_nvds_logger PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_link_libraries(test_nvds_logger PRIVATE nvds_logger)
target_compile_options(test_nvds_logger PRIVATE -Wall -Wextra -Werror)
add_test(NAME nvds_logger COMMAND test_nvds_logger)

# The logger compiled into the test so malloc and strlen can be wrapped.
add_executable(test_nvds_logger_alloc test_nvds_logger_alloc.c
                                      ${CMAKE_SOURCE_DIR}/libs/nvds_logger/nvds_logger.c)
target_include_directories(test_nvds_logger_alloc PRIVATE ${CMAKE_SOURCE_DIR}/../includes)
target_compile_options(test_nvds_logger_alloc PRIVATE -Wall -Wextra -Werror -fno-builtin)
target_link_options(test_nvds_logger_alloc PRIVATE -Wl,--wrap=malloc -Wl,--wrap=strlen)
add_test(NAME nvds_logger_alloc COMMAND test_nvds_logger_alloc)
