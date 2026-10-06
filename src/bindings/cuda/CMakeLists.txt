add_library(ms_hip_device SHARED ms_hip_device.c)
set_target_properties(ms_hip_device PROPERTIES
    OUTPUT_NAME ms_hip_device
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/_shim
    POSITION_INDEPENDENT_CODE ON)
target_include_directories(ms_hip_device PRIVATE /opt/rocm/include)
target_link_libraries(ms_hip_device PRIVATE /opt/rocm/lib/libamdhip64.so)
target_compile_options(ms_hip_device PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(ms_hip_device PRIVATE __HIP_PLATFORM_AMD__)
