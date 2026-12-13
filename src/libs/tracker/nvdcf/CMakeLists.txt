# packet nvdcf — NvMOT DCF visual tracker (CPU MOSSE/NCC/color/HOG; HIP NCC)
set(NVDCF_SRCS nvmot_nvdcf.cpp dcf.cpp dcf_hip.c sv3dt.cpp)

add_library(nvmot_nvdcf STATIC ${NVDCF_SRCS})
set_target_properties(nvmot_nvdcf PROPERTIES CXX_STANDARD 17 POSITION_INDEPENDENT_CODE ON)
target_include_directories(
  nvmot_nvdcf PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes ${CMAKE_CURRENT_SOURCE_DIR}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nvmot_nvdcf PRIVATE -Wall -Wextra -Werror)
target_link_libraries(nvmot_nvdcf PUBLIC m ${CMAKE_DL_LIBS})

add_library(nvds_nvdcf SHARED ${NVDCF_SRCS})
set_target_properties(
  nvds_nvdcf
  PROPERTIES CXX_STANDARD 17
             OUTPUT_NAME nvds_nvdcf
             LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs
             POSITION_INDEPENDENT_CODE ON)
target_include_directories(
  nvds_nvdcf PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes ${CMAKE_CURRENT_SOURCE_DIR}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nvds_nvdcf PRIVATE -Wall -Wextra -Werror)
target_link_libraries(nvds_nvdcf PRIVATE m ${CMAKE_DL_LIBS})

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
    set_source_files_properties(dcf_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(nvmot_nvdcf_hip OBJECT dcf_hip.cu)
    target_include_directories(nvmot_nvdcf_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_SOURCE_DIR}/../includes)
    target_link_libraries(nvmot_nvdcf_hip PRIVATE hip::device)
    target_compile_options(nvmot_nvdcf_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(nvmot_nvdcf_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(nvmot_nvdcf PRIVATE $<TARGET_OBJECTS:nvmot_nvdcf_hip>)
    target_sources(nvds_nvdcf PRIVATE $<TARGET_OBJECTS:nvmot_nvdcf_hip>)
    target_compile_definitions(nvmot_nvdcf PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_compile_definitions(nvds_nvdcf PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(nvmot_nvdcf PUBLIC hip::host)
    target_link_libraries(nvds_nvdcf PRIVATE hip::host)
    set_target_properties(nvmot_nvdcf nvds_nvdcf PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
# The acceptance manifest pins this library's SHA-256.
mainstream_reproducible_artifact(nvds_nvdcf)
if(TARGET nvmot_nvdcf_hip)
    mainstream_reproducible_artifact(nvmot_nvdcf_hip)
endif()
