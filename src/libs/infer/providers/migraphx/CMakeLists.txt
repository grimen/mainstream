add_library(provider_migraphx STATIC provider_migraphx.c int8_calib.c)
find_package(Threads REQUIRED)
target_include_directories(provider_migraphx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..
                                                   ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(provider_migraphx PRIVATE -Wall -Wextra -Werror)
target_link_libraries(provider_migraphx PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
