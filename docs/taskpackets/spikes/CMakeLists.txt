# Spike suite (packet S) — VA↔HIP interop measurements
# Compile-only on macOS: docker run --platform linux/amd64 -v $PWD:/src <rocm-headers-image> bash -c "cd /src && cmake -B build && cmake --build build"
# Run on AMD box: ./build/spike_roundtrip etc.
cmake_minimum_required(VERSION 3.16)
project(nv_va_spikes C)
set(CMAKE_C_STANDARD 11)
find_package(PkgConfig REQUIRED)
pkg_check_modules(VA REQUIRED libva>=1.22 libva-drm)
pkg_check_modules(DRM REQUIRED libdrm)
# ROCm: on AMD box use -DCMAKE_HIP_INCLUDE=/opt/rocm/include ; container may stub this
set(HIP_INCLUDE "${CMAKE_HIP_INCLUDE}" CACHE PATH "ROCm include dir")
add_compile_options(-Wall -Wextra -O2)
include_directories(${VA_INCLUDE_DIRS} ${DRM_INCLUDE_DIRS} ${HIP_INCLUDE})
link_directories(${VA_LIBRARY_DIRS} ${DRM_LIBRARY_DIRS})
foreach(spike roundtrip modifiers devmatch importcache)
  add_executable(spike_${spike} spike_${spike}.c va_hip_common.c)
  target_link_libraries(spike_${spike} ${VA_LIBRARIES} ${DRM_LIBRARIES})
  if(spike STREQUAL roundtrip OR spike STREQUAL modifiers OR spike STREQUAL importcache)
    target_link_libraries(spike_${spike} hip::host)  # replaced by -lamdhip64 when not using FindHIP
  endif()
endforeach()
