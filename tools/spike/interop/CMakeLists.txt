# SPDX-License-Identifier: Apache-2.0
# Packet S — VA↔HIP interop measurements. Run on the AMD box.
#   cmake -S tools/spike/interop -B tools/spike/interop/build -DCMAKE_PREFIX_PATH=/opt/rocm
#   cmake --build tools/spike/interop/build
cmake_minimum_required(VERSION 3.21)

if(NOT CMAKE_HIP_COMPILER)
    if(EXISTS /opt/rocm/lib/llvm/bin/clang++)
        set(CMAKE_HIP_COMPILER /opt/rocm/lib/llvm/bin/clang++)
    elseif(EXISTS /opt/rocm/bin/amdclang++)
        set(CMAKE_HIP_COMPILER /opt/rocm/bin/amdclang++)
    endif()
endif()

project(va_hip_spikes LANGUAGES CXX HIP)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_HIP_STANDARD 17)
if(NOT CMAKE_HIP_ARCHITECTURES)
    set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
endif()

list(APPEND CMAKE_PREFIX_PATH "/opt/rocm")
find_package(hip REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(VA REQUIRED libva libva-drm)
pkg_check_modules(DRM REQUIRED libdrm)

set(COMMON_SRC va_hip_common.cpp)

function(add_spike name)
    add_executable(${name} ${name}.cpp ${COMMON_SRC})
    set_source_files_properties(${name}.cpp ${COMMON_SRC} PROPERTIES LANGUAGE HIP)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${VA_INCLUDE_DIRS}
                                               ${DRM_INCLUDE_DIRS})
    target_link_directories(${name} PRIVATE ${VA_LIBRARY_DIRS} ${DRM_LIBRARY_DIRS})
    target_link_libraries(${name} PRIVATE hip::device ${VA_LIBRARIES} ${DRM_LIBRARIES})
    target_compile_options(${name} PRIVATE -Wall -Wextra)
endfunction()

add_spike(spike_roundtrip)
add_spike(spike_modifiers)
add_spike(spike_devmatch)
add_spike(spike_importcache)
