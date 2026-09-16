add_library(provider_migraphx STATIC provider_migraphx.c)
target_include_directories(provider_migraphx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(provider_migraphx PRIVATE -Wall -Wextra -Werror)
