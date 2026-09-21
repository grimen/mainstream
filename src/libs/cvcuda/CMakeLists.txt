# packet #209 — portable CV-CUDA (HIP operators + CPU fallback; not NVIDIA CUDA)
find_package(Threads REQUIRED)

set(_cvc_shim "${CMAKE_SOURCE_DIR}/bindings/cvcuda/_shim")

add_library(cvcuda STATIC cvcuda.c cvcuda_hip.c)
add_library(cvcuda_shared SHARED cvcuda.c cvcuda_hip.c)
set_target_properties(cvcuda PROPERTIES POSITION_INDEPENDENT_CODE ON)
set_target_properties(cvcuda_shared PROPERTIES
                      OUTPUT_NAME cvcuda
                      POSITION_INDEPENDENT_CODE ON
                      LIBRARY_OUTPUT_DIRECTORY ${_cvc_shim}
                      LIBRARY_OUTPUT_DIRECTORY_DEBUG ${_cvc_shim}
                      LIBRARY_OUTPUT_DIRECTORY_RELEASE ${_cvc_shim})

foreach(_cvc cvcuda cvcuda_shared)
    target_include_directories(${_cvc} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${_cvc} PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(${_cvc} PUBLIC Threads::Threads m)
endforeach()

if(NOT CMAKE_HIP_COMPILER AND EXISTS /opt/rocm/lib/llvm/bin/clang++)
    set(CMAKE_HIP_COMPILER /opt/rocm/lib/llvm/bin/clang++)
endif()
include(CheckLanguage)
check_language(HIP)
if(CMAKE_HIP_COMPILER)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    enable_language(HIP)
    list(APPEND CMAKE_PREFIX_PATH "/opt/rocm")
    find_package(hip REQUIRED)
    set_source_files_properties(cvcuda_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(cvcuda_hip OBJECT cvcuda_hip.cu)
    target_include_directories(cvcuda_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(cvcuda_hip PRIVATE hip::device)
    target_compile_options(cvcuda_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(cvcuda_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    foreach(_cvc cvcuda cvcuda_shared)
        target_sources(${_cvc} PRIVATE $<TARGET_OBJECTS:cvcuda_hip>)
        target_compile_definitions(${_cvc} PRIVATE MAINSTREAM_HAVE_HIP=1)
        target_link_libraries(${_cvc} PUBLIC hip::host)
        set_target_properties(${_cvc} PROPERTIES LINKER_LANGUAGE CXX
                              HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    endforeach()
    set(CVCUDA_HAVE_HIP 1 PARENT_SCOPE)
endif()
