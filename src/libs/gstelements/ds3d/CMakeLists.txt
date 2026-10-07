# packet ds3d — YAML nvds3dfilter/bridge/mixer, CPU identity/scale, optional HIP
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-base-1.0 gstreamer-app-1.0)
pkg_check_modules(YAML REQUIRED IMPORTED_TARGET yaml-cpp)
# mainstream change (#458): datamap, PointPillars ONNX infer, and the open postprocess TU.
add_library(gstelements_ds3d STATIC gstnvds3dfilter.c gstnvds3dmixer.c ds3d_pc.c ds3d_cfg.cpp ds3d_hip.c
    ds3d_datamap.cpp ds3d_lidar_infer.cpp
    ${CMAKE_SOURCE_DIR}/../src/apps/sample_apps/deepstream-lidar-inference-app/custom_postprocess_impl/lidar_postprocess.cpp)
target_include_directories(gstelements_ds3d PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/../includes)
target_include_directories(gstelements_ds3d PRIVATE
    ${CMAKE_SOURCE_DIR}/../tests/apps/issue_458/cuda_shim
    ${CMAKE_SOURCE_DIR}/../src/apps/sample_apps/deepstream-lidar-inference-app/custom_postprocess_impl
    /opt/rocm/include)
set_source_files_properties(ds3d_datamap.cpp ds3d_lidar_infer.cpp
    ${CMAKE_SOURCE_DIR}/../src/apps/sample_apps/deepstream-lidar-inference-app/custom_postprocess_impl/lidar_postprocess.cpp
    PROPERTIES COMPILE_DEFINITIONS NDEBUG)
set_source_files_properties(
    ${CMAKE_SOURCE_DIR}/../src/apps/sample_apps/deepstream-lidar-inference-app/custom_postprocess_impl/lidar_postprocess.cpp
    PROPERTIES COMPILE_OPTIONS "-w")
target_link_libraries(gstelements_ds3d PUBLIC PkgConfig::GST PkgConfig::YAML ${CMAKE_DL_LIBS})
target_compile_options(gstelements_ds3d PRIVATE -Wall -Wextra -Werror)
set_target_properties(gstelements_ds3d PROPERTIES POSITION_INDEPENDENT_CODE ON LINKER_LANGUAGE CXX
                      CXX_STANDARD 17)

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
    set_source_files_properties(ds3d_hip.cu PROPERTIES LANGUAGE HIP)
    add_library(gstelements_ds3d_hip OBJECT ds3d_hip.cu)
    target_include_directories(gstelements_ds3d_hip PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                               ${CMAKE_SOURCE_DIR}/../includes)
    target_link_libraries(gstelements_ds3d_hip PRIVATE hip::device PkgConfig::GST)
    target_compile_options(gstelements_ds3d_hip PRIVATE -Wno-deprecated-declarations)
    set_target_properties(gstelements_ds3d_hip PROPERTIES POSITION_INDEPENDENT_CODE ON
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
    target_sources(gstelements_ds3d PRIVATE $<TARGET_OBJECTS:gstelements_ds3d_hip>)
    target_compile_definitions(gstelements_ds3d PRIVATE MAINSTREAM_HAVE_HIP=1)
    target_link_libraries(gstelements_ds3d PUBLIC hip::host)
    set_target_properties(gstelements_ds3d PROPERTIES LINKER_LANGUAGE CXX
                          HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")

    # Stock deepstream-3d-lidar-sensor-fusion dlopens this name itself.
    set(_lidar_loader
        ${CMAKE_SOURCE_DIR}/../src/utils/ds3d/dataloader/lidarsource/lidar_file_source_impl.cpp)
    add_library(nvds_lidarfileread SHARED ${_lidar_loader} lidar_cuda/lidar_cuda_hip.cpp)
    target_compile_features(nvds_lidarfileread PRIVATE cxx_std_17)
    target_compile_definitions(nvds_lidarfileread PRIVATE NDEBUG)
    set_source_files_properties(${_lidar_loader} PROPERTIES COMPILE_OPTIONS "-w")
    target_include_directories(nvds_lidarfileread BEFORE PRIVATE
                               ${CMAKE_CURRENT_SOURCE_DIR}/lidar_cuda
                               ${CMAKE_SOURCE_DIR}/../includes
                               ${CMAKE_SOURCE_DIR}/../src/utils)
    target_link_libraries(nvds_lidarfileread PRIVATE gstelements_ds3d hip::host)
    set_target_properties(nvds_lidarfileread PROPERTIES
                          LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
                          BUILD_RPATH "/opt/rocm/lib")
endif()

add_library(gstnvds3d MODULE plugin.c)
target_link_libraries(gstnvds3d PRIVATE gstelements_ds3d)
set_target_properties(gstnvds3d PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gst-plugins)
if(TARGET gstelements_ds3d_hip)
    set_target_properties(gstnvds3d PROPERTIES HIP_ARCHITECTURES "${CMAKE_HIP_ARCHITECTURES}")
endif()
