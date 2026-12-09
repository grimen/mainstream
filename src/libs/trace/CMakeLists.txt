# SPDX-License-Identifier: Apache-2.0
add_library(mainstream_function_trace SHARED trace.c)
target_compile_options(mainstream_function_trace PRIVATE -fno-instrument-functions)
target_link_libraries(mainstream_function_trace PRIVATE ${CMAKE_DL_LIBS} pthread)
