# packet masktracker — NvMOT instance-mask associator (CPU mask IoU; HIP optional)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0 gmodule-2.0)

set(MASKTRACKER_SRCS nvmot_masktracker.cpp mask.cpp mask_hip.c sam2_open.cpp)

add_library(nvmot_masktracker STATIC ${MASKTRACKER_SRCS})
set_target_properties(nvmot_masktracker PROPERTIES CXX_STANDARD 17 POSITION_INDEPENDENT_CODE ON)
target_include_directories(
  nvmot_masktracker PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes
                           ${CMAKE_CURRENT_SOURCE_DIR}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nvmot_masktracker PRIVATE -Wall -Wextra -Werror)
target_link_libraries(nvmot_masktracker PUBLIC PkgConfig::GLIB m ${CMAKE_DL_LIBS})

add_library(nvds_masktracker SHARED ${MASKTRACKER_SRCS})
set_target_properties(
  nvds_masktracker
  PROPERTIES CXX_STANDARD 17
             OUTPUT_NAME nvds_masktracker
             LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs
             POSITION_INDEPENDENT_CODE ON)
target_include_directories(
  nvds_masktracker PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../../../includes ${CMAKE_CURRENT_SOURCE_DIR}
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(nvds_masktracker PRIVATE -Wall -Wextra -Werror)
target_link_libraries(nvds_masktracker PRIVATE PkgConfig::GLIB m ${CMAKE_DL_LIBS})

option(MAINSTREAM_MASKTRACKER_BUILD_HIP "Build optional MaskTracker HIP overlap" ON)
if(MAINSTREAM_MASKTRACKER_BUILD_HIP)
    if(NOT CMAKE_HIP_COMPILER AND EXISTS /opt/rocm/lib/llvm/bin/clang++)
        set(CMAKE_HIP_COMPILER /opt/rocm/lib/llvm/bin/clang++)
    endif()
    include(CheckLanguage)
    check_language(HIP)
endif()
if(MAINSTREAM_MASKTRACKER_BUILD_HIP AND CMAKE_HIP_COMPILER)
    if(NOT CMAKE_HIP_ARCHITECTURES)
        set(CMAKE_HIP_ARCHITECTURES "gfx1100;gfx1103")
    endif()
    enable_language(HIP)
    list(APPEND CMAKE_PREFIX_PATH "/opt/rocm")
    find_package(hip REQUIRED)
    set_source_files_properties(mask_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(nvmot_masktracker_hip OBJECT mask_hip.cu)
    target_include_directories(nvmot_masktracker_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_SOURCE_DIR}/../includes)
    target_link_libraries(nvmot_masktracker_hip PRIVATE hip::device)
    target_compile_options(nvmot_masktracker_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(nvmot_masktracker_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(nvmot_masktracker PRIVATE $<TARGET_OBJECTS:nvmot_masktracker_hip>)
    target_sources(nvds_masktracker PRIVATE $<TARGET_OBJECTS:nvmot_masktracker_hip>)
    target_compile_definitions(nvmot_masktracker PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_compile_definitions(nvds_masktracker PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(nvmot_masktracker PUBLIC hip::host)
    target_link_libraries(nvds_masktracker PRIVATE hip::host)
    set_target_properties(nvmot_masktracker nvds_masktracker PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
# The acceptance manifest pins this library's SHA-256.
mainstream_reproducible_artifact(nvds_masktracker)
if(TARGET nvmot_masktracker_hip)
    mainstream_reproducible_artifact(nvmot_masktracker_hip)
endif()
