# CUDA runtime symbols the stock DeepStream Makefiles resolve with -lcudart.
# This is the Mainstream library. Apps include cuda_runtime_api.h from here.
add_library(ms_cudart STATIC ms_cudart.c)
target_include_directories(ms_cudart PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
                           PRIVATE /opt/rocm/include)
target_compile_options(ms_cudart PRIVATE -Wall -Wextra -Werror)
target_link_libraries(ms_cudart PUBLIC /opt/rocm/lib/libamdhip64.so)
set_target_properties(ms_cudart PROPERTIES POSITION_INDEPENDENT_CODE ON)
